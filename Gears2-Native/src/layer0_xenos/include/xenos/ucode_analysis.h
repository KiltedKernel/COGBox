// Layer 0 (game-free): what a decoded Xenos shader uses and writes, worked out once from a ucode::Program so every
// translator reads the same facts (the HLSL / DXBC paths and the SPIR-V translator, spirv_xlat). The list of facts is
// the one Xenia Edge's translator reads from its shader analysis (src/xenia/gpu/shader.h, BSD-3-Clause; facts only):
// register bounds and relative addressing, the interpolators / colour targets / depth / point size written, kills,
// the constants used, memory export, and the fetch slots used. This file and ucode_analysis.cpp are our own code (MIT).
#pragma once
#include <bitset>
#include <cstdint>

#include "xenos/ucode.h"

namespace xenos::ucode {

struct Analysis {
  // General purpose registers: one past the highest index any absolute operand, result or fetch names; and whether
  // any register access is relative (a0 / aL), in which case a translator must keep all 128 in an indexable array.
  uint32_t register_static_bound = 0;
  bool uses_register_dynamic_addressing = false;

  // Float constants read with absolute addressing (bit per c#), and whether any read is relative (then every constant
  // may be read). Bool constants (bit per b#: conditional execs, calls, jumps) and loop constants (bit per i#) used.
  std::bitset<256> float_constants_read;
  bool uses_float_constants_dynamic = false;
  std::bitset<256> bool_constants_used;
  uint32_t loop_constants_used = 0;

  // Vertex shaders: interpolators written (bit per o#, relative writes set all 16); whether the position is written;
  // the point size / edge flag / kill vertex export components written (bits 0-3 of oPts).
  // Pixel shaders: colour targets written (bit per oC#), depth written, pixels killed (kill* ops).
  uint32_t interpolators_written = 0;
  bool writes_position = false;
  uint32_t point_size_edge_flag_kill_vertex_written = 0;
  uint32_t color_targets_written = 0;
  bool writes_depth = false;
  bool kills_pixels = false;

  // Memory export: eA (the export address) written, and the eM# data registers written (bit per eM0-eM4).
  bool memexport_address_written = false;
  uint32_t memexport_data_written = 0;

  // Fetch slots: vertex fetch constants used (0-95) and texture fetch constants used (0-31), with the dimensions each
  // texture slot is sampled as (bit per FetchDimension), and whether any texture fetch overrides a filter of its fetch
  // constant in the instruction.
  std::bitset<96> vertex_fetch_constants_used;
  uint32_t texture_fetch_constants_used = 0;
  uint8_t texture_dimensions[32] = {};
  bool texture_filter_overrides = false;

  // Control flow: subroutine calls present; the number of control flow pairs (instructions / 2, rounded up); whether
  // any predicate is set or read (setp* / predicated execs and instructions); loops present.
  bool uses_subroutine_calls = false;
  uint32_t cf_pair_count = 0;
  bool uses_predicates = false;
  bool uses_loops = false;
};

Analysis Analyze(const Program& program);

}  // namespace xenos::ucode
