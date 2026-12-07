// Layer 0: the SPIR-V translator's ALU (vector and scalar operations of one ALU slot). Phase A: the same maths rules
// as the renderer's other paths (hlsl.cpp's prelude, "Xenos maths rules" notes/38, and EmitAlu), so the differential
// tester can prove agreement; Xenia Edge's newer rules (exact scalar estimates, max4 order, cube, muls_prev2) come
// afterwards as separate tested changes. Our own code (MIT).
#include "spirv_xlat_internal.h"

namespace xenos::spirv_xlat {

using namespace ucode;

namespace {
constexpr uint32_t kFltMaxBits = 0x7F7FFFFFu;
}

// Legacy multiply: a +-0 factor gives +0 whatever the other side (NaN / Inf included); compared with == 0 per factor.
Id Translator::mul4(Id a, Id c) {
  const Id p = fop(spv::OpFMul, t_float4, a, c);
  const Id z = b.const_null(t_float4);
  const Id zero = b.op(spv::OpLogicalOr, t_bool4, {b.op(spv::OpFOrdEqual, t_bool4, {a, z}), b.op(spv::OpFOrdEqual, t_bool4, {c, z})});
  return select(t_float4, zero, z, p);
}
Id Translator::mul1(Id a, Id c) {
  const Id p = fop(spv::OpFMul, t_float, a, c);
  const Id zero = b.op(spv::OpLogicalOr, t_bool, {b.op(spv::OpFOrdEqual, t_bool, {a, cf(0.0f)}), b.op(spv::OpFOrdEqual, t_bool, {c, cf(0.0f)})});
  return select(t_float, zero, cf(0.0f), p);
}

namespace {
// Bit helpers on uint / uint4 (vec = 4 components or scalar).
struct Bits {
  Translator& t;
  bool vec;
  Id tu() const { return vec ? t.t_uint4 : t.t_uint; }
  Id ti() const { return vec ? t.t_int4 : t.t_int; }
  Id tb() const { return vec ? t.t_bool4 : t.t_bool; }
  Id tf() const { return vec ? t.t_float4 : t.t_float; }
  Id ku(uint32_t v) const {
    const Id s = t.cu(v);
    return vec ? t.b.const_composite(t.t_uint4, {s, s, s, s}) : s;
  }
  Id ftz(Id u) const {  // denormal -> signed zero
    const Id exp = t.b.op(spv::OpBitwiseAnd, tu(), {u, ku(0x7F800000u)});
    const Id is_norm = t.b.op(spv::OpINotEqual, tb(), {exp, ku(0)});
    return t.select(tu(), is_norm, u, t.b.op(spv::OpBitwiseAnd, tu(), {u, ku(0x80000000u)}));
  }
  Id nan(Id u) const {
    return t.b.op(spv::OpUGreaterThan, tb(), {t.b.op(spv::OpBitwiseAnd, tu(), {u, ku(0x7FFFFFFFu)}), ku(0x7F800000u)});
  }
  Id key(Id u) const {  // -0 and +0 -> 0; negatives negated magnitude
    const Id m = t.bitcast(ti(), t.b.op(spv::OpBitwiseAnd, tu(), {u, ku(0x7FFFFFFFu)}));
    const Id neg = t.b.op(spv::OpINotEqual, tb(), {t.b.op(spv::OpShiftRightLogical, tu(), {u, ku(31)}), ku(0)});
    return t.select(ti(), neg, t.b.op(spv::OpSNegate, ti(), {m}), m);
  }
  // max: a >= b ? a : b; min: a < b ? a : b - a NaN on either side gives b (flushed).
  Id minmax(Id af, Id bf, bool is_max) const {
    const Id a = ftz(t.bitcast(tu(), af)), c = ftz(t.bitcast(tu(), bf));
    const Id ordered = t.b.op(spv::OpLogicalAnd, tb(), {t.b.op(spv::OpLogicalNot, tb(), {nan(a)}), t.b.op(spv::OpLogicalNot, tb(), {nan(c)})});
    const Id cmp = t.b.op(is_max ? spv::OpSGreaterThanEqual : spv::OpSLessThan, tb(), {key(a), key(c)});
    return t.bitcast(tf(), t.select(tu(), t.b.op(spv::OpLogicalAnd, tb(), {ordered, cmp}), a, c));
  }
};
}  // namespace

Id Translator::max4(Id a, Id c) { return Bits{*this, true}.minmax(a, c, true); }
Id Translator::min4(Id a, Id c) { return Bits{*this, true}.minmax(a, c, false); }
Id Translator::max1(Id a, Id c) { return Bits{*this, false}.minmax(a, c, true); }
Id Translator::min1(Id a, Id c) { return Bits{*this, false}.minmax(a, c, false); }

// _sat: [0, 1], NaN -> +0, -0 -> +0, on integer compares.
Id Translator::sat1(Id v) {
  const Bits bs{*this, false};
  const Id u = bs.ftz(bitcast(t_uint, v));
  const Id k = bs.key(u);
  const Id low = b.op(spv::OpLogicalOr, t_bool, {bs.nan(u), b.op(spv::OpSLessThanEqual, t_bool, {k, ci(0)})});
  const Id in = b.op(spv::OpSLessThan, t_bool, {k, ci(0x3F800000)});
  return select(t_float, low, cf(0.0f), select(t_float, in, bitcast(t_float, u), cf(1.0f)));
}
Id Translator::sat4(Id v) { return f4(sat1(fx(v, 0)), sat1(fx(v, 1)), sat1(fx(v, 2)), sat1(fx(v, 3))); }

namespace {
// The renderer's other paths' helpers, one by one (hlsl.cpp prelude).
struct Maths {
  Translator& t;
  ModuleBuilder& b;
  Id dot(Id m, uint32_t n, Id add) {  // +0 then each product in order (precise)
    Id r = t.cf(0.0f);
    for (uint32_t i = 0; i < n; ++i) r = t.fop(spv::OpFAdd, t.t_float, r, t.fx(m, i));
    if (add) r = t.fop(spv::OpFAdd, t.t_float, r, add);
    return r;
  }
  Id cube(Id a) {
    // T, S, 2 x major axis, face; operand .zzxy as the assembler emits it (z = a.x, x = a.z, y = a.w).
    const Id x = t.fx(a, 2), y = t.fx(a, 3), z = t.fx(a, 0);
    const Id ax = b.glsl(GLSLstd450FAbs, t.t_float, {x}), ay = b.glsl(GLSLstd450FAbs, t.t_float, {y}),
             az = b.glsl(GLSLstd450FAbs, t.t_float, {z});
    auto ge = [&](Id p, Id q) { return b.op(spv::OpFOrdGreaterThanEqual, t.t_bool, {p, q}); };
    auto lt0 = [&](Id v) { return b.op(spv::OpFOrdLessThan, t.t_bool, {v, t.cf(0.0f)}); };
    auto neg = [&](Id v) { return b.op(spv::OpFNegate, t.t_float, {v}); };
    const Id zmajor = b.op(spv::OpLogicalAnd, t.t_bool, {ge(az, ax), ge(az, ay)});
    const Id ymajor = ge(ay, ax);
    const Id nz = lt0(z), ny = lt0(y), nx = lt0(x);
    // z major: (-y, nz ? -x : x, z, nz ? 5 : 4)
    const Id rz = t.f4(neg(y), t.select(t.t_float, nz, neg(x), x), z, t.select(t.t_float, nz, t.cf(5.0f), t.cf(4.0f)));
    // y major: (ny ? -z : z, x, y, ny ? 3 : 2)
    const Id ry = t.f4(t.select(t.t_float, ny, neg(z), z), x, y, t.select(t.t_float, ny, t.cf(3.0f), t.cf(2.0f)));
    // x major: (-y, nx ? z : -z, x, nx ? 1 : 0)
    const Id rx = t.f4(neg(y), t.select(t.t_float, nx, z, neg(z)), x, t.select(t.t_float, nx, t.cf(1.0f), t.cf(0.0f)));
    const Id zb = b.op(spv::OpCompositeConstruct, t.t_bool4, {zmajor, zmajor, zmajor, zmajor});
    const Id yb = b.op(spv::OpCompositeConstruct, t.t_bool4, {ymajor, ymajor, ymajor, ymajor});
    Id r = t.select(t.t_float4, zb, rz, t.select(t.t_float4, yb, ry, rx));
    const Id z2 = t.fop(spv::OpFMul, t.t_float, t.fx(r, 2), t.cf(2.0f));
    return b.op(spv::OpCompositeInsert, t.t_float4, {z2, r, 2});
  }
  Id max4_rexglue(Id af) {  // >= priority X, Y, Z, W, on flushed bits
    const Bits bs{t, false};
    Id u[4];
    for (uint32_t i = 0; i < 4; ++i) u[i] = bs.ftz(t.bitcast(t.t_uint, t.fx(af, i)));
    auto geb = [&](Id p, Id q) {
      const Id ord = b.op(spv::OpLogicalAnd, t.t_bool, {b.op(spv::OpLogicalNot, t.t_bool, {bs.nan(p)}), b.op(spv::OpLogicalNot, t.t_bool, {bs.nan(q)})});
      return b.op(spv::OpLogicalAnd, t.t_bool, {ord, b.op(spv::OpSGreaterThanEqual, t.t_bool, {bs.key(p), bs.key(q)})});
    };
    auto and3 = [&](Id p, Id q, Id r) { return b.op(spv::OpLogicalAnd, t.t_bool, {b.op(spv::OpLogicalAnd, t.t_bool, {p, q}), r}); };
    const Id xbest = and3(geb(u[0], u[1]), geb(u[0], u[2]), geb(u[0], u[3]));
    const Id ybest = b.op(spv::OpLogicalAnd, t.t_bool, {geb(u[1], u[2]), geb(u[1], u[3])});
    const Id zbest = geb(u[2], u[3]);
    const Id r = t.select(t.t_uint, xbest, u[0], t.select(t.t_uint, ybest, u[1], t.select(t.t_uint, zbest, u[2], u[3])));
    return t.bitcast(t.t_float, r);
  }
  // xe_r21: round to 21 mantissa bits (nearest at bit 2, ties up), Inf / NaN kept, never rounding into Inf.
  Id r21(Id v) {
    const Id u = t.bitcast(t.t_uint, v);
    const Id special = b.op(spv::OpIEqual, t.t_bool, {b.op(spv::OpBitwiseAnd, t.t_uint, {u, t.cu(0x7F800000u)}), t.cu(0x7F800000u)});
    const Id tr = b.op(spv::OpBitwiseAnd, t.t_uint, {u, t.cu(~3u)});
    Id up = b.op(spv::OpIAdd, t.t_uint, {tr, t.cu(4)});
    const Id up_inf = b.op(spv::OpIEqual, t.t_bool, {b.op(spv::OpBitwiseAnd, t.t_uint, {up, t.cu(0x7F800000u)}), t.cu(0x7F800000u)});
    up = t.select(t.t_uint, up_inf, tr, up);
    const Id round_up = b.op(spv::OpUGreaterThanEqual, t.t_bool, {b.op(spv::OpBitwiseAnd, t.t_uint, {u, t.cu(3)}), t.cu(2)});
    return t.select(t.t_float, special, v, t.bitcast(t.t_float, t.select(t.t_uint, round_up, up, tr)));
  }
  Id isinf(Id v) { return b.op(spv::OpIsInf, t.t_bool, {v}); }
  Id isnan(Id v) { return b.op(spv::OpIsNan, t.t_bool, {v}); }
  Id clamp_inf(Id v) {  // Inf -> +-FLT_MAX, keeping the sign bit
    const Id s = b.op(spv::OpBitwiseAnd, t.t_uint, {t.bitcast(t.t_uint, v), t.cu(0x80000000u)});
    return t.select(t.t_float, isinf(v), t.bitcast(t.t_float, b.op(spv::OpBitwiseOr, t.t_uint, {s, t.cu(kFltMaxBits)})), v);
  }
  Id zero_inf(Id v) {  // Inf -> +-0
    const Id s = b.op(spv::OpBitwiseAnd, t.t_uint, {t.bitcast(t.t_uint, v), t.cu(0x80000000u)});
    return t.select(t.t_float, isinf(v), t.bitcast(t.t_float, s), v);
  }
  Id a0_clamp(Id v) {  // v > -256 ? (v < 255 ? v : 255) : -256 (NaN -> -256)
    const Id hi = t.select(t.t_float, b.op(spv::OpFOrdLessThan, t.t_bool, {v, t.cf(255.0f)}), v, t.cf(255.0f));
    return t.select(t.t_float, b.op(spv::OpFOrdGreaterThan, t.t_bool, {v, t.cf(-256.0f)}), hi, t.cf(-256.0f));
  }
  Id a0_round(Id v) {
    return b.op(spv::OpConvertFToS, t.t_int, {b.glsl(GLSLstd450Floor, t.t_float, {t.fop(spv::OpFAdd, t.t_float, a0_clamp(v), t.cf(0.5f))})});
  }
  Id a0_floor(Id v) { return b.op(spv::OpConvertFToS, t.t_int, {b.glsl(GLSLstd450Floor, t.t_float, {a0_clamp(v)})}); }
  Id b2f(Id cond, Id type) {  // bool / bool4 -> 1.0 / 0.0
    if (type == t.t_float4) return t.select(t.t_float4, cond, t.splat4(t.cf(1.0f)), t.b.const_null(t.t_float4));
    return t.select(t.t_float, cond, t.cf(1.0f), t.cf(0.0f));
  }

  // ---- Rounding toward zero (0.7.0, software form; hlsl.cpp kPreludeRtz, the same operations in the same order) --
  Id rtz_step(Id s, Id e) {  // vec4
    const Id su = t.bitcast(t.t_uint4, s), eu = t.bitcast(t.t_uint4, e);
    const Id z = b.const_null(t.t_float4);
    const Id opp = b.op(spv::OpSLessThan, t.t_bool4, {t.bitcast(t.t_int4, b.op(spv::OpBitwiseXor, t.t_uint4, {eu, su})), b.const_null(t.t_int4)});
    const Id nonzero_e = b.op(spv::OpLogicalOr, t.t_bool4, {b.op(spv::OpFOrdLessThan, t.t_bool4, {e, z}), b.op(spv::OpFOrdLessThan, t.t_bool4, {z, e})});
    const Id s_nonzero = b.op(spv::OpLogicalNot, t.t_bool4, {b.op(spv::OpFOrdEqual, t.t_bool4, {s, z})});
    const Id away = b.op(spv::OpLogicalAnd, t.t_bool4, {b.op(spv::OpLogicalAnd, t.t_bool4, {opp, nonzero_e}), s_nonzero});
    const Id one = Bits{t, true}.ku(1);
    return t.bitcast(t.t_float4, t.select(t.t_uint4, away, b.op(spv::OpISub, t.t_uint4, {su, one}), su));
  }
  Id add_rtz(Id x, Id y) {
    auto f = [&](spv::Op op, Id p, Id q) { return b.no_contraction(b.op(op, t.t_float4, {p, q})); };
    const Id s = f(spv::OpFAdd, x, y);
    const Id bb = f(spv::OpFSub, s, x);
    const Id e0 = f(spv::OpFSub, s, bb);
    const Id e1 = f(spv::OpFSub, x, e0);
    const Id b1 = f(spv::OpFSub, y, bb);
    const Id e = f(spv::OpFAdd, e1, b1);
    return rtz_step(s, e);
  }
  Id add_rtz1(Id x, Id y) { return t.fx(add_rtz(t.splat4(x), t.splat4(y)), 0); }
  Id mul_err(Id x, Id y, Id p) {
    auto f = [&](spv::Op op, Id a, Id c) { return b.no_contraction(b.op(op, t.t_float4, {a, c})); };
    const Id k = t.splat4(t.cf(4097.0f));
    const Id xs = f(spv::OpFMul, x, k), xd = f(spv::OpFSub, xs, x), xh = f(spv::OpFSub, xs, xd), xl = f(spv::OpFSub, x, xh);
    const Id ys = f(spv::OpFMul, y, k), yd = f(spv::OpFSub, ys, y), yh = f(spv::OpFSub, ys, yd), yl = f(spv::OpFSub, y, yh);
    const Id r0 = f(spv::OpFMul, xh, yh), r1 = f(spv::OpFSub, r0, p);
    const Id q0 = f(spv::OpFMul, xh, yl), r2 = f(spv::OpFAdd, r1, q0);
    const Id q1 = f(spv::OpFMul, xl, yh), r3 = f(spv::OpFAdd, r2, q1);
    const Id q2 = f(spv::OpFMul, xl, yl);
    return f(spv::OpFAdd, r3, q2);
  }
  Id mul_rtz(Id x, Id y) {
    const Id p = t.mul4(x, y);
    return rtz_step(p, mul_err(x, y, p));
  }
  Id mul_rtz1(Id x, Id y) {
    const Id p = t.mul1(x, y);
    const Id r = t.fx(mul_err(t.splat4(x), t.splat4(y), t.splat4(p)), 0);
    const Id c = b.no_contraction(b.op(spv::OpFMul, t.t_float, {r, p}));
    const Id back = t.bitcast(t.t_float, b.op(spv::OpISub, t.t_uint, {t.bitcast(t.t_uint, p), t.cu(1)}));
    return t.select(t.t_float, b.op(spv::OpFOrdLessThan, t.t_bool, {c, t.cf(0.0f)}), back, p);
  }
  Id dot_rtz(Id a, Id c, uint32_t n, Id add) {
    const Id m = mul_rtz(a, c);
    Id r = add_rtz1(t.fx(m, 0), t.fx(m, 1));
    if (n >= 3) r = add_rtz1(r, t.fx(m, 2));
    if (n >= 4) r = add_rtz1(r, t.fx(m, 3));
    if (add) r = add_rtz1(r, add);
    return r;
  }
};

bool VectorChangesState(AluVectorOpcode op) {
  return (op >= AluVectorOpcode::kSetpEqPush && op <= AluVectorOpcode::kKillNe) || op == AluVectorOpcode::kMaxA;
}
}  // namespace

// hlsl.cpp EmitAlu, operation for operation.
void Translator::emit_alu(const Alu& a, uint8_t rtz) {
  const bool vec_writes = a.vector_result.write_mask != 0;
  const bool do_vector = !a.IsVectorOpDefaultNop() && (vec_writes || VectorChangesState(a.vector_opcode));
  const bool do_scalar = a.scalar_opcode != AluScalarOpcode::kRetainPrev || a.scalar_result.write_mask;
  if (!do_vector && !do_scalar && !vec_writes) return;
  // Hardware rounding mode replaces the software form (as the DXBC path with vs_round_toward_zero_hw).
  if (opt.rounding_mode_rtz) rtz = 0;
  Maths m{*this, b};

  auto body = [&] {
    // Read every source first: both operations see the registers as they were before this slot.
    Id s[3] = {};
    if (do_vector)
      for (uint32_t i = 0; i < a.vector_operand_count && i < 3; ++i) s[i] = operand4(a.vector_operands[i]);
    Id sa = 0, sb = 0;
    if (do_scalar && a.scalar_operand_count == 1) {
      sa = operand1(a.scalar_operands[0], 0);
      if (a.scalar_operands[0].component_count == 2) sb = operand1(a.scalar_operands[0], 1);
    } else if (do_scalar && a.scalar_operand_count == 2) {
      sa = operand1(a.scalar_operands[0], 0);
      sb = operand1(a.scalar_operands[1], 0);
    }
    auto need = [&](Id v, const char* what) {
      if (!v) throw Refuse{std::string("ALU operand missing: ") + what};
      return v;
    };

    Id vr = b.const_null(t_float4);
    if (do_vector) {
      const Id s0 = s[0], s1 = s[1], s2 = s[2];
      const Id z4 = b.const_null(t_float4);
      Id e = 0;
      auto cmp4 = [&](spv::Op op, Id x, Id y) { return b.op(op, t_bool4, {x, y}); };
      auto setp_push = [&](spv::Op op, bool negate_cmp) {
        // p0 = s0.w == 0 && cmp(s1.w, 0); result x = (s0.x == 0 && cmp(s1.x, 0)) ? 0 : s0.x + 1, replicated.
        auto test = [&](uint32_t c) {
          Id cmp = b.op(op, t_bool, {fx(s1, c), cf(0.0f)});
          if (negate_cmp) cmp = b.op(spv::OpLogicalNot, t_bool, {cmp});
          return b.op(spv::OpLogicalAnd, t_bool, {b.op(spv::OpFOrdEqual, t_bool, {fx(s0, c), cf(0.0f)}), cmp});
        };
        store(v_p0, test(3));
        const Id x = select(t_float, test(0), cf(0.0f), fop(spv::OpFAdd, t_float, fx(s0, 0), cf(1.0f)));
        return splat4(x);
      };
      auto any4 = [&](Id bv) { return b.op(spv::OpAny, t_bool, {bv}); };
      switch (a.vector_opcode) {
        case AluVectorOpcode::kAdd: e = fop(spv::OpFAdd, t_float4, need(s0, "add"), need(s1, "add")); break;
        case AluVectorOpcode::kMul: e = mul4(need(s0, "mul"), need(s1, "mul")); break;
        case AluVectorOpcode::kMax: e = max4(need(s0, "max"), need(s1, "max")); break;
        case AluVectorOpcode::kMin: e = min4(need(s0, "min"), need(s1, "min")); break;
        case AluVectorOpcode::kSeq: e = m.b2f(cmp4(spv::OpFOrdEqual, s0, s1), t_float4); break;
        case AluVectorOpcode::kSgt: e = m.b2f(cmp4(spv::OpFOrdGreaterThan, s0, s1), t_float4); break;
        case AluVectorOpcode::kSge: e = m.b2f(cmp4(spv::OpFOrdGreaterThanEqual, s0, s1), t_float4); break;
        case AluVectorOpcode::kSne:
          e = m.b2f(b.op(spv::OpLogicalNot, t_bool4, {cmp4(spv::OpFOrdEqual, s0, s1)}), t_float4);
          break;
        case AluVectorOpcode::kFrc: e = fop(spv::OpFSub, t_float4, s0, b.glsl(GLSLstd450Floor, t_float4, {s0})); break;
        case AluVectorOpcode::kTrunc: e = b.glsl(GLSLstd450Trunc, t_float4, {s0}); break;
        case AluVectorOpcode::kFloor: e = b.glsl(GLSLstd450Floor, t_float4, {s0}); break;
        case AluVectorOpcode::kMad: e = fop(spv::OpFAdd, t_float4, mul4(s0, s1), need(s2, "mad")); break;
        case AluVectorOpcode::kCndEq: e = select(t_float4, cmp4(spv::OpFOrdEqual, s0, z4), s1, s2); break;
        case AluVectorOpcode::kCndGe: e = select(t_float4, cmp4(spv::OpFOrdGreaterThanEqual, s0, z4), s1, s2); break;
        case AluVectorOpcode::kCndGt: e = select(t_float4, cmp4(spv::OpFOrdGreaterThan, s0, z4), s1, s2); break;
        case AluVectorOpcode::kDp4: e = splat4(m.dot(mul4(s0, s1), 4, 0)); break;
        case AluVectorOpcode::kDp3: e = splat4(m.dot(mul4(s0, s1), 3, 0)); break;
        case AluVectorOpcode::kDp2Add: e = splat4(m.dot(mul4(s0, s1), 2, fx(need(s2, "dp2add"), 0))); break;
        case AluVectorOpcode::kCube: e = m.cube(s0); break;
        case AluVectorOpcode::kMax4: e = splat4(m.max4_rexglue(s0)); break;
        case AluVectorOpcode::kSetpEqPush: e = setp_push(spv::OpFOrdEqual, false); break;
        case AluVectorOpcode::kSetpNePush: e = setp_push(spv::OpFOrdEqual, true); break;
        case AluVectorOpcode::kSetpGtPush: e = setp_push(spv::OpFOrdGreaterThan, false); break;
        case AluVectorOpcode::kSetpGePush: e = setp_push(spv::OpFOrdGreaterThanEqual, false); break;
        case AluVectorOpcode::kKillEq: e = splat4(m.b2f(any4(cmp4(spv::OpFOrdEqual, s0, s1)), t_float)); break;
        case AluVectorOpcode::kKillGt: e = splat4(m.b2f(any4(cmp4(spv::OpFOrdGreaterThan, s0, s1)), t_float)); break;
        case AluVectorOpcode::kKillGe: e = splat4(m.b2f(any4(cmp4(spv::OpFOrdGreaterThanEqual, s0, s1)), t_float)); break;
        case AluVectorOpcode::kKillNe:
          e = splat4(m.b2f(any4(b.op(spv::OpLogicalNot, t_bool4, {cmp4(spv::OpFOrdEqual, s0, s1)})), t_float));
          break;
        case AluVectorOpcode::kDst: e = f4(cf(1.0f), mul1(fx(s0, 1), fx(s1, 1)), fx(s0, 2), fx(s1, 3)); break;
        case AluVectorOpcode::kMaxA:
          store(v_a0, m.a0_round(fx(s0, 3)));
          e = max4(s0, s1);
          break;
        default:
          throw Refuse{"unknown vector opcode " + std::to_string(uint32_t(a.vector_opcode))};
      }
      // 0.7.0: the marked components rounded toward zero (dot products: all of them).
      Id rtz_e = 0;
      const bool dot = a.vector_opcode == AluVectorOpcode::kDp4 || a.vector_opcode == AluVectorOpcode::kDp3 ||
                       a.vector_opcode == AluVectorOpcode::kDp2Add;
      const uint32_t marked = rtz & 0xFu;
      if (marked) {
        switch (a.vector_opcode) {
          case AluVectorOpcode::kAdd: rtz_e = m.add_rtz(s0, s1); break;
          case AluVectorOpcode::kMul: rtz_e = m.mul_rtz(s0, s1); break;
          case AluVectorOpcode::kMad: rtz_e = m.add_rtz(m.mul_rtz(s0, s1), s2); break;
          case AluVectorOpcode::kDp4: rtz_e = splat4(m.dot_rtz(s0, s1, 4, 0)); break;
          case AluVectorOpcode::kDp3: rtz_e = splat4(m.dot_rtz(s0, s1, 3, 0)); break;
          case AluVectorOpcode::kDp2Add: rtz_e = splat4(m.dot_rtz(s0, s1, 2, fx(s2, 0))); break;
          default: break;
        }
      }
      if (rtz_e) {
        const uint32_t mask = dot ? 0xFu : marked;
        if (mask == 0xFu) {
          e = rtz_e;
        } else {
          std::vector<uint32_t> idx(4);
          for (uint32_t i = 0; i < 4; ++i) idx[i] = (mask >> i & 1) ? 4 + i : i;
          e = b.op(spv::OpVectorShuffle, t_float4, {e, rtz_e, idx[0], idx[1], idx[2], idx[3]});
        }
      }
      if (a.vector_result.clamp) e = sat4(e);
      vr = e;
      if (a.vector_opcode >= AluVectorOpcode::kKillEq && a.vector_opcode <= AluVectorOpcode::kKillNe)
        kill_if(b.op(spv::OpFOrdNotEqual, t_bool, {fx(vr, 0), cf(0.0f)}));
    }

    Id sr = 0;
    if (do_scalar) {
      b.ensure_block();
      Id e = 0;
      const Id ps = load(t_float, v_ps);
      auto sb_ = [&] { return need(sb, "second scalar operand"); };
      auto r21 = [&](Id v) { return opt.canary_r21 ? m.r21(v) : v; };
      bool sets_ps = true;
      switch (a.scalar_opcode) {
        case AluScalarOpcode::kAdds: case AluScalarOpcode::kAddsc0: case AluScalarOpcode::kAddsc1:
          e = (rtz & kRoundScalar) ? m.add_rtz1(sa, sb_()) : fop(spv::OpFAdd, t_float, sa, sb_());
          break;
        case AluScalarOpcode::kAddsPrev: e = (rtz & kRoundScalar) ? m.add_rtz1(sa, ps) : fop(spv::OpFAdd, t_float, sa, ps); break;
        case AluScalarOpcode::kMuls: case AluScalarOpcode::kMulsc0: case AluScalarOpcode::kMulsc1:
          e = (rtz & kRoundScalar) ? m.mul_rtz1(sa, sb_()) : mul1(sa, sb_());
          break;
        case AluScalarOpcode::kMulsPrev: e = (rtz & kRoundScalar) ? m.mul_rtz1(sa, ps) : mul1(sa, ps); break;
        case AluScalarOpcode::kMulsPrev2: {
          // ps == -FLT_MAX, Inf or NaN in ps or b, or b not > 0 -> -FLT_MAX; else mul1(a, ps).
          const Id fmax_neg = b.const_float_bits(0x80000000u | kFltMaxBits);
          const Id bb = sb_();
          Id bad = b.op(spv::OpFOrdEqual, t_bool, {ps, fmax_neg});
          for (Id c : {m.isinf(ps), m.isnan(ps), m.isinf(bb), m.isnan(bb),
                       b.op(spv::OpLogicalNot, t_bool, {b.op(spv::OpFOrdGreaterThan, t_bool, {bb, cf(0.0f)})})})
            bad = b.op(spv::OpLogicalOr, t_bool, {bad, c});
          e = select(t_float, bad, fmax_neg, mul1(sa, ps));
          break;
        }
        case AluScalarOpcode::kMaxs: e = max1(sa, sb_()); break;
        case AluScalarOpcode::kMins: e = min1(sa, sb_()); break;
        case AluScalarOpcode::kSeqs: e = m.b2f(b.op(spv::OpFOrdEqual, t_bool, {sa, cf(0.0f)}), t_float); break;
        case AluScalarOpcode::kSgts: e = m.b2f(b.op(spv::OpFOrdGreaterThan, t_bool, {sa, cf(0.0f)}), t_float); break;
        case AluScalarOpcode::kSges: e = m.b2f(b.op(spv::OpFOrdGreaterThanEqual, t_bool, {sa, cf(0.0f)}), t_float); break;
        case AluScalarOpcode::kSnes:
          e = m.b2f(b.op(spv::OpLogicalNot, t_bool, {b.op(spv::OpFOrdEqual, t_bool, {sa, cf(0.0f)})}), t_float);
          break;
        case AluScalarOpcode::kFrcs: e = fop(spv::OpFSub, t_float, sa, b.glsl(GLSLstd450Floor, t_float, {sa})); break;
        case AluScalarOpcode::kTruncs: e = b.glsl(GLSLstd450Trunc, t_float, {sa}); break;
        case AluScalarOpcode::kFloors: e = b.glsl(GLSLstd450Floor, t_float, {sa}); break;
        case AluScalarOpcode::kExp: e = r21(b.glsl(GLSLstd450Exp2, t_float, {sa})); break;
        case AluScalarOpcode::kLog: e = r21(b.glsl(GLSLstd450Log2, t_float, {sa})); break;
        case AluScalarOpcode::kLogc: {
          const Id r = r21(b.glsl(GLSLstd450Log2, t_float, {sa}));
          const Id neg_inf = b.op(spv::OpLogicalAnd, t_bool, {m.isinf(r), b.op(spv::OpFOrdLessThan, t_bool, {r, cf(0.0f)})});
          e = select(t_float, neg_inf, b.const_float_bits(0x80000000u | kFltMaxBits), r);
          break;
        }
        case AluScalarOpcode::kRcp: e = r21(fop(spv::OpFDiv, t_float, cf(1.0f), sa)); break;
        case AluScalarOpcode::kRcpc: e = m.clamp_inf(r21(fop(spv::OpFDiv, t_float, cf(1.0f), sa))); break;
        case AluScalarOpcode::kRcpf: e = m.zero_inf(r21(fop(spv::OpFDiv, t_float, cf(1.0f), sa))); break;
        case AluScalarOpcode::kRsq: case AluScalarOpcode::kRsqc: case AluScalarOpcode::kRsqf: {
          // 1 / sqrt(a), precise (as the HLSL path's xe_rsq), not InverseSqrt.
          const Id r = r21(fop(spv::OpFDiv, t_float, cf(1.0f), b.glsl(GLSLstd450Sqrt, t_float, {sa})));
          e = a.scalar_opcode == AluScalarOpcode::kRsqc ? m.clamp_inf(r)
              : a.scalar_opcode == AluScalarOpcode::kRsqf ? m.zero_inf(r) : r;
          break;
        }
        case AluScalarOpcode::kMaxAs:
          store(v_a0, m.a0_round(sa));
          e = max1(sa, sb_());
          break;
        case AluScalarOpcode::kMaxAsf:
          store(v_a0, m.a0_floor(sa));
          e = max1(sa, sb_());
          break;
        case AluScalarOpcode::kSubs: case AluScalarOpcode::kSubsc0: case AluScalarOpcode::kSubsc1:
          e = (rtz & kRoundScalar) ? m.add_rtz1(sa, b.op(spv::OpFNegate, t_float, {sb_()})) : fop(spv::OpFSub, t_float, sa, sb_());
          break;
        case AluScalarOpcode::kSubsPrev:
          e = (rtz & kRoundScalar) ? m.add_rtz1(sa, b.op(spv::OpFNegate, t_float, {ps})) : fop(spv::OpFSub, t_float, sa, ps);
          break;
        case AluScalarOpcode::kSetpEq: case AluScalarOpcode::kSetpNe: case AluScalarOpcode::kSetpGt:
        case AluScalarOpcode::kSetpGe: {
          Id p0;
          switch (a.scalar_opcode) {
            case AluScalarOpcode::kSetpEq: p0 = b.op(spv::OpFOrdEqual, t_bool, {sa, cf(0.0f)}); break;
            case AluScalarOpcode::kSetpNe:
              p0 = b.op(spv::OpLogicalNot, t_bool, {b.op(spv::OpFOrdEqual, t_bool, {sa, cf(0.0f)})});
              break;
            case AluScalarOpcode::kSetpGt: p0 = b.op(spv::OpFOrdGreaterThan, t_bool, {sa, cf(0.0f)}); break;
            default: p0 = b.op(spv::OpFOrdGreaterThanEqual, t_bool, {sa, cf(0.0f)}); break;
          }
          store(v_p0, p0);
          e = m.b2f(b.op(spv::OpLogicalNot, t_bool, {p0}), t_float);
          break;
        }
        case AluScalarOpcode::kSetpInv: {
          const Id p0 = b.op(spv::OpFOrdEqual, t_bool, {sa, cf(1.0f)});
          store(v_p0, p0);
          e = select(t_float, p0, cf(0.0f), select(t_float, b.op(spv::OpFOrdEqual, t_bool, {sa, cf(0.0f)}), cf(1.0f), sa));
          break;
        }
        case AluScalarOpcode::kSetpPop: {
          const Id d = fop(spv::OpFSub, t_float, sa, cf(1.0f));
          const Id p0 = b.op(spv::OpFOrdLessThanEqual, t_bool, {d, cf(0.0f)});
          store(v_p0, p0);
          e = select(t_float, p0, cf(0.0f), d);
          break;
        }
        case AluScalarOpcode::kSetpClr:
          store(v_p0, b.const_bool(false));
          e = b.const_float_bits(kFltMaxBits);
          break;
        case AluScalarOpcode::kSetpRstr: {
          const Id p0 = b.op(spv::OpFOrdEqual, t_bool, {sa, cf(0.0f)});
          store(v_p0, p0);
          e = select(t_float, p0, cf(0.0f), sa);
          break;
        }
        case AluScalarOpcode::kKillsEq: e = m.b2f(b.op(spv::OpFOrdEqual, t_bool, {sa, cf(0.0f)}), t_float); break;
        case AluScalarOpcode::kKillsGt: e = m.b2f(b.op(spv::OpFOrdGreaterThan, t_bool, {sa, cf(0.0f)}), t_float); break;
        case AluScalarOpcode::kKillsGe: e = m.b2f(b.op(spv::OpFOrdGreaterThanEqual, t_bool, {sa, cf(0.0f)}), t_float); break;
        case AluScalarOpcode::kKillsNe:
          e = m.b2f(b.op(spv::OpLogicalNot, t_bool, {b.op(spv::OpFOrdEqual, t_bool, {sa, cf(0.0f)})}), t_float);
          break;
        case AluScalarOpcode::kKillsOne: e = m.b2f(b.op(spv::OpFOrdEqual, t_bool, {sa, cf(1.0f)}), t_float); break;
        case AluScalarOpcode::kSqrt: e = r21(b.glsl(GLSLstd450Sqrt, t_float, {sa})); break;
        case AluScalarOpcode::kSin: e = b.glsl(GLSLstd450Sin, t_float, {sa}); break;
        case AluScalarOpcode::kCos: e = b.glsl(GLSLstd450Cos, t_float, {sa}); break;
        case AluScalarOpcode::kRetainPrev: sets_ps = false; break;
        default: throw Refuse{"unknown scalar opcode " + std::to_string(uint32_t(a.scalar_opcode))};
      }
      if (sets_ps) store(v_ps, e);
      if (a.scalar_opcode >= AluScalarOpcode::kKillsEq && a.scalar_opcode <= AluScalarOpcode::kKillsOne)
        kill_if(b.op(spv::OpFOrdNotEqual, t_bool, {load(t_float, v_ps), cf(0.0f)}));
      b.ensure_block();
      const Id psn = load(t_float, v_ps);
      sr = a.scalar_result.clamp ? sat1(psn) : psn;  // the clamp applies to the written value; ps keeps the result
    }
    b.ensure_block();

    // Writes: both results go to the same kind of target (the decoder gives them the same target).
    const ucode::Result& v = a.vector_result;
    const ucode::Result& sres = a.scalar_result;
    if (v.target == Target::kRegister) {
      if (v.write_mask) store_register_masked(v, vr);
      if (sres.write_mask && sres.target == Target::kRegister && sr) store_register_masked(sres, splat4(sr));
      return;
    }
    if (!v.write_mask && !sres.write_mask) return;
    Id dst = 0;
    switch (v.target) {
      case Target::kInterpolator:
        dst = b.op(spv::OpAccessChain, b.type_pointer(spv::StorageClassFunction, t_float4), {v_o, ci(int(std::min(v.index, 15u)))});
        if (v.addressing != Addressing::kAbsolute) throw Refuse{"relative interpolator export"};
        break;
      case Target::kPosition: dst = v_opos; break;
      case Target::kPointSizeEdgeFlagKillVertex: dst = v_opts; break;
      case Target::kColor:
        if (v.addressing != Addressing::kAbsolute) throw Refuse{"relative colour export"};
        dst = b.op(spv::OpAccessChain, b.type_pointer(spv::StorageClassFunction, t_float4), {v_oc, ci(int(std::min(v.index, 3u)))});
        break;
      case Target::kDepth: dst = v_odepth; break;
      case Target::kExportAddress: case Target::kExportData: throw Refuse{"memexport (not yet)"};
      default: dst = v_oexport; break;
    }
    if (!dst) return;
    Id cur = load(t_float4, dst);
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t bit = 1u << i;
      Id c = 0;
      if (v.write_mask & bit) {
        const Swizzle sw = v.components[i];
        c = sw == Swizzle::k0 ? cf(0.0f) : sw == Swizzle::k1 ? cf(1.0f) : fx(vr, i);
      } else if ((sres.write_mask & bit) && sr) {
        c = sr;
      }
      if (c) cur = b.op(spv::OpCompositeInsert, t_float4, {c, cur, i});
    }
    store(dst, cur);
  };

  if (a.predicated) {
    Id c = load(t_bool, v_p0);
    if (!a.predicate_condition) c = b.op(spv::OpLogicalNot, t_bool, {c});
    if_(c, body);
  } else {
    body();
  }
}

}  // namespace xenos::spirv_xlat
