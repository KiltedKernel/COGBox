// Layer 0: the SPIR-V translator's shared state between its parts (spirv_xlat.cpp: module, I/O, control flow,
// operands and results; spirv_xlat_alu.cpp: ALU; spirv_xlat_fetch.cpp: vertex and texture fetch). Not a public
// header. Our own code (MIT).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "xenos/spirv_xlat.h"
#include "xenos/spirv_xlat_builder.h"
#include "xenos/ucode.h"
#include "xenos/ucode_analysis.h"

namespace xenos::spirv_xlat {

// Thrown inside the translator for a shader it does not handle; Translate() turns it into Result::refused.
struct Refuse {
  std::string why;
};

class Translator {
 public:
  Translator(const ucode::Program& program, const Options& options);
  Result Run();

  // ---- Builder and common types (public to the ALU / fetch parts) -----------------------------------------------
  ModuleBuilder b;
  const ucode::Program& p;
  const Options& opt;
  ucode::Analysis an;
  ucode::RoundingMarks rtz_marks;
  bool vertex = true;

  Id t_void = 0, t_bool = 0, t_int = 0, t_uint = 0, t_float = 0;
  Id t_float2 = 0, t_float3 = 0, t_float4 = 0, t_int4 = 0, t_uint2 = 0, t_uint4 = 0, t_bool4 = 0;
  Id glsl = 0;

  // Variables (Function storage unless noted).
  uint32_t reg_count = 1;       // r[] length (64 when relative)
  Id v_r = 0, v_ps = 0, v_p0 = 0, v_a0 = 0, v_aL = 0;
  Id v_loop_depth = 0, v_loop_iter = 0, v_loop_lc = 0, v_call_depth = 0, v_ret = 0;
  Id v_pc = 0, v_guard = 0;
  Id v_o = 0, v_opos = 0, v_opts = 0, v_oc = 0, v_odepth = 0, v_oexport = 0;
  Id v_lod = 0, v_grad_h = 0, v_grad_v = 0;
  Id v_vfa = 0;                 // the last full vertex fetch's dword address (minis reuse it)
  Id sb_shared = 0, sb_ring = 0;
  // Textures (set 1: 2D at k, cube at 32 + k, 3D at 64 + k) and samplers (set 2 at k), made on first use.
  Id tex_2d[32] = {}, tex_cube[32] = {}, tex_3d[32] = {}, samplers[32] = {};
  uint32_t slots_2d = 0, slots_3d = 0, slots_cube = 0;  // guest memory (set 1 b96) and the upload ring (b97), made on first use
  // Uniform blocks (set 0).
  Id u_system = 0, u_float = 0, u_boolloop = 0, u_fetch = 0;
  // Inputs / outputs.
  Id in_vertex_index = 0, in_interp = 0, in_frag_coord = 0, in_front_facing = 0;
  Id out_interp = 0, out_position = 0, out_color[4] = {}, out_depth = 0;

  // ---- Value helpers ------------------------------------------------------------------------------------------
  Id cf(float v) { return b.const_float(v); }
  Id cu(uint32_t v) { return b.const_uint(v); }
  Id ci(int32_t v) { return b.const_int(v); }
  Id f4(Id x, Id y, Id z, Id w) { return b.op(spv::OpCompositeConstruct, t_float4, {x, y, z, w}); }
  Id splat4(Id s) { return f4(s, s, s, s); }
  Id comp(Id v, uint32_t i, Id type) { return b.op(spv::OpCompositeExtract, type, {v, i}); }
  Id fx(Id v, uint32_t i) { return comp(v, i, t_float); }
  Id load(Id type, Id ptr) { return b.op(spv::OpLoad, type, {ptr}); }
  void store(Id ptr, Id value) { b.op_no_result(spv::OpStore, {ptr, value}); }
  Id fop(spv::Op op, Id type, Id a, Id c);           // a float op, NoContraction when Options::precise
  Id select(Id type, Id cond, Id a, Id c) { return b.op(spv::OpSelect, type, {cond, a, c}); }
  Id bitcast(Id type, Id v) { return b.op(spv::OpBitcast, type, {v}); }

  // System constants: XeSystem (b0) component k of vector `vec` (0 sys0, 1 ndc_scale, 2 ndc_offset, 3 colour exp
  // scale, 4 sys1, 5 sys2), as uint or float.
  Id sys_u(uint32_t vec, uint32_t k);
  Id sys_f(uint32_t vec, uint32_t k);
  Id bool_const(uint32_t index);     // bool constant b# (bool)
  Id loop_const(uint32_t index);     // loop constant i# (uint)
  Id fetch_dword(Id index_uint);     // fetch constant dword (uint)

  // ---- Operands and results ------------------------------------------------------------------------------------
  Id reg_ptr(uint32_t index, ucode::Addressing addressing);  // pointer to r[n] (aL-relative wraps at 64)
  Id operand4(const ucode::Operand& o);                      // swizzled, abs / negate applied
  Id operand1(const ucode::Operand& o, uint32_t component);
  void store_register_masked(const ucode::Result& r, Id value4);  // r.write_mask components of value4
  void store_fetch_result(const ucode::Result& r, Id value4);    // fetch-style components (0 / 1 constants)

  // ---- Xenos maths (as the renderer's other paths; spirv_xlat_alu.cpp) -----------------------------------------
  Id mul4(Id a, Id c);   // legacy multiply: a zero factor gives +0
  Id mul1(Id a, Id c);
  Id max4(Id a, Id c);   // D3D9 order on the bits, flushed
  Id min4(Id a, Id c);
  Id max1(Id a, Id c);
  Id min1(Id a, Id c);
  Id sat1(Id v);
  Id sat4(Id v);
  void emit_alu(const ucode::Alu& alu, uint8_t rtz);
  void kill_if(Id condition);  // pixel shaders: demote / kill where condition holds

  // ---- Fetch (spirv_xlat_fetch.cpp) ------------------------------------------------------------------------
  void emit_vertex_fetch(const ucode::VertexFetch& f);
  void emit_texture_fetch(const ucode::TextureFetch& f);

  // Predicated wrapper: runs body only where p0 == condition.
  template <typename F>
  void if_(Id condition, F&& body) {
    const Id then_l = b.make_id(), merge_l = b.make_id();
    b.selection_merge(merge_l);
    b.branch_conditional(condition, then_l, merge_l);
    b.begin_block(then_l);
    body();
    if (b.block_open()) b.branch(merge_l);
    b.begin_block(merge_l);
  }

 private:
  void declare_resources();
  void declare_io();
  void prologue();
  void epilogue();
  void emit_exec_body(const ucode::ControlFlow& cf);
  void emit_straight_line(Id function_end);
  void emit_pc_loop();
  Id exec_condition(const ucode::ControlFlow& cf, bool branch);  // 0 = unconditional
};

}  // namespace xenos::spirv_xlat
