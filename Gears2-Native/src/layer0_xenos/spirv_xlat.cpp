// Layer 0: the SPIR-V translator (include/xenos/spirv_xlat.h) - module set-up, the resource interface, inputs and
// outputs, the prologues / epilogues, control flow, operands and results. The ALU is in spirv_xlat_alu.cpp and the
// fetches in spirv_xlat_fetch.cpp. Behaviour first matches the renderer's HLSL / DXBC paths exactly (hlsl.cpp is the
// written-down reference: same prologue, epilogue, control-flow and result rules), so the offline differential tester
// can prove agreement shader by shader; Xenia Edge's newer rules then come in as separate, tested changes.
// Our own code (MIT).
#include "spirv_xlat_internal.h"

#include <algorithm>

namespace xenos::spirv_xlat {

using namespace ucode;

namespace {
constexpr uint32_t kEndPc = 0xFFFFFFFFu;
constexpr uint32_t kGuard = 65536;
}  // namespace

Translator::Translator(const Program& program, const Options& options)
    : b(options.spirv_version), p(program), opt(options), vertex(program.is_vertex_shader) {}

Id Translator::fop(spv::Op op, Id type, Id a, Id c) {
  const Id r = b.op(op, type, {a, c});
  if (opt.precise) b.no_contraction(r);
  return r;
}

// ---- Resources (set 0 uniform blocks; textures, guest memory and samplers come with the fetches) ----------------
void Translator::declare_resources() {
  auto block = [&](const std::vector<Id>& members, const std::vector<uint32_t>& offsets, uint32_t binding) {
    const Id s = b.type_struct(members);
    b.decorate(s, spv::DecorationBlock);
    for (uint32_t i = 0; i < members.size(); ++i) b.decorate_member(s, i, spv::DecorationOffset, {offsets[i]});
    const Id v = b.global_variable(b.type_pointer(spv::StorageClassUniform, s), spv::StorageClassUniform);
    b.decorate(v, spv::DecorationDescriptorSet, {0});
    b.decorate(v, spv::DecorationBinding, {binding});
    return v;
  };
  auto array16 = [&](Id element, uint32_t n) {
    const Id a = b.type_array(element, n);
    // Arrays used in two blocks with the same stride share the type; the stride decoration is once per type.
    static_cast<void>(a);
    return a;
  };
  // b0 XeSystem: uint4 sys0, float4 ndc_scale, float4 ndc_offset, float4 colour exp scale, uint4 sys1, uint4 sys2.
  u_system = block({t_uint4, t_float4, t_float4, t_float4, t_uint4, t_uint4}, {0, 16, 32, 48, 64, 80}, 0);
  // b1: float4 xe_c[256]; b2: uint4 xe_bool[2], uint4 xe_loop[8]; b3: uint4 xe_fetch[48].
  const Id a_c = array16(t_float4, 256), a_bool = array16(t_uint4, 2), a_loop = array16(t_uint4, 8),
           a_fetch = array16(t_uint4, 48);
  for (Id a : {a_c, a_bool, a_loop, a_fetch}) b.decorate(a, spv::DecorationArrayStride, {16});
  u_float = block({a_c}, {0}, 1);
  u_boolloop = block({a_bool, a_loop}, {0, 32}, 2);
  u_fetch = block({a_fetch}, {0}, 3);
}

Id Translator::sys_u(uint32_t vec, uint32_t k) {
  const bool is_uint = vec == 0 || vec == 4 || vec == 5;
  const Id elem = is_uint ? t_uint : t_float;
  const Id ptr = b.op(spv::OpAccessChain, b.type_pointer(spv::StorageClassUniform, elem), {u_system, ci(int(vec)), ci(int(k))});
  const Id v = load(elem, ptr);
  return is_uint ? v : bitcast(t_uint, v);
}
Id Translator::sys_f(uint32_t vec, uint32_t k) {
  const bool is_uint = vec == 0 || vec == 4 || vec == 5;
  const Id elem = is_uint ? t_uint : t_float;
  const Id ptr = b.op(spv::OpAccessChain, b.type_pointer(spv::StorageClassUniform, elem), {u_system, ci(int(vec)), ci(int(k))});
  const Id v = load(elem, ptr);
  return is_uint ? bitcast(t_float, v) : v;
}
Id Translator::bool_const(uint32_t k) {
  // xe_bool[k >> 7][(k >> 5) & 3] bit (k & 31).
  const Id ptr = b.op(spv::OpAccessChain, b.type_pointer(spv::StorageClassUniform, t_uint),
                      {u_boolloop, ci(0), ci(int((k >> 7) & 1)), ci(int((k >> 5) & 3))});
  const Id w = load(t_uint, ptr);
  const Id bit = b.op(spv::OpBitwiseAnd, t_uint, {b.op(spv::OpShiftRightLogical, t_uint, {w, cu(k & 31)}), cu(1)});
  return b.op(spv::OpINotEqual, t_bool, {bit, cu(0)});
}
Id Translator::loop_const(uint32_t k) {
  const Id ptr = b.op(spv::OpAccessChain, b.type_pointer(spv::StorageClassUniform, t_uint),
                      {u_boolloop, ci(1), ci(int((k >> 2) & 7)), ci(int(k & 3))});
  return load(t_uint, ptr);
}
Id Translator::fetch_dword(Id j) {
  const Id vec = b.op(spv::OpUMod, t_uint, {b.op(spv::OpShiftRightLogical, t_uint, {j, cu(2)}), cu(48)});
  const Id ptr = b.op(spv::OpAccessChain, b.type_pointer(spv::StorageClassUniform, t_uint),
                      {u_fetch, ci(0), vec, b.op(spv::OpBitwiseAnd, t_uint, {j, cu(3)})});
  return load(t_uint, ptr);
}

// ---- Inputs and outputs (the HLSL path's XeVsOut / XePsIn / XePsOut, hlsl.cpp:585-671) --------------------------
void Translator::declare_io() {
  const Id a16 = b.type_array(t_float4, 16);
  if (vertex) {
    in_vertex_index = b.global_variable(b.type_pointer(spv::StorageClassInput, t_int), spv::StorageClassInput);
    b.decorate(in_vertex_index, spv::DecorationBuiltIn, {uint32_t(spv::BuiltInVertexIndex)});
    out_interp = b.global_variable(b.type_pointer(spv::StorageClassOutput, a16), spv::StorageClassOutput);
    b.decorate(out_interp, spv::DecorationLocation, {0});
    out_position = b.global_variable(b.type_pointer(spv::StorageClassOutput, t_float4), spv::StorageClassOutput);
    b.decorate(out_position, spv::DecorationBuiltIn, {uint32_t(spv::BuiltInPosition)});
  } else {
    in_interp = b.global_variable(b.type_pointer(spv::StorageClassInput, a16), spv::StorageClassInput);
    b.decorate(in_interp, spv::DecorationLocation, {0});
    in_frag_coord = b.global_variable(b.type_pointer(spv::StorageClassInput, t_float4), spv::StorageClassInput);
    b.decorate(in_frag_coord, spv::DecorationBuiltIn, {uint32_t(spv::BuiltInFragCoord)});
    in_front_facing = b.global_variable(b.type_pointer(spv::StorageClassInput, t_bool), spv::StorageClassInput);
    b.decorate(in_front_facing, spv::DecorationBuiltIn, {uint32_t(spv::BuiltInFrontFacing)});
    if (!opt.no_color_outputs) {
      for (uint32_t i = 0; i < 4; ++i) {
        out_color[i] = b.global_variable(b.type_pointer(spv::StorageClassOutput, t_float4), spv::StorageClassOutput);
        b.decorate(out_color[i], spv::DecorationLocation, {i});
      }
    }
    if (an.writes_depth) {
      out_depth = b.global_variable(b.type_pointer(spv::StorageClassOutput, t_float), spv::StorageClassOutput);
      b.decorate(out_depth, spv::DecorationBuiltIn, {uint32_t(spv::BuiltInFragDepth)});
    }
  }
}

// ---- Operands and results (hlsl.cpp Operand4 / Operand1 / Reg / StoreFetch) ------------------------------------
Id Translator::reg_ptr(uint32_t index, Addressing addressing) {
  const Id ptr_t = b.type_pointer(spv::StorageClassFunction, t_float4);
  if (addressing == Addressing::kLoopRelative) {
    const Id al = bitcast(t_uint, load(t_int, v_aL));
    const Id i = b.op(spv::OpBitwiseAnd, t_uint, {b.op(spv::OpIAdd, t_uint, {cu(index), al}), cu(63)});
    return b.op(spv::OpAccessChain, ptr_t, {v_r, i});
  }
  return b.op(spv::OpAccessChain, ptr_t, {v_r, ci(int(std::min(index, reg_count - 1)))});
}

namespace {
// An absolute float constant c# (b1).
Id ConstantRead(Translator& t, const Operand& o) {
  const Id ptr_t = t.b.type_pointer(spv::StorageClassUniform, t.t_float4);
  return t.load(t.t_float4, t.b.op(spv::OpAccessChain, ptr_t, {t.u_float, t.ci(0), t.ci(int(std::min(o.index, 255u)))}));
}
}  // namespace

Id Translator::operand4(const Operand& o) {
  Id base;
  if (o.source == Source::kRegister) {
    base = load(t_float4, reg_ptr(o.index, o.addressing));
  } else if (o.source == Source::kConstantFloat) {
    if (o.addressing == Addressing::kAbsolute) {
      base = ConstantRead(*this, o);
    } else {
      // Relative: select per component on a bool4 splat of the range test.
      const Id rel = load(t_int, o.addressing == Addressing::kAddressRegisterRelative ? v_a0 : v_aL);
      const Id i = b.op(spv::OpIAdd, t_int, {ci(int(o.index)), rel});
      const Id in_range = b.op(spv::OpULessThan, t_bool, {bitcast(t_uint, i), cu(256)});
      const Id safe = select(t_int, in_range, i, ci(0));
      const Id v = load(t_float4, b.op(spv::OpAccessChain, b.type_pointer(spv::StorageClassUniform, t_float4),
                                       {u_float, ci(0), safe}));
      const Id m = b.op(spv::OpCompositeConstruct, t_bool4, {in_range, in_range, in_range, in_range});
      base = select(t_float4, m, v, b.const_null(t_float4));
    }
  } else {
    throw Refuse{"operand source is a fetch constant"};
  }
  // Swizzle: component i from components[min(i, count - 1)].
  std::vector<uint32_t> idx(4);
  bool identity = true;
  for (uint32_t i = 0; i < 4; ++i) {
    idx[i] = uint32_t(o.components[std::min(i, std::max(o.component_count, 1u) - 1)]) & 3;
    identity = identity && idx[i] == i;
  }
  Id v = identity ? base : b.op(spv::OpVectorShuffle, t_float4, {base, base, idx[0], idx[1], idx[2], idx[3]});
  if (o.absolute) v = b.glsl(GLSLstd450FAbs, t_float4, {v});
  if (o.negate) v = b.op(spv::OpFNegate, t_float4, {v});
  return v;
}

Id Translator::operand1(const Operand& o, uint32_t j) {
  Operand single = o;
  single.component_count = 1;
  single.components[0] = o.components[std::min(j, 3u)];
  single.absolute = false;
  single.negate = false;
  Id v = fx(operand4(single), 0);
  if (o.absolute) v = b.glsl(GLSLstd450FAbs, t_float, {v});
  if (o.negate) v = b.op(spv::OpFNegate, t_float, {v});
  return v;
}

void Translator::store_register_masked(const ucode::Result& r, Id value4) {
  const uint32_t mask = r.write_mask & 0xF;
  if (!mask) return;
  const Id ptr = reg_ptr(r.index, r.addressing);
  if (mask == 0xF) {
    store(ptr, value4);
    return;
  }
  const Id old = load(t_float4, ptr);
  std::vector<uint32_t> idx(4);
  for (uint32_t i = 0; i < 4; ++i) idx[i] = (mask >> i & 1) ? 4 + i : i;
  store(ptr, b.op(spv::OpVectorShuffle, t_float4, {old, value4, idx[0], idx[1], idx[2], idx[3]}));
}

void Translator::store_fetch_result(const ucode::Result& r, Id value4) {
  const uint32_t mask = r.write_mask & 0xF;
  if (!mask) return;
  const Id ptr = reg_ptr(r.index, r.addressing);
  Id cur = load(t_float4, ptr);
  for (uint32_t i = 0; i < 4; ++i) {
    if (!(mask >> i & 1)) continue;
    const Swizzle s = r.components[i];
    const Id c = s == Swizzle::k0 ? cf(0.0f) : s == Swizzle::k1 ? cf(1.0f) : fx(value4, uint32_t(s) & 3);
    cur = b.op(spv::OpCompositeInsert, t_float4, {c, cur, i});
  }
  store(ptr, cur);
}

void Translator::kill_if(Id condition) {
  if (vertex) return;  // a kill in a vertex shader does nothing (as the HLSL path)
  if_(condition, [&] {
    if (opt.demote_to_helper) b.op_no_result(spv::OpDemoteToHelperInvocation, {});
    else if (opt.spirv_version >= 0x00010600) b.terminate_invocation();  // as dxbc_spirv's terminate form
    else b.kill();
  });
}

// ---- Prologue / epilogue (hlsl.cpp:1586-1697) -------------------------------------------------------------------
void Translator::prologue() {
  const Id zero4 = b.const_null(t_float4);
  // r[0..n) = 0 and the state variables, as the HLSL path's declarations.
  const Id r_t = b.type_array(t_float4, reg_count);
  v_r = b.local_variable(b.type_pointer(spv::StorageClassFunction, r_t), b.const_null(r_t));
  auto local = [&](Id type) { return b.local_variable(b.type_pointer(spv::StorageClassFunction, type), b.const_null(type)); };
  v_ps = local(t_float);
  v_p0 = local(t_bool);
  v_a0 = local(t_int);
  v_aL = local(t_int);
  const Id u4 = b.type_array(t_uint, 4);
  v_loop_depth = local(t_uint);
  v_loop_iter = local(u4);
  v_loop_lc = local(u4);
  v_call_depth = local(t_uint);
  v_ret = local(u4);
  v_pc = local(t_uint);
  v_guard = local(t_uint);
  v_lod = local(t_float);
  v_grad_h = local(t_float3);
  v_grad_v = local(t_float3);
  v_oexport = local(t_float4);
  v_vfa = local(t_uint);
  if (vertex) {
    v_o = local(b.type_array(t_float4, 16));
    v_opos = local(t_float4);
    v_opts = local(t_float4);
    // r0.x = the vertex index plus the device's offset (patch 0028 form when asked).
    const Id vid = bitcast(t_uint, load(t_int, in_vertex_index));
    const Id off = sys_u(0, 1);
    Id x;
    if (opt.vertex_index_clamp) {
      const Id masked = b.op(spv::OpBitwiseAnd, t_uint, {b.op(spv::OpIAdd, t_uint, {vid, off}), cu(0xFFFFFF)});
      const Id lo = b.glsl(GLSLstd450UMax, t_uint, {masked, sys_u(5, 0)});
      x = b.op(spv::OpConvertUToF, t_float, {b.glsl(GLSLstd450UMin, t_uint, {lo, sys_u(5, 1)})});
    } else {
      x = b.op(spv::OpConvertSToF, t_float, {b.op(spv::OpIAdd, t_int, {bitcast(t_int, vid), bitcast(t_int, off)})});
    }
    const Id r0 = reg_ptr(0, Addressing::kAbsolute);
    store(r0, b.op(spv::OpCompositeInsert, t_float4, {x, load(t_float4, r0), 0}));
    static_cast<void>(zero4);
  } else {
    v_oc = local(b.type_array(t_float4, 4));
    v_odepth = local(t_float4);
    const Id frag = load(t_float4, in_frag_coord);
    store(v_odepth, b.op(spv::OpCompositeInsert, t_float4, {fx(frag, 2), b.const_null(t_float4), 0}));
    // Interpolators into r0-r15 per the device's mask (sys0.z).
    const Id mask = sys_u(0, 2);
    const uint32_t n = std::min(reg_count, 16u);
    for (uint32_t i = 0; i < n; ++i) {
      const Id on = b.op(spv::OpINotEqual, t_bool, {b.op(spv::OpBitwiseAnd, t_uint, {mask, cu(1u << i)}), cu(0)});
      if_(on, [&] {
        const Id src = load(t_float4, b.op(spv::OpAccessChain, b.type_pointer(spv::StorageClassInput, t_float4),
                                           {in_interp, ci(int(i))}));
        store(reg_ptr(i, Addressing::kAbsolute), src);
      });
    }
    // Pixel parameters (ps_param_gen): sys0.w bit 31 on, bits 0-3 the register, bits 8-11 the pixel scale.
    const Id w = sys_u(0, 3);
    const Id gen_on = b.op(spv::OpINotEqual, t_bool, {b.op(spv::OpBitwiseAnd, t_uint, {w, cu(0x80000000u)}), cu(0)});
    if_(gen_on, [&] {
      const Id scale_u = b.glsl(GLSLstd450UMax, t_uint,
                                {b.op(spv::OpBitwiseAnd, t_uint, {b.op(spv::OpShiftRightLogical, t_uint, {w, cu(8)}), cu(15)}), cu(1)});
      const Id rs = b.op(spv::OpConvertUToF, t_float, {scale_u});
      const Id xy = b.op(spv::OpVectorShuffle, t_float2, {frag, frag, 0, 1});
      const Id scaled = fop(spv::OpFSub, t_float2, fop(spv::OpFDiv, t_float2, xy, b.op(spv::OpCompositeConstruct, t_float2, {rs, rs})),
                            b.op(spv::OpCompositeConstruct, t_float2, {cf(0.5f), cf(0.5f)}));
      const Id floored = b.glsl(GLSLstd450Floor, t_float2, {xy});
      const Id big = b.op(spv::OpFOrdGreaterThan, t_bool, {rs, cf(1.0f)});
      const Id pg_xy = select(t_float2, b.op(spv::OpCompositeConstruct, b.type_vector(t_bool, 2), {big, big}), scaled, floored);
      Id pgx = fx(pg_xy, 0);
      // Back-facing polygon: the sign bit of x (on the bits).
      const Id poly = b.op(spv::OpINotEqual, t_bool, {b.op(spv::OpBitwiseAnd, t_uint, {sys_u(0, 0), cu(8)}), cu(0)});
      const Id back = b.op(spv::OpLogicalAnd, t_bool, {poly, b.op(spv::OpLogicalNot, t_bool, {load(t_bool, in_front_facing)})});
      pgx = select(t_float, back, bitcast(t_float, b.op(spv::OpBitwiseOr, t_uint, {bitcast(t_uint, pgx), cu(0x80000000u)})), pgx);
      const Id line = b.op(spv::OpINotEqual, t_bool, {b.op(spv::OpBitwiseAnd, t_uint, {sys_u(0, 0), cu(16)}), cu(0)});
      const Id pgz = select(t_float, line, b.const_float_bits(0x80000000u), cf(0.0f));
      const Id pg = f4(pgx, fx(pg_xy, 1), pgz, cf(0.0f));
      const Id reg = b.op(spv::OpBitwiseAnd, t_uint, {w, cu(15)});
      for (uint32_t i = 0; i < n; ++i) {
        if_(b.op(spv::OpIEqual, t_bool, {reg, cu(i)}), [&] { store(reg_ptr(i, Addressing::kAbsolute), pg); });
      }
    });
  }
}

void Translator::epilogue() {
  if (vertex) {
    // Position completion (Xenia's CompleteVertexOrDomainShader; sys0.x bits 0-2 as the renderer sets them).
    Id pos = load(t_float4, v_opos);
    const Id flags = sys_u(0, 0);
    auto flag = [&](uint32_t bit) {
      return b.op(spv::OpINotEqual, t_bool, {b.op(spv::OpBitwiseAnd, t_uint, {flags, cu(bit)}), cu(0)});
    };
    Id w = fx(pos, 3);
    w = select(t_float, flag(1), w, fop(spv::OpFDiv, t_float, cf(1.0f), w));  // bit 0 clear: W is 1/W
    Id x = fx(pos, 0), y = fx(pos, 1), z = fx(pos, 2);
    x = select(t_float, flag(2), fop(spv::OpFMul, t_float, x, w), x);
    y = select(t_float, flag(2), fop(spv::OpFMul, t_float, y, w), y);
    z = select(t_float, flag(4), fop(spv::OpFMul, t_float, z, w), z);
    const Id xyz = b.op(spv::OpCompositeConstruct, t_float3, {x, y, z});
    const Id scale = b.op(spv::OpVectorShuffle, t_float3, {load(t_float4, b.op(spv::OpAccessChain,
                                                              b.type_pointer(spv::StorageClassUniform, t_float4), {u_system, ci(1)})),
                                                           b.const_null(t_float4), 0, 1, 2});
    const Id offset = b.op(spv::OpVectorShuffle, t_float3, {load(t_float4, b.op(spv::OpAccessChain,
                                                               b.type_pointer(spv::StorageClassUniform, t_float4), {u_system, ci(2)})),
                                                            b.const_null(t_float4), 0, 1, 2});
    const Id ws = b.op(spv::OpCompositeConstruct, t_float3, {w, w, w});
    const Id outxyz = fop(spv::OpFAdd, t_float3, fop(spv::OpFMul, t_float3, xyz, scale), fop(spv::OpFMul, t_float3, offset, ws));
    store(out_position, f4(fx(outxyz, 0), fx(outxyz, 1), fx(outxyz, 2), w));
    store(out_interp, load(b.type_array(t_float4, 16), v_o));
    return;
  }
  // Pixel: the alpha test on oC0.w (unless this is the no-alpha-test variant), then colour * 2^exp_bias, depth.
  const Id oc_t = b.type_array(t_float4, 4);
  const Id oc = load(oc_t, v_oc);
  if (!opt.no_alpha_test) {
    const Id a = fx(comp(oc, 0, t_float4), 3);
    const Id on = b.op(spv::OpINotEqual, t_bool, {b.op(spv::OpBitwiseAnd, t_uint, {sys_u(0, 0), cu(32)}), cu(0)});
    const Id ref = sys_f(4, 1);
    const Id fn = b.op(spv::OpBitwiseAnd, t_uint, {sys_u(4, 0), cu(7)});
    // pass = fn 0 never, 1 <, 2 ==, 3 <=, 4 >, 5 != (not ==), 6 >=, 7 always.
    const Id lt = b.op(spv::OpFOrdLessThan, t_bool, {a, ref});
    const Id eq = b.op(spv::OpFOrdEqual, t_bool, {a, ref});
    const Id gt = b.op(spv::OpFOrdGreaterThan, t_bool, {a, ref});
    auto is = [&](uint32_t v) { return b.op(spv::OpIEqual, t_bool, {fn, cu(v)}); };
    auto or_ = [&](Id x, Id y) { return b.op(spv::OpLogicalOr, t_bool, {x, y}); };
    auto and_ = [&](Id x, Id y) { return b.op(spv::OpLogicalAnd, t_bool, {x, y}); };
    Id pass = is(7);
    pass = or_(pass, and_(is(1), lt));
    pass = or_(pass, and_(is(2), eq));
    pass = or_(pass, and_(is(3), or_(lt, eq)));
    pass = or_(pass, and_(is(4), gt));
    pass = or_(pass, and_(is(5), b.op(spv::OpLogicalNot, t_bool, {eq})));
    pass = or_(pass, and_(is(6), or_(gt, eq)));
    const Id fail = and_(on, b.op(spv::OpLogicalNot, t_bool, {pass}));
    kill_if(fail);
  }
  if (!opt.no_color_outputs) {
    for (uint32_t i = 0; i < 4; ++i) {
      const Id c = comp(oc, i, t_float4);
      const Id s = sys_f(3, i);
      store(out_color[i], b.op(spv::OpVectorTimesScalar, t_float4, {c, s}));
    }
  }
  if (out_depth) store(out_depth, fx(load(t_float4, v_odepth), 0));
}

// ---- Control flow (hlsl.cpp EmitStraightLine / EmitPcLoop) ----------------------------------------------------
namespace {
bool IsExec(CfOpcode op) {
  switch (op) {
    case CfOpcode::kExec: case CfOpcode::kExecEnd: case CfOpcode::kCondExec: case CfOpcode::kCondExecEnd:
    case CfOpcode::kCondExecPred: case CfOpcode::kCondExecPredEnd: case CfOpcode::kCondExecPredClean:
    case CfOpcode::kCondExecPredCleanEnd:
      return true;
    default:
      return false;
  }
}
}  // namespace

Id Translator::exec_condition(const ControlFlow& cf, bool branch) {
  const ControlFlow::ExecType type = branch ? cf.branch_type : cf.exec_type;
  if (type == ControlFlow::ExecType::kConditional) {
    const Id v = bool_const(cf.bool_constant);
    return cf.condition ? v : b.op(spv::OpLogicalNot, t_bool, {v});
  }
  if (type == ControlFlow::ExecType::kPredicated) {
    const Id v = load(t_bool, v_p0);
    return cf.condition ? v : b.op(spv::OpLogicalNot, t_bool, {v});
  }
  return 0;
}

void Translator::emit_exec_body(const ControlFlow& cf) {
  for (const Instruction& ins : cf.instructions) {
    b.ensure_block();
    switch (ins.kind) {
      case Instruction::Kind::kAlu: {
        uint8_t rtz = 0;
        if (vertex && opt.vs_round_toward_zero) rtz = rtz_marks.At(ins.address);
        emit_alu(ins.alu, rtz);
        break;
      }
      case Instruction::Kind::kVertexFetch: emit_vertex_fetch(ins.vfetch); break;
      case Instruction::Kind::kTextureFetch: emit_texture_fetch(ins.tfetch); break;
    }
  }
}

// No jumps, loops or calls: a loop that runs once, exec_end = break.
void Translator::emit_straight_line(Id) {
  const Id header = b.make_id(), body = b.make_id(), cont = b.make_id(), merge = b.make_id();
  b.branch(header);
  b.begin_block(header);
  b.loop_merge(merge, cont);
  b.branch(body);
  b.begin_block(body);
  for (const ControlFlow& cf : p.control_flow) {
    if (!IsExec(cf.opcode)) continue;
    b.ensure_block();
    const Id c = exec_condition(cf, false);
    auto run = [&] {
      emit_exec_body(cf);
      if (cf.exec_end) {
        b.ensure_block();
        b.branch(merge);  // break
      }
    };
    if (c) if_(c, run);
    else run();
  }
  b.ensure_block();
  b.branch(cont);
  b.begin_block(cont);
  b.branch_conditional(b.const_bool(false), header, merge);
  b.begin_block(merge);
}

// Jumps, loops or calls: a pc loop with one switch case per control flow instruction (as the HLSL path's pc loop).
void Translator::emit_pc_loop() {
  store(v_pc, cu(0));
  store(v_guard, cu(1));  // the first pass
  const Id header = b.make_id(), dispatch = b.make_id(), cont = b.make_id(), merge = b.make_id(), sw_merge = b.make_id();
  b.branch(header);
  b.begin_block(header);
  b.loop_merge(merge, cont);
  b.branch(dispatch);
  b.begin_block(dispatch);
  const Id pc = load(t_uint, v_pc);
  std::vector<std::pair<uint32_t, Id>> cases;
  for (const ControlFlow& cf : p.control_flow) cases.push_back({cf.index, b.make_id()});
  b.selection_merge(sw_merge);
  b.switch_(pc, sw_merge, cases);
  auto go = [&](uint32_t target) {
    store(v_pc, cu(target));
    b.branch(cont);
  };
  auto set_pc = [&](uint32_t target) { store(v_pc, cu(target)); };
  const Id u4p = b.type_pointer(spv::StorageClassFunction, t_uint);
  auto al_of = [&](Id it, Id lc) {
    // clamp(int(it) * (int(lc << 8) >> 24) + int((lc >> 8) & 0xFF), -256, 256)
    const Id step = b.op(spv::OpShiftRightArithmetic, t_int, {bitcast(t_int, b.op(spv::OpShiftLeftLogical, t_uint, {lc, cu(8)})), ci(24)});
    const Id init = bitcast(t_int, b.op(spv::OpBitwiseAnd, t_uint, {b.op(spv::OpShiftRightLogical, t_uint, {lc, cu(8)}), cu(0xFF)}));
    const Id v = b.op(spv::OpIAdd, t_int, {b.op(spv::OpIMul, t_int, {bitcast(t_int, it), step}), init});
    return b.glsl(GLSLstd450SClamp, t_int, {v, ci(-256), ci(256)});
  };
  for (size_t n = 0; n < p.control_flow.size(); ++n) {
    const ControlFlow& cf = p.control_flow[n];
    const uint32_t k = cf.index;
    b.begin_block(cases[n].second);
    if (IsExec(cf.opcode)) {
      const Id c = exec_condition(cf, false);
      auto run = [&] {
        emit_exec_body(cf);
        if (cf.exec_end) {
          b.ensure_block();
          go(kEndPc);
        }
      };
      if (c) if_(c, run);
      else run();
      b.ensure_block();
      go(k + 1);
      continue;
    }
    switch (cf.opcode) {
      case CfOpcode::kLoopStart: {
        const Id lc = loop_const(cf.loop_constant);
        const Id depth = load(t_uint, v_loop_depth);
        Id it = cu(0);
        if (cf.repeat) {
          const Id has = b.op(spv::OpUGreaterThan, t_bool, {depth, cu(0)});
          const Id prev = b.op(spv::OpISub, t_uint, {select(t_uint, has, depth, cu(1)), cu(1)});
          const Id prev_it = load(t_uint, b.op(spv::OpAccessChain, u4p, {v_loop_iter, prev}));
          it = select(t_uint, has, prev_it, cu(0));
        }
        const Id skip = b.op(spv::OpLogicalOr, t_bool, {b.op(spv::OpUGreaterThanEqual, t_bool, {depth, cu(4)}),
                                                        b.op(spv::OpUGreaterThanEqual, t_bool, {it, b.op(spv::OpBitwiseAnd, t_uint, {lc, cu(0xFF)})})});
        const Id skip_l = b.make_id(), enter_l = b.make_id(), after = b.make_id();
        b.selection_merge(after);
        b.branch_conditional(skip, skip_l, enter_l);
        b.begin_block(skip_l);
        set_pc(cf.target);
        b.branch(after);
        b.begin_block(enter_l);
        const Id safe_depth = b.glsl(GLSLstd450UMin, t_uint, {depth, cu(3)});
        store(b.op(spv::OpAccessChain, u4p, {v_loop_iter, safe_depth}), it);
        store(b.op(spv::OpAccessChain, u4p, {v_loop_lc, safe_depth}), lc);
        store(v_loop_depth, b.op(spv::OpIAdd, t_uint, {depth, cu(1)}));
        store(v_aL, al_of(it, lc));
        set_pc(k + 1);
        b.branch(after);
        b.begin_block(after);
        b.branch(cont);
        break;
      }
      case CfOpcode::kLoopEnd: {
        const Id depth = load(t_uint, v_loop_depth);
        const Id active = b.op(spv::OpUGreaterThan, t_bool, {depth, cu(0)});
        const Id on_l = b.make_id(), after = b.make_id();
        set_pc(k + 1);
        b.selection_merge(after);
        b.branch_conditional(active, on_l, after);
        b.begin_block(on_l);
        {
          const Id d = b.op(spv::OpISub, t_uint, {depth, cu(1)});
          const Id it_ptr = b.op(spv::OpAccessChain, u4p, {v_loop_iter, d});
          const Id it = b.op(spv::OpIAdd, t_uint, {load(t_uint, it_ptr), cu(1)});
          store(it_ptr, it);
          const Id lc = load(t_uint, b.op(spv::OpAccessChain, u4p, {v_loop_lc, d}));
          Id again = b.op(spv::OpULessThan, t_bool, {it, b.op(spv::OpBitwiseAnd, t_uint, {lc, cu(0xFF)})});
          if (cf.predicated_break) {
            Id pb = load(t_bool, v_p0);
            if (!cf.condition) pb = b.op(spv::OpLogicalNot, t_bool, {pb});
            again = b.op(spv::OpLogicalAnd, t_bool, {again, b.op(spv::OpLogicalNot, t_bool, {pb})});
          }
          const Id again_l = b.make_id(), done_l = b.make_id(), inner = b.make_id();
          b.selection_merge(inner);
          b.branch_conditional(again, again_l, done_l);
          b.begin_block(again_l);
          store(v_aL, al_of(it, lc));
          set_pc(cf.target);
          b.branch(inner);
          b.begin_block(done_l);
          store(v_loop_depth, d);
          const Id outer = b.op(spv::OpUGreaterThan, t_bool, {d, cu(0)});
          const Id od = b.op(spv::OpISub, t_uint, {select(t_uint, outer, d, cu(1)), cu(1)});
          const Id oal = al_of(load(t_uint, b.op(spv::OpAccessChain, u4p, {v_loop_iter, od})),
                               load(t_uint, b.op(spv::OpAccessChain, u4p, {v_loop_lc, od})));
          store(v_aL, select(t_int, outer, oal, ci(0)));
          b.branch(inner);
          b.begin_block(inner);
          b.branch(after);
        }
        b.begin_block(after);
        b.branch(cont);
        break;
      }
      case CfOpcode::kCondCall: {
        const Id depth = load(t_uint, v_call_depth);
        Id c = b.op(spv::OpULessThan, t_bool, {depth, cu(4)});
        if (const Id bc = exec_condition(cf, true)) c = b.op(spv::OpLogicalAnd, t_bool, {bc, c});
        set_pc(k + 1);
        if_(c, [&] {
          store(b.op(spv::OpAccessChain, u4p, {v_ret, b.glsl(GLSLstd450UMin, t_uint, {depth, cu(3)})}), cu(k + 1));
          store(v_call_depth, b.op(spv::OpIAdd, t_uint, {depth, cu(1)}));
          set_pc(cf.target);
        });
        b.branch(cont);
        break;
      }
      case CfOpcode::kReturn: {
        const Id depth = load(t_uint, v_call_depth);
        set_pc(k + 1);
        if_(b.op(spv::OpUGreaterThan, t_bool, {depth, cu(0)}), [&] {
          const Id d = b.op(spv::OpISub, t_uint, {depth, cu(1)});
          store(v_call_depth, d);
          store(v_pc, load(t_uint, b.op(spv::OpAccessChain, u4p, {v_ret, d})));
        });
        b.branch(cont);
        break;
      }
      case CfOpcode::kCondJmp: {
        const Id c = exec_condition(cf, true);
        if (!c) {
          go(cf.target);
        } else {
          set_pc(k + 1);
          if_(c, [&] { set_pc(cf.target); });
          b.branch(cont);
        }
        break;
      }
      default:
        go(k + 1);
        break;
    }
  }
  b.begin_block(sw_merge);
  set_pc(kEndPc);  // past the last instruction: done
  b.branch(cont);
  b.begin_block(cont);
  // The HLSL path's pc loop runs forward through every instruction in one pass and starts a new pass only for a jump
  // back (or the same instruction); its guard (65536) counts passes - so does this one.
  const Id new_pc = load(t_uint, v_pc);
  const Id back = b.op(spv::OpULessThanEqual, t_bool, {new_pc, pc});
  const Id g = b.op(spv::OpIAdd, t_uint, {load(t_uint, v_guard), select(t_uint, back, cu(1), cu(0))});
  store(v_guard, g);
  const Id more = b.op(spv::OpLogicalAnd, t_bool, {b.op(spv::OpINotEqual, t_bool, {new_pc, cu(kEndPc)}),
                                                    b.op(spv::OpULessThanEqual, t_bool, {g, cu(kGuard)})});
  b.branch_conditional(more, header, merge);
  b.begin_block(merge);
}

// ---- The whole module ------------------------------------------------------------------------------------------
Result Translator::Run() {
  Result out;
  out.pixel = !vertex;
  an = ucode::Analyze(p);
  if (vertex && opt.vs_round_toward_zero) rtz_marks = ucode::MarkRoundingSensitive(p);
  for (const auto& issue : p.issues) {
    if (issue.kind == Issue::Kind::kInstructionPastEnd) throw Refuse{"decoder: instruction past the end"};
  }
  if (an.memexport_address_written || an.memexport_data_written) throw Refuse{"memexport (not yet)"};
  if (!opt.image_view_format_swizzle && an.texture_fetch_constants_used)
    throw Refuse{"texture swizzle in the shader (views without swizzle, MoltenVK) (not yet)"};
  reg_count = an.uses_register_dynamic_addressing ? 64u
                                                  : std::max(an.register_static_bound, vertex ? 1u : 16u);
  reg_count = std::min(reg_count, 64u);

  b.add_capability(spv::CapabilityShader);
  t_void = b.type_void();
  t_bool = b.type_bool();
  t_int = b.type_int(true);
  t_uint = b.type_int(false);
  t_float = b.type_float();
  t_float2 = b.type_vector(t_float, 2);
  t_float3 = b.type_vector(t_float, 3);
  t_float4 = b.type_vector(t_float, 4);
  t_int4 = b.type_vector(t_int, 4);
  t_uint2 = b.type_vector(t_uint, 2);
  t_uint4 = b.type_vector(t_uint, 4);
  t_bool4 = b.type_vector(t_bool, 4);
  declare_resources();
  declare_io();

  const Id main = b.make_id();
  b.begin_function(main, t_void, b.type_function(t_void));
  prologue();  // at the start of the body (it branches; locals still go to the first block's head)

  bool needs_pc = false;
  for (const ControlFlow& cf : p.control_flow) {
    switch (cf.opcode) {
      case CfOpcode::kLoopStart: case CfOpcode::kLoopEnd: case CfOpcode::kCondCall: case CfOpcode::kReturn:
      case CfOpcode::kCondJmp:
        needs_pc = true;
        break;
      default: break;
    }
  }
  if (needs_pc) emit_pc_loop();
  else emit_straight_line(0);
  b.ensure_block();
  epilogue();
  b.ensure_block();
  b.return_void();
  b.end_function();

  b.set_entry_point(vertex ? spv::ExecutionModelVertex : spv::ExecutionModelFragment, main, "main");
  if (!vertex) {
    b.add_execution_mode(main, spv::ExecutionModeOriginUpperLeft);
    if (out_depth) b.add_execution_mode(main, spv::ExecutionModeDepthReplacing);
  }
  if (opt.float_controls_preserve) b.add_execution_mode(main, spv::ExecutionModeSignedZeroInfNanPreserve, {32});
  if (vertex && opt.rounding_mode_rtz) b.add_execution_mode(main, spv::ExecutionModeRoundingModeRTZ, {32});

  out.words = b.finish();
  out.ok = true;
  out.writes_depth = out_depth != 0;
  out.interpolators_written = an.interpolators_written;
  out.texture_slots_2d = slots_2d;
  out.texture_slots_3d = slots_3d;
  out.texture_slots_cube = slots_cube;
  out.uses_shared_memory = sb_shared != 0;
  {
    uint32_t n = 0;
    for (uint32_t i = 0; i < 256; ++i)
      if (an.float_constants_read.test(i)) n = i + 1;
    out.float_constants = an.uses_float_constants_dynamic ? 256u : n;
  }
  return out;
}

Result Translate(const ucode::Program& program, const Options& options) {
  try {
    Translator t(program, options);
    return t.Run();
  } catch (const Refuse& r) {
    Result out;
    out.refused = r.why;
    out.pixel = !program.is_vertex_shader;
    return out;
  }
}

}  // namespace xenos::spirv_xlat
