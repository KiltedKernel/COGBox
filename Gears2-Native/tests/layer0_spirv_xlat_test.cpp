// Unit tests for the SPIR-V translator (include/xenos/spirv_xlat.h): hand-built shaders through Translate(), checking
// that modules are produced (or refused with a reason) for straight-line code, predicates, loops, calls, jumps,
// kills, depth and the variants. GN_SPIRV_DUMP=<dir> writes every module there so spirv-val can check them outside
// the tests (tools: spirv-val --target-env vulkan1.1/1.2/1.3). Game-free. Our code (MIT).
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "xenos/spirv_xlat.h"
#include "xenos/ucode.h"

namespace uc = xenos::ucode;
namespace sx = xenos::spirv_xlat;

namespace {
uc::Operand Reg(uint32_t i, uc::Addressing a = uc::Addressing::kAbsolute) {
  uc::Operand o;
  o.index = i;
  o.addressing = a;
  return o;
}
uc::Operand Const(uint32_t i, uc::Addressing a = uc::Addressing::kAbsolute) {
  uc::Operand o = Reg(i, a);
  o.source = uc::Source::kConstantFloat;
  return o;
}
uc::Instruction Vec(uc::AluVectorOpcode op, uc::Target t, uint32_t idx, std::initializer_list<uc::Operand> ops,
                    uint32_t mask = 0xF) {
  uc::Instruction ins;
  ins.kind = uc::Instruction::Kind::kAlu;
  ins.alu.vector_opcode = op;
  ins.alu.vector_result.target = t;
  ins.alu.vector_result.index = idx;
  ins.alu.vector_result.write_mask = mask;
  ins.alu.vector_operand_count = uint32_t(ops.size());
  uint32_t n = 0;
  for (const auto& o : ops) ins.alu.vector_operands[n++] = o;
  ins.alu.scalar_opcode = uc::AluScalarOpcode::kRetainPrev;
  ins.alu.scalar_result.target = t;
  return ins;
}
uc::Instruction Scl(uc::AluScalarOpcode op, uc::Target t, uint32_t idx, std::initializer_list<uc::Operand> ops,
                    uint32_t mask = 0x1) {
  uc::Instruction ins = Vec(uc::AluVectorOpcode::kMax, t, idx, {Reg(0), Reg(0)}, 0);
  ins.alu.scalar_opcode = op;
  ins.alu.scalar_result.target = t;
  ins.alu.scalar_result.index = idx;
  ins.alu.scalar_result.write_mask = mask;
  ins.alu.scalar_operand_count = uint32_t(ops.size());
  uint32_t n = 0;
  for (const auto& o : ops) ins.alu.scalar_operands[n++] = o;
  return ins;
}
uc::ControlFlow Exec(uint32_t index, std::initializer_list<uc::Instruction> list, bool end = false) {
  uc::ControlFlow cf;
  cf.opcode = end ? uc::CfOpcode::kExecEnd : uc::CfOpcode::kExec;
  cf.index = index;
  cf.exec_end = end;
  for (const auto& i : list) cf.instructions.push_back(i);
  cf.exec_count = uint32_t(list.size());
  return cf;
}
uc::Program Prog(bool vertex, std::initializer_list<uc::ControlFlow> cfs) {
  uc::Program p;
  p.is_vertex_shader = vertex;
  for (const auto& c : cfs) p.control_flow.push_back(c);
  return p;
}

int g_dump = 0;
sx::Result Run(const uc::Program& p, sx::Options o = {}) {
  const sx::Result r = sx::Translate(p, o);
  if (r.ok) {
    if (const char* dir = std::getenv("GN_SPIRV_DUMP")) {
      char name[64];
      std::snprintf(name, sizeof(name), "/xlat-%03d-%x.spv", g_dump++, o.spirv_version);
      if (FILE* f = std::fopen((std::string(dir) + name).c_str(), "wb")) {
        std::fwrite(r.words.data(), 4, r.words.size(), f);
        std::fclose(f);
      }
    }
  }
  return r;
}
sx::Result RunAll(const uc::Program& p, sx::Options o = {}) {
  sx::Result last;
  for (uint32_t v : {0x00010300u, 0x00010500u, 0x00010600u}) {
    o.spirv_version = v;
    last = Run(p, o);
    if (!last.ok) return last;
  }
  return last;
}
}  // namespace

TEST_CASE("xlat: a straight-line vertex shader - position and an interpolator", "[spirv_xlat]") {
  const auto r = RunAll(Prog(true, {Exec(0, {Vec(uc::AluVectorOpcode::kMad, uc::Target::kPosition, 0, {Reg(0), Const(0), Const(1)}),
                                             Vec(uc::AluVectorOpcode::kDp4, uc::Target::kInterpolator, 3, {Const(2), Const(3)})},
                                        true)}));
  REQUIRE(r.ok);
  CHECK_FALSE(r.pixel);
  CHECK(r.interpolators_written == (1u << 3));
  CHECK(r.words.size() > 5);
}

TEST_CASE("xlat: a pixel shader - colour, depth, kill, predicates and every scalar op", "[spirv_xlat]") {
  std::vector<uc::Instruction> list;
  list.push_back(Vec(uc::AluVectorOpcode::kMul, uc::Target::kRegister, 1, {Reg(0), Const(5)}));
  list.push_back(Vec(uc::AluVectorOpcode::kKillGt, uc::Target::kRegister, 2, {Reg(1), Const(6)}, 0));
  list.push_back(Scl(uc::AluScalarOpcode::kSetpGt, uc::Target::kRegister, 3, {Reg(1)}));
  for (uint32_t s = 0; s <= 49; ++s) {
    if (s == 41) continue;  // not an opcode
    const auto op = uc::AluScalarOpcode(s);
    const bool two = op == uc::AluScalarOpcode::kAdds || op == uc::AluScalarOpcode::kMuls ||
                     op == uc::AluScalarOpcode::kMaxs || op == uc::AluScalarOpcode::kMins ||
                     op == uc::AluScalarOpcode::kSubs || op == uc::AluScalarOpcode::kMulsPrev2 ||
                     op == uc::AluScalarOpcode::kMaxAs || op == uc::AluScalarOpcode::kMaxAsf ||
                     (s >= 42 && s <= 47);
    uc::Operand x = Reg(1);
    if (two) {
      x.component_count = 2;
      x.components[1] = uc::Swizzle::kY;
    }
    uc::Instruction i = Scl(op, uc::Target::kRegister, 4, {x});
    i.alu.predicated = (s % 3) == 0;
    i.alu.predicate_condition = (s % 2) == 0;
    list.push_back(i);
  }
  uc::Instruction depth = Vec(uc::AluVectorOpcode::kAdd, uc::Target::kDepth, 0, {Reg(4), Const(7)}, 0x1);
  list.push_back(depth);
  uc::ControlFlow cf;
  cf.opcode = uc::CfOpcode::kExecEnd;
  cf.exec_end = true;
  cf.instructions = list;
  uc::ControlFlow last = Exec(1, {Vec(uc::AluVectorOpcode::kMax, uc::Target::kColor, 0, {Reg(4), Reg(1)})}, true);
  const auto prog = Prog(false, {cf, last});
  const auto r = RunAll(prog);
  INFO(r.refused);
  REQUIRE(r.ok);
  CHECK(r.pixel);
  CHECK(r.writes_depth);
  sx::Options no_demote;
  no_demote.demote_to_helper = false;
  CHECK(RunAll(prog, no_demote).ok);
  sx::Options variant;
  variant.no_alpha_test = true;
  variant.no_color_outputs = true;
  CHECK(RunAll(prog, variant).ok);
}

TEST_CASE("xlat: every vector op with clamps and partial masks", "[spirv_xlat]") {
  std::vector<uc::Instruction> list;
  for (uint32_t v = 0; v <= 29; ++v) {
    uc::Instruction i = Vec(uc::AluVectorOpcode(v), uc::Target::kRegister, 2 + v % 5, {Reg(0), Const(v), Reg(1)}, 1 + v % 15);
    i.alu.vector_result.clamp = (v % 2) == 1;
    list.push_back(i);
  }
  uc::ControlFlow cf;
  cf.opcode = uc::CfOpcode::kExecEnd;
  cf.exec_end = true;
  cf.instructions = list;
  const auto r = RunAll(Prog(false, {cf}));
  INFO(r.refused);
  CHECK(r.ok);
}

TEST_CASE("xlat: loops (aL-relative registers and constants), calls, jumps, conditional execs", "[spirv_xlat]") {
  uc::ControlFlow loop;
  loop.opcode = uc::CfOpcode::kLoopStart;
  loop.index = 0;
  loop.loop_constant = 3;
  loop.target = 4;
  uc::ControlFlow body = Exec(1, {Vec(uc::AluVectorOpcode::kAdd, uc::Target::kRegister, 1, {Reg(0, uc::Addressing::kLoopRelative), Const(10, uc::Addressing::kLoopRelative)})});
  body.opcode = uc::CfOpcode::kCondExec;
  body.exec_type = uc::ControlFlow::ExecType::kConditional;
  body.bool_constant = 77;
  body.condition = true;
  uc::ControlFlow call;
  call.opcode = uc::CfOpcode::kCondCall;
  call.index = 2;
  call.target = 6;
  call.branch_type = uc::ControlFlow::ExecType::kPredicated;
  uc::ControlFlow end;
  end.opcode = uc::CfOpcode::kLoopEnd;
  end.index = 3;
  end.loop_constant = 3;
  end.target = 1;
  end.predicated_break = true;
  uc::ControlFlow done = Exec(4, {Vec(uc::AluVectorOpcode::kMad, uc::Target::kPosition, 0, {Reg(1), Const(0, uc::Addressing::kAddressRegisterRelative), Reg(0)})}, true);
  uc::ControlFlow jmp;
  jmp.opcode = uc::CfOpcode::kCondJmp;
  jmp.index = 5;
  jmp.target = 4;
  uc::ControlFlow sub = Exec(6, {Scl(uc::AluScalarOpcode::kMaxAs, uc::Target::kRegister, 2, {Reg(1), Reg(0)})});
  uc::ControlFlow ret;
  ret.opcode = uc::CfOpcode::kReturn;
  ret.index = 7;
  const auto r = RunAll(Prog(true, {loop, body, call, end, done, jmp, sub, ret}));
  INFO(r.refused);
  CHECK(r.ok);
  sx::Options rtz;
  rtz.vs_round_toward_zero = true;
  rtz.vertex_index_clamp = true;
  CHECK(RunAll(Prog(true, {loop, body, call, end, done, jmp, sub, ret}), rtz).ok);
}

TEST_CASE("xlat: fetches are handled; what is not handled yet is refused with a reason", "[spirv_xlat]") {
  uc::Instruction vf;
  vf.kind = uc::Instruction::Kind::kVertexFetch;
  vf.vfetch.result.target = uc::Target::kRegister;
  vf.vfetch.result.write_mask = 0xF;
  vf.vfetch.data_format = 38;  // 32_32_32_32_FLOAT
  vf.vfetch.stride = 4;
  CHECK(RunAll(Prog(true, {Exec(0, {vf}, true)})).ok);  // vertex fetch is handled
  uc::Instruction tf;
  tf.kind = uc::Instruction::Kind::kTextureFetch;
  tf.tfetch.has_fetch_constant = true;
  tf.tfetch.fetch_constant = 2;
  tf.tfetch.dimension = uc::FetchDimension::k2D;
  tf.tfetch.has_result = true;
  tf.tfetch.result.target = uc::Target::kRegister;
  tf.tfetch.result.write_mask = 0xF;
  CHECK(RunAll(Prog(false, {Exec(0, {tf}, true)})).ok);  // texture fetch is handled
  sx::Options no_swizzle;
  no_swizzle.image_view_format_swizzle = false;
  const auto r = sx::Translate(Prog(false, {Exec(0, {tf}, true)}), no_swizzle);
  CHECK_FALSE(r.ok);
  CHECK(r.refused.find("swizzle") != std::string::npos);
  const auto m = sx::Translate(Prog(true, {Exec(0, {Vec(uc::AluVectorOpcode::kMul, uc::Target::kExportAddress, 0, {Reg(0), Const(0)})}, true)}), {});
  CHECK_FALSE(m.ok);
  CHECK(m.refused.find("memexport") != std::string::npos);
}
