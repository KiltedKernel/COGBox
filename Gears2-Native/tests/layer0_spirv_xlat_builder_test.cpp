// Unit tests for the SPIR-V translator's module builder (include/xenos/spirv_xlat_builder.h): the capabilities,
// extensions and entry-point interface it chooses for each SPIR-V version. A small pixel shader that reads a uniform
// buffer, demotes, queries an image's size and uses float controls is built at 1.0, 1.3, 1.5 and 1.6. Setting
// GN_SPIRV_DUMP=<dir> also writes the modules there (spirv-val checks them outside the tests). Game-free. Ours (MIT).
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "xenos/spirv_xlat_builder.h"

namespace sx = xenos::spirv_xlat;

namespace {

std::vector<uint32_t> Build(uint32_t version) {
  sx::ModuleBuilder b(version);
  b.add_capability(spv::CapabilityShader);
  const sx::Id t_void = b.type_void(), t_f = b.type_float(), t_v4 = b.type_vector(t_f, 4);
  const sx::Id t_i = b.type_int(true), t_v2i = b.type_vector(t_i, 2);
  // Uniform block { vec4 c; } at set 0 binding 0.
  const sx::Id block = b.type_struct({t_v4});
  b.decorate(block, spv::DecorationBlock);
  b.decorate_member(block, 0, spv::DecorationOffset, {0});
  const sx::Id ubo = b.global_variable(b.type_pointer(spv::StorageClassUniform, block), spv::StorageClassUniform);
  b.decorate(ubo, spv::DecorationDescriptorSet, {0});
  b.decorate(ubo, spv::DecorationBinding, {0});
  // A 2D texture at set 1 binding 0.
  const sx::Id t_img = b.type_image(spv::Dim2D, false);
  const sx::Id tex = b.global_variable(b.type_pointer(spv::StorageClassUniformConstant, t_img),
                                       spv::StorageClassUniformConstant);
  b.decorate(tex, spv::DecorationDescriptorSet, {1});
  b.decorate(tex, spv::DecorationBinding, {0});
  const sx::Id out = b.global_variable(b.type_pointer(spv::StorageClassOutput, t_v4), spv::StorageClassOutput);
  b.decorate(out, spv::DecorationLocation, {0});

  const sx::Id main = b.make_id();
  b.begin_function(main, t_void, b.type_function(t_void));
  const sx::Id p = b.op(spv::OpAccessChain, b.type_pointer(spv::StorageClassUniform, t_v4), {ubo, b.const_int(0)});
  const sx::Id c = b.op(spv::OpLoad, t_v4, {p});
  const sx::Id img = b.op(spv::OpLoad, t_img, {tex});
  const sx::Id size = b.op(spv::OpImageQuerySizeLod, t_v2i, {img, b.const_int(0)});
  const sx::Id sx_ = b.op(spv::OpCompositeExtract, t_i, {size, 0});
  const sx::Id fx = b.op(spv::OpConvertSToF, t_f, {sx_});
  const sx::Id scaled = b.no_contraction(b.op(spv::OpVectorTimesScalar, t_v4, {c, fx}));
  b.op_no_result(spv::OpStore, {out, scaled});
  const sx::Id kill = b.make_id(), done = b.make_id();
  const sx::Id cond = b.op(spv::OpFOrdLessThan, b.type_bool(), {fx, b.const_float(1.0f)});
  b.selection_merge(done);
  b.branch_conditional(cond, kill, done);
  b.begin_block(kill);
  b.op_no_result(spv::OpDemoteToHelperInvocation, {});
  b.branch(done);
  b.begin_block(done);
  b.return_void();
  b.end_function();
  b.set_entry_point(spv::ExecutionModelFragment, main, "main");
  b.add_execution_mode(main, spv::ExecutionModeOriginUpperLeft);
  b.add_execution_mode(main, spv::ExecutionModeSignedZeroInfNanPreserve, {32});
  std::vector<uint32_t> words = b.finish();
  if (const char* dir = std::getenv("GN_SPIRV_DUMP")) {
    char name[64];
    std::snprintf(name, sizeof(name), "/builder-%x.spv", version);
    if (FILE* f = std::fopen((std::string(dir) + name).c_str(), "wb")) {
      std::fwrite(words.data(), 4, words.size(), f);
      std::fclose(f);
    }
  }
  return words;
}

// Walks the instructions after the 5-word header.
struct Scan {
  std::vector<uint32_t> capabilities;
  std::vector<std::string> extensions;
  size_t entry_interface = 0;  // ids after the entry point's name
};
Scan Read(const std::vector<uint32_t>& w) {
  Scan s;
  for (size_t i = 5; i < w.size();) {
    const uint32_t count = w[i] >> 16, op = w[i] & 0xFFFF;
    if (count == 0) break;
    if (op == spv::OpCapability) s.capabilities.push_back(w[i + 1]);
    if (op == spv::OpExtension) s.extensions.emplace_back(reinterpret_cast<const char*>(&w[i + 1]));
    if (op == spv::OpEntryPoint) {
      const char* name = reinterpret_cast<const char*>(&w[i + 3]);
      const size_t name_words = std::string(name).size() / 4 + 1;
      s.entry_interface = count - 3 - name_words;
    }
    i += count;
  }
  return s;
}
bool HasCap(const Scan& s, spv::Capability c) {
  for (uint32_t x : s.capabilities) if (x == uint32_t(c)) return true;
  return false;
}
bool HasExt(const Scan& s, const std::string& e) {
  for (const auto& x : s.extensions) if (x == e) return true;
  return false;
}

}  // namespace

TEST_CASE("builder: SPIR-V 1.6 - demote and float controls are core, the interface lists every global",
          "[spirv_xlat][builder]") {
  const auto w = Build(0x00010600);
  REQUIRE(w.size() > 5);
  CHECK(w[0] == spv::MagicNumber);
  CHECK(w[1] == 0x00010600u);
  const Scan s = Read(w);
  CHECK(HasCap(s, spv::CapabilityDemoteToHelperInvocation));
  CHECK(HasCap(s, spv::CapabilitySignedZeroInfNanPreserve));
  CHECK(HasCap(s, spv::CapabilityImageQuery));
  CHECK(s.extensions.empty());
  CHECK(s.entry_interface == 3);  // uniform block, texture, output
}

TEST_CASE("builder: SPIR-V 1.5 - demote needs its extension, float controls are core", "[spirv_xlat][builder]") {
  const Scan s = Read(Build(0x00010500));
  CHECK(HasExt(s, "SPV_EXT_demote_to_helper_invocation"));
  CHECK_FALSE(HasExt(s, "SPV_KHR_float_controls"));
  CHECK(s.entry_interface == 3);
}

TEST_CASE("builder: SPIR-V 1.3 (Vulkan 1.1) - both extensions, the interface lists only inputs and outputs",
          "[spirv_xlat][builder]") {
  const Scan s = Read(Build(0x00010300));
  CHECK(HasExt(s, "SPV_EXT_demote_to_helper_invocation"));
  CHECK(HasExt(s, "SPV_KHR_float_controls"));
  CHECK(HasCap(s, spv::CapabilityImageQuery));
  CHECK(s.entry_interface == 1);  // the output only
}

TEST_CASE("builder: types and constants are shared, a 1D image adds Sampled1D", "[spirv_xlat][builder]") {
  sx::ModuleBuilder b(0x00010500);
  CHECK(b.type_float() == b.type_float());
  CHECK(b.const_float(1.0f) == b.const_float(1.0f));
  CHECK(b.const_float(0.0f) != b.const_float(-0.0f));
  CHECK(b.type_image(spv::Dim2D, false) == b.type_image(spv::Dim2D, false));
  CHECK(b.type_image(spv::Dim2D, false) != b.type_image(spv::Dim2D, true));
  b.type_image(spv::Dim1D, false);
  const auto w = b.finish();
  CHECK(HasCap(Read(w), spv::CapabilitySampled1D));
}
