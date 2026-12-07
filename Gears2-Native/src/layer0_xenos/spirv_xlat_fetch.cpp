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
    // Both loads are guarded: the ring index only where it is the ring, the masked guest index otherwise.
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

void Translator::emit_texture_fetch(const TextureFetch&) { throw Refuse{"texture fetch (not yet)"}; }

}  // namespace xenos::spirv_xlat
