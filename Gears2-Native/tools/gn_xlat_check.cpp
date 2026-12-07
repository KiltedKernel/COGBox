// gn_xlat_check <shader_dir> [out_spv_dir]: runs every shader of a corpus through the SPIR-V translator (spirv_xlat)
// and reports what it made and what it refused, by reason. Input files are named vs_*.bin / ps_*.bin and hold the
// microcode as the GPU reads it (big-endian dwords; the UR recordings' xtr_shaders writes them). With an output
// directory, each module is written there as <name>.spv for spirv-val. Standard library + layer0 only. Game data stays
// out of git: the corpus and the modules are local files. Our code (MIT).
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "xenos/spirv_xlat.h"
#include "xenos/ucode.h"

namespace fs = std::filesystem;

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: gn_xlat_check <shader_dir> [out_spv_dir]\n");
    return 2;
  }
  const fs::path in = argv[1];
  const fs::path out = argc > 2 ? fs::path(argv[2]) : fs::path();
  if (!out.empty()) fs::create_directories(out);
  std::map<std::string, uint32_t> refused;
  uint32_t total = 0, made = 0, vs = 0, ps = 0, vs_made = 0, ps_made = 0;
  std::vector<fs::path> files;
  for (const auto& e : fs::directory_iterator(in))
    if (e.path().extension() == ".bin") files.push_back(e.path());
  std::sort(files.begin(), files.end());
  for (const auto& path : files) {
    const std::string name = path.stem().string();
    const bool vertex = name.rfind("vs_", 0) == 0;
    if (!vertex && name.rfind("ps_", 0) != 0) continue;
    std::ifstream f(path, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::vector<uint32_t> dw(bytes.size() / 4);
    for (size_t i = 0; i < dw.size(); ++i)
      dw[i] = uint32_t(bytes[4 * i]) << 24 | uint32_t(bytes[4 * i + 1]) << 16 | uint32_t(bytes[4 * i + 2]) << 8 | bytes[4 * i + 3];
    const xenos::ucode::Program prog = xenos::ucode::Decode(dw.data(), dw.size(), vertex);
    xenos::spirv_xlat::Options o;
    o.vertex_index_clamp = true;
    o.vs_round_toward_zero = true;
    // GN_XLAT_VARIANT: 1 = texture sign-by-swizzle + num_format + no demote + hardware RTZ; with GN_XLAT_SPIRV=0x10300 /
    // 0x10600 the module version.
    if (const char* v = std::getenv("GN_XLAT_VARIANT"); v && *v == '1') {
      o.tex_sign_by_swizzle = true;
      o.tex_num_format = true;
      o.demote_to_helper = false;
      o.rounding_mode_rtz = true;
      o.canary_r21 = false;
    }
    if (const char* v = std::getenv("GN_XLAT_SPIRV")) o.spirv_version = uint32_t(std::strtoul(v, nullptr, 0));
    const auto r = xenos::spirv_xlat::Translate(prog, o);
    ++total;
    (vertex ? vs : ps)++;
    if (r.ok) {
      ++made;
      (vertex ? vs_made : ps_made)++;
      if (!out.empty()) {
        std::ofstream o2(out / (name + ".spv"), std::ios::binary);
        o2.write(reinterpret_cast<const char*>(r.words.data()), std::streamsize(r.words.size() * 4));
      }
    } else {
      ++refused[r.refused];
    }
  }
  std::printf("shaders %u: translated %u (vs %u/%u, ps %u/%u)\n", total, made, vs_made, vs, ps_made, ps);
  for (const auto& [why, n] : refused) std::printf("  refused %4u  %s\n", n, why.c_str());
  return 0;
}
