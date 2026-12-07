// Layer 0: the SPIR-V translator's vertex and texture fetches. Phase A: the same rules as the renderer's other paths
// (hlsl.cpp EmitVertexFetch / xe_vf_word / xe_vf_unpack and EmitTextureFetch / xe_tex_post), so the differential
// tester can prove agreement. Each fetch is specialised at translation time (its format, signedness and normalisation
// are in the instruction). Our own code (MIT).
#include <cmath>

#include "spirv_xlat_internal.h"

namespace xenos::spirv_xlat {

using namespace ucode;

namespace {

// Guest memory (t96) and the upload ring (t97): read-only storage buffers of uint at set 1.
Id StorageBuffer(Translator& t, uint32_t binding) {
  const Id rt = t.b.type_runtime_array(t.t_uint);
  t.b.decorate(rt, spv::DecorationArrayStride, {4});
  const Id s = t.b.type_struct({rt});
  t.b.decorate(s, spv::DecorationBlock);
  t.b.decorate_member(s, 0, spv::DecorationOffset, {0});
  t.b.decorate_member(s, 0, spv::DecorationNonWritable);
  const Id v = t.b.global_variable(t.b.type_pointer(spv::StorageClassStorageBuffer, s), spv::StorageClassStorageBuffer);
  t.b.decorate(v, spv::DecorationDescriptorSet, {1});
  t.b.decorate(v, spv::DecorationBinding, {binding});
  return v;
}

struct Fetch {
  Translator& t;
  ModuleBuilder& b;
  Id u(uint32_t v) { return t.cu(v); }
  Id band(Id a, Id c) { return b.op(spv::OpBitwiseAnd, t.t_uint, {a, c}); }
  Id bor(Id a, Id c) { return b.op(spv::OpBitwiseOr, t.t_uint, {a, c}); }
  Id shr(Id a, uint32_t n) { return b.op(spv::OpShiftRightLogical, t.t_uint, {a, u(n)}); }
  Id shl(Id a, uint32_t n) { return b.op(spv::OpShiftLeftLogical, t.t_uint, {a, u(n)}); }
  Id eq(Id a, Id c) { return b.op(spv::OpIEqual, t.t_bool, {a, c}); }

  // xe_swap(v, e): e 1 / 2 swap bytes in halves, e 2 / 3 swap halves.
  Id swap(Id v, Id e) {
    const Id bytes = bor(shl(band(v, u(0x00FF00FFu)), 8), band(shr(v, 8), u(0x00FF00FFu)));
    const Id e1 = b.op(spv::OpLogicalOr, t.t_bool, {eq(e, u(1)), eq(e, u(2))});
    const Id v1 = t.select(t.t_uint, e1, bytes, v);
    const Id halves = bor(shl(v1, 16), shr(v1, 16));
    const Id e2 = b.op(spv::OpLogicalOr, t.t_bool, {eq(e, u(2)), eq(e, u(3))});
    return t.select(t.t_uint, e2, halves, v1);
  }

  // xe_vf_word(dw, fdw0, fdw1): 0 outside [address, address + size); ring when dw1 bit 31 and type 3; else masked.
  Id word(Id dw, Id fdw0, Id fdw1) {
    const Id base = shr(fdw0, 2), size = band(shr(fdw1, 2), u(0xFFFFFF));
    const Id inside = b.op(spv::OpLogicalAnd, t.t_bool,
                           {b.op(spv::OpUGreaterThanEqual, t.t_bool, {dw, base}),
                            b.op(spv::OpULessThan, t.t_bool, {b.op(spv::OpISub, t.t_uint, {dw, base}), size})});
    const Id ring = b.op(spv::OpLogicalAnd, t.t_bool, {b.op(spv::OpINotEqual, t.t_bool, {band(fdw1, u(0x80000000u)), u(0)}),
                                                       eq(band(fdw0, u(3)), u(3))});
    if (!t.sb_shared) t.sb_shared = StorageBuffer(t, 96);
    if (!t.sb_ring) t.sb_ring = StorageBuffer(t, 97);
    const Id ptr_t = b.type_pointer(spv::StorageClassStorageBuffer, t.t_uint);
    // The guest-memory load is always made (its index is masked into the buffer); the ring load only where the
    // constant is the ring (its index is a ring offset) - then the Phi picks one, as xe_vf_word's two loads.
    const Id shared_dw = band(dw, u(0x07FFFFFFu));
    const Id from_shared = t.load(t.t_uint, b.op(spv::OpAccessChain, ptr_t, {t.sb_shared, t.ci(0), shared_dw}));
    Id raw = from_shared;
    {
      const Id ring_l = b.make_id(), merge = b.make_id(), here = b.current_block();
      b.selection_merge(merge);
      b.branch_conditional(ring, ring_l, merge);
      b.begin_block(ring_l);
      const Id from_ring = t.load(t.t_uint, b.op(spv::OpAccessChain, ptr_t, {t.sb_ring, t.ci(0), dw}));
      b.branch(merge);
      b.begin_block(merge);
      raw = b.op(spv::OpPhi, t.t_uint, {from_ring, ring_l, from_shared, here});
    }
    const Id swapped = swap(raw, band(fdw1, u(3)));
    return t.select(t.t_uint, inside, swapped, u(0));
  }

  // xe_unorm_recip(m): the float reciprocal of 2^n - 1 as a bit pattern.
  Id unorm_recip(uint32_t m) {
    switch (m) {
      case 1: return t.cf(1.0f);
      case 3: return b.const_float_bits(0x3EAAAAABu);
      case 127: return b.const_float_bits(0x3C010204u);
      case 255: return b.const_float_bits(0x3B808081u);
      case 511: return b.const_float_bits(0x3B004020u);
      case 1023: return b.const_float_bits(0x3A802008u);
      case 2047: return b.const_float_bits(0x3A001002u);
      case 32767: return b.const_float_bits(0x38000100u);
      case 65535: return b.const_float_bits(0x37800080u);
      default: return t.fop(spv::OpFDiv, t.t_float, t.cf(1.0f), t.cf(float(m)));
    }
  }
  // xe_unpack_packed(w, width, offset, sgn, norm, nozero), with the format's constants known here.
  Id packed(Id w, uint32_t width, uint32_t offset, bool sgn, bool norm, bool nozero) {
    if (sgn) {
      const Id shifted = shl(w, 32 - (width + offset));
      const Id v_i = b.op(spv::OpShiftRightArithmetic, t.t_int, {t.bitcast(t.t_int, shifted), t.ci(int(32 - width))});
      Id v = b.op(spv::OpConvertSToF, t.t_float, {v_i});
      if (norm) {
        if (nozero) {
          const Id z = unorm_recip((1u << width) - 1);
          const Id p = t.fop(spv::OpFMul, t.t_float, v, t.fop(spv::OpFMul, t.t_float, t.cf(2.0f), z));
          v = t.fop(spv::OpFAdd, t.t_float, p, z);
        } else {
          const Id p = t.fop(spv::OpFMul, t.t_float, v, unorm_recip((1u << (width - 1)) - 1));
          v = t.select(t.t_float, b.op(spv::OpFOrdGreaterThan, t.t_bool, {p, t.cf(-1.0f)}), p, t.cf(-1.0f));
        }
      }
      return v;
    }
    const Id bits = band(shr(w, offset), u(width >= 32 ? 0xFFFFFFFFu : (1u << width) - 1));
    Id v = b.op(spv::OpConvertUToF, t.t_float, {bits});
    if (norm) v = t.fop(spv::OpFMul, t.t_float, v, unorm_recip((1u << width) - 1));
    return v;
  }
  Id unpack32(Id w, bool sgn, bool norm, bool nozero) {
    if (sgn) {
      const Id v = b.op(spv::OpConvertSToF, t.t_float, {t.bitcast(t.t_int, w)});
      if (!norm) return v;
      const Id p = t.fop(spv::OpFMul, t.t_float, v, b.const_float_bits(0x30000000u));
      return nozero ? t.fop(spv::OpFAdd, t.t_float, p, b.const_float_bits(0x2F800000u)) : p;
    }
    const Id v = b.op(spv::OpConvertUToF, t.t_float, {w});
    return norm ? t.fop(spv::OpFMul, t.t_float, v, b.const_float_bits(0x2F800000u)) : v;
  }
  // xe_half_ext(h): extended-range half (exponent 31 ordinary, denormals flushed).
  Id half_ext(Id h) {
    const Id e = band(shr(h, 10), u(31));
    const Id sign = shl(band(h, u(0x8000)), 16);
    const Id body = bor(shl(b.op(spv::OpIAdd, t.t_uint, {e, u(112)}), 23), shl(band(h, u(1023)), 13));
    return t.bitcast(t.t_float, t.select(t.t_uint, b.op(spv::OpINotEqual, t.t_bool, {e, u(0)}), bor(sign, body), sign));
  }
};

}  // namespace

void Translator::emit_vertex_fetch(const VertexFetch& f) {
  auto body = [&] {
    Fetch fe{*this, b};
    const uint32_t vf = f.fetch_constant;
    const Id fdw0 = fetch_dword(cu(vf * 2)), fdw1 = fetch_dword(cu(vf * 2 + 1));
    if (!f.mini) {
      // vidx = ftoi(floor(index [+ 0.5])) (NaN -> 0, saturated); vfa = (fdw0 >> 2) + uint(vidx) * stride.
      Id idx = operand1(f.address, 0);
      if (f.index_rounded) idx = fop(spv::OpFAdd, t_float, idx, cf(0.5f));
      const Id fl = b.glsl(GLSLstd450Floor, t_float, {idx});
      const Id nan = b.op(spv::OpIsNan, t_bool, {fl});
      const Id hi = b.op(spv::OpFOrdGreaterThanEqual, t_bool, {fl, cf(2147483648.0f)});
      const Id lo = b.op(spv::OpFOrdLessThanEqual, t_bool, {fl, cf(-2147483648.0f)});
      const Id safe = select(t_float, b.op(spv::OpLogicalOr, t_bool, {b.op(spv::OpLogicalOr, t_bool, {nan, hi}), lo}), cf(0.0f), fl);
      Id vi = b.op(spv::OpConvertFToS, t_int, {safe});
      vi = select(t_int, nan, ci(0), select(t_int, hi, ci(0x7FFFFFFF), select(t_int, lo, ci(int(0x80000000u)), vi)));
      store(v_vfa, b.op(spv::OpIAdd, t_uint, {fe.shr(fdw0, 2), b.op(spv::OpIMul, t_uint, {bitcast(t_uint, vi), cu(f.stride)})}));
    }
    Id vv = b.const_null(t_float4);
    if (f.data_format != 0) {
      uint32_t words = 1;
      switch (f.data_format) {
        case 26: case 32: case 34: case 37: words = 2; break;
        case 57: words = 3; break;
        case 35: case 38: words = 4; break;
        default: break;
      }
      const Id vfa = load(t_uint, v_vfa);
      Id w[4] = {cu(0), cu(0), cu(0), cu(0)};
      for (uint32_t i = 0; i < words; ++i)
        w[i] = fe.word(b.op(spv::OpIAdd, t_uint, {vfa, bitcast(t_uint, ci(f.offset + int32_t(i)))}), fdw0, fdw1);
      const bool sg = f.is_signed, nm = !f.is_integer, nz = f.signed_rf_mode;
      const Id z = cf(0.0f);
      auto lo16 = [&](Id v) { return fe.band(v, cu(0xFFFF)); };
      switch (f.data_format) {
        case 6: vv = f4(fe.packed(w[0], 8, 0, sg, nm, nz), fe.packed(w[0], 8, 8, sg, nm, nz), fe.packed(w[0], 8, 16, sg, nm, nz),
                        fe.packed(w[0], 8, 24, sg, nm, nz)); break;
        case 7: vv = f4(fe.packed(w[0], 10, 0, sg, nm, nz), fe.packed(w[0], 10, 10, sg, nm, nz), fe.packed(w[0], 10, 20, sg, nm, nz),
                        fe.packed(w[0], 2, 30, sg, nm, nz)); break;
        case 16: vv = f4(fe.packed(w[0], 11, 0, sg, nm, nz), fe.packed(w[0], 11, 11, sg, nm, nz), fe.packed(w[0], 10, 22, sg, nm, nz), z); break;
        case 17: vv = f4(fe.packed(w[0], 10, 0, sg, nm, nz), fe.packed(w[0], 11, 10, sg, nm, nz), fe.packed(w[0], 11, 21, sg, nm, nz), z); break;
        case 25: vv = f4(fe.packed(w[0], 16, 0, sg, nm, nz), fe.packed(w[0], 16, 16, sg, nm, nz), z, z); break;
        case 26: vv = f4(fe.packed(w[0], 16, 0, sg, nm, nz), fe.packed(w[0], 16, 16, sg, nm, nz), fe.packed(w[1], 16, 0, sg, nm, nz),
                         fe.packed(w[1], 16, 16, sg, nm, nz)); break;
        case 31: vv = f4(fe.half_ext(lo16(w[0])), fe.half_ext(fe.shr(w[0], 16)), z, z); break;
        case 32: vv = f4(fe.half_ext(lo16(w[0])), fe.half_ext(fe.shr(w[0], 16)), fe.half_ext(lo16(w[1])), fe.half_ext(fe.shr(w[1], 16))); break;
        case 33: vv = f4(fe.unpack32(w[0], sg, nm, nz), z, z, z); break;
        case 34: vv = f4(fe.unpack32(w[0], sg, nm, nz), fe.unpack32(w[1], sg, nm, nz), z, z); break;
        case 35: vv = f4(fe.unpack32(w[0], sg, nm, nz), fe.unpack32(w[1], sg, nm, nz), fe.unpack32(w[2], sg, nm, nz),
                         fe.unpack32(w[3], sg, nm, nz)); break;
        case 36: vv = f4(bitcast(t_float, w[0]), z, z, z); break;
        case 37: vv = f4(bitcast(t_float, w[0]), bitcast(t_float, w[1]), z, z); break;
        case 38: vv = f4(bitcast(t_float, w[0]), bitcast(t_float, w[1]), bitcast(t_float, w[2]), bitcast(t_float, w[3])); break;
        case 57: vv = f4(bitcast(t_float, w[0]), bitcast(t_float, w[1]), bitcast(t_float, w[2]), z); break;
        default: break;  // unknown formats read as 0 (as the other paths)
      }
      if (f.exp_adjust) vv = b.op(spv::OpVectorTimesScalar, t_float4, {vv, cf(float(std::ldexp(1.0, f.exp_adjust)))});
    }
    store_fetch_result(f.result, vv);
  };
  if (f.predicated) {
    Id c = load(t_bool, v_p0);
    if (!f.predicate_condition) c = b.op(spv::OpLogicalNot, t_bool, {c});
    if_(c, body);
  } else {
    body();
  }
}

namespace {

// The texture of slot k as one of the three kinds, declared on first use; and its sampler.
Id TextureVar(Translator& t, uint32_t k, char kind) {
  Id* slot = kind == 'c' ? &t.tex_cube[k] : kind == '3' ? &t.tex_3d[k] : &t.tex_2d[k];
  if (*slot) return *slot;
  const spv::Dim dim = kind == 'c' ? spv::DimCube : kind == '3' ? spv::Dim3D : spv::Dim2D;
  const Id img = t.b.type_image(dim, false);
  *slot = t.b.global_variable(t.b.type_pointer(spv::StorageClassUniformConstant, img), spv::StorageClassUniformConstant);
  t.b.decorate(*slot, spv::DecorationDescriptorSet, {1});
  t.b.decorate(*slot, spv::DecorationBinding, {(kind == 'c' ? 32u : kind == '3' ? 64u : 0u) + k});
  (kind == 'c' ? t.slots_cube : kind == '3' ? t.slots_3d : t.slots_2d) |= 1u << k;
  if (!t.samplers[k]) {
    t.samplers[k] = t.b.global_variable(t.b.type_pointer(spv::StorageClassUniformConstant, t.b.type_sampler()),
                                        spv::StorageClassUniformConstant);
    t.b.decorate(t.samplers[k], spv::DecorationDescriptorSet, {2});
    t.b.decorate(t.samplers[k], spv::DecorationBinding, {k});
  }
  return *slot;
}

struct Tex {
  Translator& t;
  ModuleBuilder& b;
  Id f(float v) { return t.cf(v); }
  Id vec(Id type, std::initializer_list<Id> parts) { return b.op(spv::OpCompositeConstruct, type, std::vector<uint32_t>(parts)); }

  // Texture size at mip 0 as floats (2 or 3 components).
  Id size(Id image, char kind) {
    const uint32_t n = kind == '3' ? 3 : 2;
    const Id ti = n == 3 ? b.type_vector(t.t_int, 3) : b.type_vector(t.t_int, 2);
    const Id tf = n == 3 ? t.t_float3 : t.t_float2;
    const Id s = b.op(spv::OpImageQuerySizeLod, ti, {image, t.ci(0)});
    return b.op(spv::OpConvertSToF, tf, {s});
  }
  // xe_cube_dir(c): S/TC in 1..2 plus the face back to a direction.
  Id cube_dir(Id c) {
    const Id sc = t.fop(spv::OpFSub, t.t_float, t.fop(spv::OpFMul, t.t_float, t.fx(c, 0), f(2.0f)), f(3.0f));
    const Id tc = t.fop(spv::OpFSub, t.t_float, t.fop(spv::OpFMul, t.t_float, t.fx(c, 1), f(2.0f)), f(3.0f));
    const Id face_f = b.glsl(GLSLstd450FMax, t.t_float, {t.fx(c, 2), f(0.0f)});
    const Id face = b.glsl(GLSLstd450UMin, t.t_uint, {b.op(spv::OpConvertFToU, t.t_uint, {face_f}), t.cu(5)});
    const Id n = b.op(spv::OpINotEqual, t.t_bool, {b.op(spv::OpBitwiseAnd, t.t_uint, {face, t.cu(1)}), t.cu(0)});
    const Id axis = b.op(spv::OpShiftRightLogical, t.t_uint, {face, t.cu(1)});
    auto neg = [&](Id v) { return b.op(spv::OpFNegate, t.t_float, {v}); };
    auto sel = [&](Id c2, Id x, Id y) { return t.select(t.t_float, c2, x, y); };
    const Id one = f(1.0f), mone = f(-1.0f);
    const Id d0 = vec(t.t_float3, {sel(n, mone, one), neg(tc), sel(n, sc, neg(sc))});
    const Id d1 = vec(t.t_float3, {sc, sel(n, mone, one), sel(n, neg(tc), tc)});
    const Id d2 = vec(t.t_float3, {sel(n, neg(sc), sc), neg(tc), sel(n, mone, one)});
    auto is = [&](uint32_t v) {
      const Id c2 = b.op(spv::OpIEqual, t.t_bool, {axis, t.cu(v)});
      return vec(b.type_vector(t.t_bool, 3), {c2, c2, c2});
    };
    return t.select(t.t_float3, is(0), d0, t.select(t.t_float3, is(1), d1, d2));
  }
  Id fetch_dw(uint32_t k, uint32_t j) { return t.fetch_dword(t.cu(6 * k + j)); }

  // xe_degamma1(g): piecewise-linear 360 gamma (255 units) to linear (1023 units).
  Id degamma(Id g) {
    const Id x = t.fop(spv::OpFMul, t.t_float, t.sat1(g), f(255.0f));
    auto lt = [&](float v) { return b.op(spv::OpFOrdLessThan, t.t_bool, {x, f(v)}); };
    auto seg = [&](float base, float start, float scale) {
      return t.fop(spv::OpFAdd, t.t_float, f(base), t.fop(spv::OpFMul, t.t_float, t.fop(spv::OpFSub, t.t_float, x, f(start)), f(scale)));
    };
    const Id l = t.select(t.t_float, lt(64.0f), x,
                          t.select(t.t_float, lt(96.0f), seg(64.0f, 64.0f, 2.0f),
                                   t.select(t.t_float, lt(192.0f), seg(128.0f, 96.0f, 4.0f), seg(512.0f, 192.0f, 8.0f))));
    return t.fop(spv::OpFDiv, t.t_float, l, f(1023.0f));
  }

  // xe_fixed_bits(fmt) component c as a uint, by a chain of selects over the format number.
  Id fixed_bits(Id fmt, uint32_t c) {
    struct Row { std::initializer_list<uint32_t> fmts; uint32_t bits[4]; };
    static const Row rows[] = {
        {{2, 8, 9, 58, 59}, {8, 0, 0, 0}}, {{3}, {5, 5, 5, 1}}, {{4}, {5, 6, 5, 0}}, {{5}, {5, 5, 6, 0}},
        {{6, 14, 50, 62}, {8, 8, 8, 8}}, {{7, 54}, {10, 10, 10, 2}}, {{10, 49, 60}, {8, 8, 0, 0}},
        {{13, 25}, {16, 16, 0, 0}}, {{15}, {4, 4, 4, 4}}, {{16, 55}, {11, 11, 10, 0}}, {{17, 56}, {10, 11, 11, 0}},
        {{21, 26}, {16, 16, 16, 16}}, {{24}, {16, 0, 0, 0}}};
    Id r = t.cu(0);
    for (const Row& row : rows) {
      if (!row.bits[c]) continue;
      Id hit = b.const_bool(false);
      for (uint32_t v : row.fmts) hit = b.op(spv::OpLogicalOr, t.t_bool, {hit, b.op(spv::OpIEqual, t.t_bool, {fmt, t.cu(v)})});
      r = t.select(t.t_uint, hit, t.cu(row.bits[c]), r);
    }
    return r;
  }

  // xe_tex_post(v, slot): sign mode per component, optional num_format rules, exponent adjust.
  Id post(Id v, uint32_t k) {
    const Id dw0 = fetch_dw(k, 0), dw3 = fetch_dw(k, 3);
    auto u = [&](uint32_t x) { return t.cu(x); };
    auto band = [&](Id a, Id c) { return b.op(spv::OpBitwiseAnd, t.t_uint, {a, c}); };
    auto shr = [&](Id a, Id n) { return b.op(spv::OpShiftRightLogical, t.t_uint, {a, n}); };
    auto ieq = [&](Id a, Id c) { return b.op(spv::OpIEqual, t.t_bool, {a, c}); };
    auto ine = [&](Id a, Id c) { return b.op(spv::OpINotEqual, t.t_bool, {a, c}); };
    auto land = [&](Id a, Id c) { return b.op(spv::OpLogicalAnd, t.t_bool, {a, c}); };
    auto lor = [&](Id a, Id c) { return b.op(spv::OpLogicalOr, t.t_bool, {a, c}); };
    auto lnot = [&](Id a) { return b.op(spv::OpLogicalNot, t.t_bool, {a}); };
    auto fsel = [&](Id c, Id x, Id y) { return t.select(t.t_float, c, x, y); };
    auto usel = [&](Id c, Id x, Id y) { return t.select(t.t_uint, c, x, y); };
    auto mul = [&](Id a, Id c) { return t.fop(spv::OpFMul, t.t_float, a, c); };
    auto add = [&](Id a, Id c) { return t.fop(spv::OpFAdd, t.t_float, a, c); };
    auto sub = [&](Id a, Id c) { return t.fop(spv::OpFSub, t.t_float, a, c); };
    const bool nf = t.opt.tex_num_format;
    Id fb[4] = {}, fixed = 0, integer = 0, pt = 0, last = 0;
    if (nf) {
      const Id fmt = band(fetch_dw(k, 1), u(63));
      for (uint32_t c = 0; c < 4; ++c) fb[c] = fixed_bits(fmt, c);
      fixed = lor(lor(ine(fb[0], u(0)), ine(fb[1], u(0))), lor(ine(fb[2], u(0)), ine(fb[3], u(0))));
      integer = ine(band(dw3, u(1)), u(0));
      const Id mipf = band(shr(dw3, u(23)), u(3));
      pt = land(land(ieq(band(shr(dw3, u(19)), u(15)), u(0)), lor(ieq(mipf, u(0)), ieq(mipf, u(2)))),
                ieq(band(shr(dw3, u(25)), u(7)), u(0)));
      last = usel(ine(fb[3], u(0)), u(3), usel(ine(fb[2], u(0)), u(2), usel(ine(fb[1], u(0)), u(1), u(0))));
    }
    Id comp[4], sg[4] = {}, wd[4] = {};
    for (uint32_t i = 0; i < 4; ++i) {
      Id x = t.fx(v, i);
      Id sw, s;
      if (t.opt.tex_sign_by_swizzle) {
        sw = band(shr(dw3, u(1 + 3 * i)), u(7));
        const Id lt4 = b.op(spv::OpULessThan, t.t_bool, {sw, u(4)});
        const Id shift = b.op(spv::OpIAdd, t.t_uint, {u(2), b.op(spv::OpIMul, t.t_uint, {u(2), b.glsl(GLSLstd450UMin, t.t_uint, {sw, u(3)})})});
        s = usel(lt4, band(shr(dw0, shift), u(3)), u(0));
      } else {
        sw = u(i);
        s = band(shr(dw0, u(2 + 2 * i)), u(3));
      }
      if (nf) {
        const Id lt4 = b.op(spv::OpULessThan, t.t_bool, {sw, u(4)});
        // fb[min(sw, last)]
        const Id idx = b.glsl(GLSLstd450UMin, t.t_uint, {sw, last});
        const Id w_any = usel(ieq(idx, u(0)), fb[0], usel(ieq(idx, u(1)), fb[1], usel(ieq(idx, u(2)), fb[2], fb[3])));
        const Id w = usel(land(lt4, fixed), w_any, u(0));
        const Id w_ok = land(ine(w, u(0)), b.op(spv::OpULessThanEqual, t.t_bool, {w, u(16)}));
        // carries: w in 1..16; s == 3 -> false; !integer && s == 0 -> carries && pt && 4 <= w <= 6
        const Id small = land(b.op(spv::OpUGreaterThanEqual, t.t_bool, {w, u(4)}), b.op(spv::OpULessThanEqual, t.t_bool, {w, u(6)}));
        const Id c_s3 = b.const_bool(false);
        const Id c_s0 = land(land(w_ok, pt), small);
        const Id is_s3 = ieq(s, u(3));
        const Id is_s0_float = land(lnot(integer), ieq(s, u(0)));
        const Id carr = t.select(t.t_bool, is_s3, c_s3, t.select(t.t_bool, is_s0_float, c_s0, w_ok));
        sg[i] = usel(land(land(land(lt4, fixed), w_ok), lnot(land(is_s3, integer))), s, u(0));
        wd[i] = usel(carr, w, u(0));
        // s == 2: offset binary when width >= 2, else 2x - 1.
        const Id h = b.op(spv::OpConvertUToF, t.t_float, {b.op(spv::OpShiftLeftLogical, t.t_uint, {u(1), b.op(spv::OpISub, t.t_uint, {b.glsl(GLSLstd450UMax, t.t_uint, {wd[i], u(1)}), u(1)})})});
        const Id ob = t.fop(spv::OpFDiv, t.t_float, sub(mul(x, sub(mul(f(2.0f), h), f(1.0f))), h), sub(h, f(1.0f)));
        const Id simple = sub(mul(x, f(2.0f)), f(1.0f));
        const Id biased = fsel(b.op(spv::OpUGreaterThanEqual, t.t_bool, {wd[i], u(2)}), ob, simple);
        x = fsel(ieq(s, u(2)), biased, fsel(is_s3, degamma(x), x));
      } else {
        const Id simple = sub(mul(x, f(2.0f)), f(1.0f));
        x = fsel(ieq(s, u(2)), simple, fsel(ieq(s, u(3)), degamma(x), x));
      }
      comp[i] = x;
    }
    if (nf) {
      for (uint32_t i = 0; i < 4; ++i) {
        Id x = comp[i];
        // Not integer: biased clamp to -1; else 4-6 bit point-sampled rescale, then Q16.
        const Id has_sign = ine(sg[i], u(0));
        const Id clamped = fsel(ieq(sg[i], u(2)), b.glsl(GLSLstd450FMax, t.t_float, {x, f(-1.0f)}), x);
        const Id e = b.op(spv::OpConvertUToF, t.t_float, {b.op(spv::OpShiftLeftLogical, t.t_uint, {u(1), wd[i]})});
        const Id n = b.glsl(GLSLstd450RoundEven, t.t_float, {mul(x, sub(e, f(1.0f)))});
        const Id rescaled = t.fop(spv::OpFDiv, t.t_float, mul(n, add(e, f(1.0f))), mul(e, e));
        const Id x2 = fsel(ine(wd[i], u(0)), rescaled, x);
        const Id q16 = t.fop(spv::OpFDiv, t.t_float, b.glsl(GLSLstd450RoundEven, t.t_float, {mul(x2, f(65536.0f))}), f(65536.0f));
        const Id not_int = fsel(has_sign, clamped, q16);
        // Integer: scale by 2^shift - 1 (signed / biased: shift w - 1), offset for a 1-bit biased component.
        const Id wf = usel(ine(wd[i], u(0)), wd[i], u(1));
        const Id signedish = lor(ieq(sg[i], u(1)), ieq(sg[i], u(2)));
        const Id shift = usel(signedish, b.op(spv::OpISub, t.t_uint, {wf, u(1)}), wf);
        const Id sc = b.op(spv::OpConvertUToF, t.t_float, {b.op(spv::OpISub, t.t_uint, {b.op(spv::OpShiftLeftLogical, t.t_uint, {u(1), shift}), u(1)})});
        Id iv = add(mul(x, b.glsl(GLSLstd450FMax, t.t_float, {sc, f(0.5f)})), sub(b.glsl(GLSLstd450FMin, t.t_float, {sc, f(0.5f)}), f(0.5f)));
        iv = fsel(pt, b.glsl(GLSLstd450RoundEven, t.t_float, {iv}), iv);
        comp[i] = fsel(fixed, fsel(integer, iv, not_int), x);
      }
    }
    // exp adjust: signed 6 bits at dword 3 bits 13-18.
    const Id ea = b.op(spv::OpShiftRightArithmetic, t.t_int, {t.bitcast(t.t_int, b.op(spv::OpShiftLeftLogical, t.t_uint, {dw3, u(13)})), t.ci(26)});
    const Id scale = b.glsl(GLSLstd450Exp2, t.t_float, {b.op(spv::OpConvertSToF, t.t_float, {ea})});
    return b.op(spv::OpVectorTimesScalar, t.t_float4, {t.f4(comp[0], comp[1], comp[2], comp[3]), scale});
  }
};

}  // namespace

void Translator::emit_texture_fetch(const TextureFetch& f) {
  auto body = [&] {
    Tex tx{*this, b};
    const uint32_t k = f.fetch_constant & 31;
    auto coord = [&](uint32_t j) { return operand1(f.coordinates, j); };
    switch (f.opcode) {
      case FetchOpcode::kSetTextureLod: store(v_lod, coord(0)); return;
      case FetchOpcode::kSetTextureGradientsHorz:
        store(v_grad_h, b.op(spv::OpCompositeConstruct, t_float3, {coord(0), coord(1), coord(2)}));
        return;
      case FetchOpcode::kSetTextureGradientsVert:
        store(v_grad_v, b.op(spv::OpCompositeConstruct, t_float3, {coord(0), coord(1), coord(2)}));
        return;
      case FetchOpcode::kTextureFetch: case FetchOpcode::kGetTextureComputedLod: case FetchOpcode::kGetTextureWeights: {
        const bool cube = f.dimension == FetchDimension::kCube, is3d = f.dimension == FetchDimension::k3DOrStacked;
        const bool weights = f.opcode == FetchOpcode::kGetTextureWeights;
        if (weights && cube) {
          if (f.has_result) store_fetch_result(f.result, b.const_null(t_float4));
          return;
        }
        const char kind = cube ? 'c' : is3d ? '3' : '2';
        const Id var = TextureVar(*this, k, kind);
        const spv::Dim dim = cube ? spv::DimCube : is3d ? spv::Dim3D : spv::Dim2D;
        const Id img_t = b.type_image(dim, false);
        const Id image = load(img_t, var);
        const uint32_t n = cube || is3d ? 3 : 2;
        const Id tvec = n == 3 ? t_float3 : t_float2;
        Id tc = f.dimension == FetchDimension::k1D
                    ? b.op(spv::OpCompositeConstruct, t_float2, {coord(0), cf(0.0f)})
                    : n == 2 ? b.op(spv::OpCompositeConstruct, t_float2, {coord(0), coord(1)})
                             : b.op(spv::OpCompositeConstruct, t_float3, {coord(0), coord(1), coord(2)});
        Id tsz = tx.size(image, kind);
        Id sample_coord = tc;
        auto offs = [&](uint32_t comps) {
          std::vector<uint32_t> parts;
          parts.push_back(cf(f.offset_x + 1.5f / 1024.0f));
          parts.push_back(cf(f.offset_y + 1.5f / 1024.0f));
          if (comps == 3) parts.push_back(cf(f.offset_z + 1.5f / 1024.0f));
          return b.op(spv::OpCompositeConstruct, comps == 3 ? t_float3 : t_float2, parts);
        };
        if (cube) {
          const Id xy = b.op(spv::OpVectorShuffle, t_float2, {tc, tc, 0, 1});
          const Id moved = fop(spv::OpFAdd, t_float2, xy, fop(spv::OpFDiv, t_float2, offs(2), tsz));
          tc = b.op(spv::OpCompositeConstruct, t_float3, {fx(moved, 0), fx(moved, 1), fx(tc, 2)});
          sample_coord = tx.cube_dir(tc);
        } else {
          if (!is3d) {
            // A texture held at the resolution scale (bit k of ndc_offset.w): texel maths in guest texels.
            const Id held = b.op(spv::OpINotEqual, t_bool, {b.op(spv::OpBitwiseAnd, t_uint, {b.op(spv::OpShiftRightLogical, t_uint, {sys_u(2, 3), cu(k)}), cu(1)}), cu(0)});
            const Id rs = sys_f(1, 3);
            const Id scaled = fop(spv::OpFDiv, t_float2, tsz, b.op(spv::OpCompositeConstruct, t_float2, {rs, rs}));
            tsz = select(t_float2, b.op(spv::OpCompositeConstruct, b.type_vector(t_bool, 2), {held, held}), scaled, tsz);
            if (f.unnormalized_coordinates && f.opcode == FetchOpcode::kTextureFetch) {
              // One locked mip (dword 4 MipMinLevel == MipMaxLevel): its grid, max(floor(size / 2^mip), 1).
              const Id w4 = tx.fetch_dw(k, 4);
              const Id mn = b.op(spv::OpBitwiseAnd, t_uint, {b.op(spv::OpShiftRightLogical, t_uint, {w4, cu(2)}), cu(15)});
              const Id mx = b.op(spv::OpBitwiseAnd, t_uint, {b.op(spv::OpShiftRightLogical, t_uint, {w4, cu(6)}), cu(15)});
              const Id locked = b.op(spv::OpIEqual, t_bool, {mn, mx});
              const Id div = b.op(spv::OpConvertUToF, t_float, {b.op(spv::OpShiftLeftLogical, t_uint, {cu(1), mn})});
              const Id mip = b.glsl(GLSLstd450FMax, t_float2, {b.glsl(GLSLstd450Floor, t_float2, {fop(spv::OpFDiv, t_float2, tsz, b.op(spv::OpCompositeConstruct, t_float2, {div, div}))}),
                                                              b.op(spv::OpCompositeConstruct, t_float2, {cf(1.0f), cf(1.0f)})});
              tsz = select(t_float2, b.op(spv::OpCompositeConstruct, b.type_vector(t_bool, 2), {locked, locked}), mip, tsz);
            }
          }
          if (f.unnormalized_coordinates) tc = fop(spv::OpFDiv, tvec, tc, tsz);
          tc = fop(spv::OpFAdd, tvec, tc, fop(spv::OpFDiv, tvec, offs(n), tsz));
          sample_coord = tc;
        }
        Id tv = b.const_null(t_float4);
        if (weights) {
          // frac(tc * tsz - 0.5) per axis (W = 0; 1D: Y = 0).
          const Id texel = fop(spv::OpFSub, tvec, fop(spv::OpFMul, tvec, tc, tsz),
                               n == 3 ? b.op(spv::OpCompositeConstruct, t_float3, {cf(0.5f), cf(0.5f), cf(0.5f)})
                                      : b.op(spv::OpCompositeConstruct, t_float2, {cf(0.5f), cf(0.5f)}));
          const Id fr = b.glsl(GLSLstd450Fract, tvec, {texel});
          tv = n == 3 ? f4(fx(fr, 0), fx(fr, 1), fx(fr, 2), cf(0.0f))
                      : f4(fx(fr, 0), f.dimension == FetchDimension::k1D ? cf(0.0f) : fx(fr, 1), cf(0.0f), cf(0.0f));
        } else {
          const Id smp = load(b.type_sampler(), samplers[k]);
          const Id si = b.op(spv::OpSampledImage, b.type_sampled_image(img_t), {image, smp});
          if (f.opcode == FetchOpcode::kGetTextureComputedLod) {
            if (!vertex) tv = f4(fx(b.op(spv::OpImageQueryLod, t_float2, {si, sample_coord}), 0), cf(0.0f), cf(0.0f), cf(0.0f));
          } else {
            const Id bias = cf(f.lod_bias);
            Id lod_val = f.use_register_lod ? fop(spv::OpFAdd, t_float, bias, load(t_float, v_lod)) : bias;
            Id sampled;
            if (f.use_register_gradients) {
              Id gh = load(t_float3, v_grad_h), gv = load(t_float3, v_grad_v);
              if (n == 2) {
                gh = b.op(spv::OpVectorShuffle, t_float2, {gh, gh, 0, 1});
                gv = b.op(spv::OpVectorShuffle, t_float2, {gv, gv, 0, 1});
              }
              sampled = b.op(spv::OpImageSampleExplicitLod, t_float4, {si, sample_coord, uint32_t(spv::ImageOperandsGradMask), gh, gv});
            } else if (!f.use_computed_lod || vertex) {
              sampled = b.op(spv::OpImageSampleExplicitLod, t_float4, {si, sample_coord, uint32_t(spv::ImageOperandsLodMask), lod_val});
            } else if (f.lod_bias != 0.0f || f.use_register_lod) {
              sampled = b.op(spv::OpImageSampleImplicitLod, t_float4, {si, sample_coord, uint32_t(spv::ImageOperandsBiasMask), lod_val});
            } else {
              sampled = b.op(spv::OpImageSampleImplicitLod, t_float4, {si, sample_coord});
            }
            tv = tx.post(sampled, k);
          }
        }
        if (f.has_result) store_fetch_result(f.result, tv);
        return;
      }
      case FetchOpcode::kGetTextureGradients: case FetchOpcode::kGetTextureBorderColorFrac:
        if (f.has_result) store_fetch_result(f.result, b.const_null(t_float4));  // 0, as the other paths
        return;
      default:
        return;  // unknown fetch opcode: ignored, as the other paths
    }
  };
  if (f.predicated) {
    Id c = load(t_bool, v_p0);
    if (!f.predicate_condition) c = b.op(spv::OpLogicalNot, t_bool, {c});
    if_(c, body);
  } else {
    body();
  }
}

}  // namespace xenos::spirv_xlat
