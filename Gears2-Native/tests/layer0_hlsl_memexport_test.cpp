// Unit tests for the translator's memory-exporting pixel shaders at a resolution scale (hlsl.cpp,
// HlslOptions::memexport_ps_guest_pixel; Xenia Edge 391d2252). Hand-built shaders: eA = c0, eM0 = c1, oC0 = c1.
// The direct DXBC generator (dxbc_gen.cpp, the main D3D12 / Vulkan path) is checked at the instruction level.
// Game-free. Our code (MIT).
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstring>
#include <map>
#include <string>

#include "xenos/dxbc_gen.h"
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

// ---- DXBC (dxbc_gen.cpp) ----
namespace {
namespace dg = xenos::dxbc_gen;
// D3D shader-model opcodes (D3D10_SB_OPCODE_TYPE / D3D11_SB_OPCODE_TYPE).
constexpr uint32_t kOpINE = 0x27, kOpRoundNI = 0x41, kOpUDiv = 0x4E, kOpUBFE = 0x8A, kOpCustomData = 0x35;

uint32_t Dword(const std::vector<uint8_t>& b, size_t at) {
  uint32_t v = 0;
  if (at + 4 <= b.size()) std::memcpy(&v, b.data() + at, 4);
  return v;
}
// Opcode -> count over the SHEX (or SHDR) chunk of a DXBC container.
std::map<uint32_t, int> Opcodes(const std::vector<uint8_t>& dxbc) {
  std::map<uint32_t, int> n;
  REQUIRE(Dword(dxbc, 0) == 0x43425844u);  // "DXBC"
  const uint32_t chunks = Dword(dxbc, 28);
  for (uint32_t c = 0; c < chunks; ++c) {
    const size_t at = Dword(dxbc, 32 + 4 * c);
    const uint32_t fourcc = Dword(dxbc, at);
    if (fourcc != 0x58454853u && fourcc != 0x52444853u) continue;  // "SHEX", "SHDR"
    const size_t code = at + 8;
    const uint32_t dwords = Dword(dxbc, code + 4);  // the program's length in dwords, version token included
    for (uint32_t i = 2; i < dwords;) {
      const uint32_t token = Dword(dxbc, code + 4 * i);
      const uint32_t op = token & 0x7FF;
      uint32_t len = op == kOpCustomData ? Dword(dxbc, code + 4 * (i + 1)) : (token >> 24) & 0x7F;
      ++n[op];
      if (len == 0) break;  // malformed: stop rather than loop
      i += len;
    }
  }
  return n;
}
}  // namespace

TEST_CASE("memexport pixel shader (DXBC): on adds the guest-pixel gate and floor(host / scale)", "[dxbc][memexport]") {
  hl::HlslOptions on;
  on.memexport_ps_guest_pixel = true;
  const dg::DxbcTranslation off_t = dg::TranslateToDxbc(Shader(false, true));
  const dg::DxbcTranslation on_t = dg::TranslateToDxbc(Shader(false, true), on);
  REQUIRE(off_t.ok);
  REQUIRE(on_t.ok);
  CHECK(on_t.meta.memexport);
  const auto off_ops = Opcodes(off_t.bytecode), on_ops = Opcodes(on_t.bytecode);
  auto count = [](const std::map<uint32_t, int>& m, uint32_t op) { auto it = m.find(op); return it == m.end() ? 0 : it->second; };
  // The gate, once per place the export is flushed: scale = ubfe(4, 8, sys0.w), host % scale (udiv), != scale / 2
  // (ine) - the three rise together, and nothing else of those kinds is added.
  const int gates = count(on_ops, kOpUDiv) - count(off_ops, kOpUDiv);
  CHECK(gates >= 1);
  CHECK(count(on_ops, kOpUBFE) - count(off_ops, kOpUBFE) == gates);
  CHECK(count(on_ops, kOpINE) - count(off_ops, kOpINE) == gates);
  // The position: one round_ni of host / scale in place of 0.7.3.1's round_ni(host) + select between the two.
  CHECK(count(off_ops, kOpRoundNI) >= 1);
  CHECK(count(on_ops, kOpRoundNI) == count(off_ops, kOpRoundNI));
  CHECK(on_t.bytecode != off_t.bytecode);
}

TEST_CASE("memexport pixel shader option (DXBC): other shaders' bytecode is unchanged", "[dxbc][memexport]") {
  hl::HlslOptions o;
  o.memexport_ps_guest_pixel = true;
  for (const bool vertex : {false, true}) {
    for (const bool exports : {false, true}) {
      if (!vertex && exports) continue;
      const uc::Program p = Shader(vertex, exports);
      const dg::DxbcTranslation a = dg::TranslateToDxbc(p, o), b = dg::TranslateToDxbc(p);
      REQUIRE(a.ok);
      CHECK(a.bytecode == b.bytecode);
    }
  }
}
