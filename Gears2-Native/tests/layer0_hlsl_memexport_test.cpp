// Unit tests for the translator's memory-exporting pixel shaders at a resolution scale (hlsl.cpp,
// HlslOptions::memexport_ps_guest_pixel; Xenia Edge 391d2252). Hand-built shaders: eA = c0, eM0 = c1, oC0 = c1.
// Game-free. Our code (MIT).
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>

#include "xenos/hlsl.h"
#include "xenos/ucode.h"

namespace uc = xenos::ucode;
namespace hl = xenos::hlsl;

namespace {
uc::Instruction Mov(uc::Target target, uint32_t index, uint32_t constant) {
  uc::Operand o;
  o.source = uc::Source::kConstantFloat;
  o.index = constant;
  uc::Instruction ins;
  ins.kind = uc::Instruction::Kind::kAlu;
  ins.alu.vector_opcode = uc::AluVectorOpcode::kMax;  // max(c, c) = c
  ins.alu.vector_result.target = target;
  ins.alu.vector_result.index = index;
  ins.alu.vector_result.write_mask = 0xF;
  ins.alu.vector_operand_count = 2;
  ins.alu.vector_operands[0] = o;
  ins.alu.vector_operands[1] = o;
  ins.alu.scalar_opcode = uc::AluScalarOpcode::kRetainPrev;
  return ins;
}

uc::Program Shader(bool vertex, bool exports) {
  uc::ControlFlow cf;
  cf.opcode = uc::CfOpcode::kExecEnd;
  cf.exec_end = true;
  if (exports) {
    cf.instructions.push_back(Mov(uc::Target::kExportAddress, 0, 0));
    cf.instructions.push_back(Mov(uc::Target::kExportData, 0, 1));
  }
  cf.instructions.push_back(Mov(vertex ? uc::Target::kPosition : uc::Target::kColor, 0, 1));
  cf.exec_count = uint32_t(cf.instructions.size());
  uc::Program p;
  p.is_vertex_shader = vertex;
  p.control_flow.push_back(cf);
  return p;
}

bool Has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

const char* kGuestPixel = "float4 pg = float4(floor(xe_in.position.xy / xe_rs), 0.0, 0.0);";
const char* kHostPixel = "xe_in.position.xy / xe_rs - 0.5";
const char* kGate = "(xe_sys0.x & 128u) == 0u || !xe_mx_pixel) return;";
const char* kWhich = "xe_mx_pixel = all(uint2(xe_in.position.xy) % xe_mrs == xe_mrs / 2u);";
}  // namespace

TEST_CASE("memexport pixel shader: off keeps every host pixel exporting with the host position", "[hlsl][memexport]") {
  const hl::Translation t = hl::TranslateToHlsl(Shader(false, true));
  REQUIRE(t.memexport);
  CHECK(Has(t.hlsl, kHostPixel));
  CHECK(!Has(t.hlsl, "xe_mx_pixel"));
}

TEST_CASE("memexport pixel shader: on exports from one host pixel with the guest position", "[hlsl][memexport]") {
  hl::HlslOptions o;
  o.memexport_ps_guest_pixel = true;
  const hl::Translation t = hl::TranslateToHlsl(Shader(false, true), o);
  REQUIRE(t.memexport);
  CHECK(Has(t.hlsl, kGuestPixel));
  CHECK(!Has(t.hlsl, kHostPixel));
  CHECK(Has(t.hlsl, kGate));
  CHECK(Has(t.hlsl, kWhich));
  // The pixel is chosen before the program runs (an export can flush mid-program).
  CHECK(t.hlsl.find(kWhich) < t.hlsl.find("xe_memexport_flush();\n", t.hlsl.find("main")));
}

TEST_CASE("memexport pixel shader option: other shaders' text is unchanged", "[hlsl][memexport]") {
  hl::HlslOptions o;
  o.memexport_ps_guest_pixel = true;
  for (const bool vertex : {false, true}) {
    for (const bool exports : {false, true}) {
      if (!vertex && exports) continue;  // the one the option is for
      const uc::Program p = Shader(vertex, exports);
      CHECK(hl::TranslateToHlsl(p, o).hlsl == hl::TranslateToHlsl(p).hlsl);
    }
  }
}
