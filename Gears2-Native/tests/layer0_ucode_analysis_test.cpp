// Unit tests for ucode::Analyze (include/xenos/ucode_analysis.h): hand-built programs, one fact at a time.
// Game-free. Our code (MIT).
#include <catch2/catch_test_macros.hpp>

#include <cstdint>

#include "xenos/ucode.h"
#include "xenos/ucode_analysis.h"

namespace uc = xenos::ucode;

namespace {
uc::Operand Reg(uint32_t index, uc::Addressing addressing = uc::Addressing::kAbsolute) {
  uc::Operand o;
  o.source = uc::Source::kRegister;
  o.index = index;
  o.addressing = addressing;
  return o;
}
uc::Operand Const(uint32_t index, uc::Addressing addressing = uc::Addressing::kAbsolute) {
  uc::Operand o = Reg(index, addressing);
  o.source = uc::Source::kConstantFloat;
  return o;
}
uc::Instruction Add(uc::Target target, uint32_t index, const uc::Operand& a, const uc::Operand& b,
                    uint32_t mask = 0xF) {
  uc::Instruction ins;
  ins.kind = uc::Instruction::Kind::kAlu;
  ins.alu.vector_opcode = uc::AluVectorOpcode::kAdd;
  ins.alu.vector_result.target = target;
  ins.alu.vector_result.index = index;
  ins.alu.vector_result.write_mask = mask;
  ins.alu.vector_operand_count = 2;
  ins.alu.vector_operands[0] = a;
  ins.alu.vector_operands[1] = b;
  ins.alu.scalar_opcode = uc::AluScalarOpcode::kRetainPrev;
  return ins;
}
uc::Program One(bool vertex, std::initializer_list<uc::Instruction> list) {
  uc::ControlFlow cf;
  cf.opcode = uc::CfOpcode::kExecEnd;
  cf.exec_end = true;
  cf.exec_count = uint32_t(list.size());
  for (const auto& i : list) cf.instructions.push_back(i);
  uc::Program p;
  p.is_vertex_shader = vertex;
  p.control_flow.push_back(cf);
  return p;
}
}  // namespace

TEST_CASE("analysis: registers, constants and colour outputs of a pixel shader", "[ucode][analysis]") {
  const uc::Analysis a = uc::Analyze(One(false, {Add(uc::Target::kRegister, 5, Reg(2), Const(7)),
                                                 Add(uc::Target::kColor, 1, Reg(5), Const(200))}));
  CHECK(a.register_static_bound == 6);
  CHECK_FALSE(a.uses_register_dynamic_addressing);
  CHECK(a.float_constants_read.test(7));
  CHECK(a.float_constants_read.test(200));
  CHECK(a.float_constants_read.count() == 2);
  CHECK_FALSE(a.uses_float_constants_dynamic);
  CHECK(a.color_targets_written == 0x2);
  CHECK_FALSE(a.writes_depth);
  CHECK_FALSE(a.kills_pixels);
  CHECK(a.cf_pair_count == 1);
}

TEST_CASE("analysis: relative addressing marks dynamic registers and constants", "[ucode][analysis]") {
  const uc::Analysis a = uc::Analyze(
      One(true, {Add(uc::Target::kRegister, 3, Reg(1, uc::Addressing::kLoopRelative),
                     Const(4, uc::Addressing::kAddressRegisterRelative))}));
  CHECK(a.uses_register_dynamic_addressing);
  CHECK(a.uses_float_constants_dynamic);
  CHECK(a.register_static_bound == 4);
}

TEST_CASE("analysis: vertex outputs - position, interpolators, point size; masked-off writes count for nothing",
          "[ucode][analysis]") {
  const uc::Analysis a = uc::Analyze(One(true, {Add(uc::Target::kPosition, 0, Reg(0), Reg(0)),
                                                Add(uc::Target::kInterpolator, 3, Reg(0), Reg(0)),
                                                Add(uc::Target::kInterpolator, 9, Reg(0), Reg(0), 0),
                                                Add(uc::Target::kPointSizeEdgeFlagKillVertex, 0, Reg(0), Reg(0), 0x1)}));
  CHECK(a.writes_position);
  CHECK(a.interpolators_written == (1u << 3));
  CHECK(a.point_size_edge_flag_kill_vertex_written == 0x1);
  CHECK(a.color_targets_written == 0);  // not a pixel shader output
}

TEST_CASE("analysis: kills, depth and memexport", "[ucode][analysis]") {
  uc::Instruction kill = Add(uc::Target::kRegister, 0, Reg(0), Reg(1));
  kill.alu.vector_opcode = uc::AluVectorOpcode::kKillGt;
  const uc::Analysis ps = uc::Analyze(One(false, {kill, Add(uc::Target::kDepth, 0, Reg(0), Reg(0), 0x1)}));
  CHECK(ps.kills_pixels);
  CHECK(ps.writes_depth);
  const uc::Analysis vs = uc::Analyze(One(true, {Add(uc::Target::kExportAddress, 0, Reg(0), Reg(0)),
                                                 Add(uc::Target::kExportData, 2, Reg(0), Reg(0))}));
  CHECK(vs.memexport_address_written);
  CHECK(vs.memexport_data_written == (1u << 2));
}

TEST_CASE("analysis: fetch slots, dimensions and filter overrides", "[ucode][analysis]") {
  uc::Instruction vf;
  vf.kind = uc::Instruction::Kind::kVertexFetch;
  vf.vfetch.fetch_constant = 95;
  vf.vfetch.result.target = uc::Target::kRegister;
  vf.vfetch.result.index = 1;
  vf.vfetch.result.write_mask = 0xF;
  vf.vfetch.address = Reg(0);
  uc::Instruction tf;
  tf.kind = uc::Instruction::Kind::kTextureFetch;
  tf.tfetch.has_fetch_constant = true;
  tf.tfetch.fetch_constant = 4;
  tf.tfetch.dimension = uc::FetchDimension::k2D;
  tf.tfetch.has_result = true;
  tf.tfetch.result.target = uc::Target::kRegister;
  tf.tfetch.result.index = 2;
  tf.tfetch.result.write_mask = 0xF;
  tf.tfetch.coordinates = Reg(1);
  tf.tfetch.mag_filter = uc::TextureFilter::kPoint;
  const uc::Analysis a = uc::Analyze(One(true, {vf, tf}));
  CHECK(a.vertex_fetch_constants_used.test(95));
  CHECK(a.texture_fetch_constants_used == (1u << 4));
  CHECK(a.texture_dimensions[4] == (1u << uint32_t(uc::FetchDimension::k2D)));
  CHECK(a.texture_filter_overrides);
  CHECK(a.register_static_bound == 3);
}

TEST_CASE("analysis: control flow - bool / loop constants, calls, predicates", "[ucode][analysis]") {
  uc::Program p = One(false, {Add(uc::Target::kColor, 0, Reg(0), Reg(0))});
  uc::ControlFlow cond;
  cond.opcode = uc::CfOpcode::kCondExec;
  cond.index = 0;
  cond.bool_constant = 130;
  uc::ControlFlow loop;
  loop.opcode = uc::CfOpcode::kLoopStart;
  loop.index = 1;
  loop.loop_constant = 7;
  uc::ControlFlow call;
  call.opcode = uc::CfOpcode::kCondCall;
  call.index = 2;
  call.branch_type = uc::ControlFlow::ExecType::kPredicated;
  p.control_flow.front().index = 3;
  p.control_flow.insert(p.control_flow.begin(), {cond, loop, call});
  const uc::Analysis a = uc::Analyze(p);
  CHECK(a.bool_constants_used.test(130));
  CHECK(a.loop_constants_used == (1u << 7));
  CHECK(a.uses_loops);
  CHECK(a.uses_subroutine_calls);
  CHECK(a.uses_predicates);
  CHECK(a.cf_pair_count == 2);
}
