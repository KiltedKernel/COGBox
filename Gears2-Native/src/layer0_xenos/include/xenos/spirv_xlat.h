// Layer 0 (game-free): Xenos shader microcode -> SPIR-V, directly (no HLSL, no DXBC). The translator follows Xenia
// Edge's SPIR-V shader translator (src/xenia/gpu/spirv_shader_translator*.cc, BSD-3-Clause) for its maths, control
// flow and fetch rules - read for facts, the code is our own (MIT). It writes the interface the renderer's Vulkan path
// already builds pipelines for (the same as dxbc_spirv's output, see dxbc_spirv.h), so a module from here and one from
// the DXBC / HLSL paths can be used in the same pipeline layout:
//   set 0 bindings 0-3: b0 system constants (XeSystem), b1 this stage's 256 float constants, b2 bool / loop
//     constants, b3 fetch constants (the renderer's RemapBindings moves a pixel shader's to 4-7);
//   set 1: 2D textures at binding k, cube at 32 + k, 3D at 64 + k (k = fetch constant), guest memory at 96, the
//     vertex upload ring at 97 (storage buffers);
//   set 2: samplers at binding k;
//   vertex outputs / pixel inputs: interpolator n at location n (0-15); colour outputs at 0-3.
// A shader this translator does not handle (yet) is refused with a reason (Result::refused) and the renderer uses
// its other paths for it - see spirv_xlat Options for what is refused.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "xenos/ucode.h"

namespace xenos::spirv_xlat {

// BUMP on any change that alters the words written for the same input (the renderer's SPIR-V store key).
inline constexpr uint32_t kVersion = 1;

struct Options {
  // SPIR-V version of the module: 0x00010300 (Vulkan 1.1), 0x00010500 (1.2), 0x00010600 (1.3).
  uint32_t spirv_version = 0x00010500;
  // Device features (the renderer sets them from the Vulkan device).
  bool demote_to_helper = true;          // kills keep the lane as a helper (else the lane ends: OpTerminateInvocation,
                                         // as dxbc_spirv with --..._discard_terminates; OpKill below SPIR-V 1.6)
  bool float_controls_preserve = true;   // SignedZeroInfNanPreserve 32 (as dxbc_spirv SetFloatControls)
  bool rounding_mode_rtz = false;        // vertex shaders: RoundingModeRTZ 32 (as dxbc_spirv SetVertexRoundTowardZero)
  bool image_view_format_swizzle = true;  // views carry the fetch swizzle (MoltenVK: false -> swizzled in the shader)
  // Rules (from hlsl::HlslOptions; see the options table in the design notes).
  bool precise = true;                   // NoContraction on arithmetic (hlsl spirv_precise)
  bool canary_r21 = true;                // scalar estimates rounded to 21 mantissa bits (patch 0037 / 0046, default on)
  bool vertex_index_clamp = false;       // r0.x = clamp((index + offset) & 0xFFFFFF, min, max) (patch 0028)
  bool vs_round_toward_zero = false;     // vertex shaders: sums and products toward zero (Edge 043a7cb40)
  bool tex_sign_by_swizzle = false;      // texture sign / bias / gamma from the swizzled component (patch 0024)
  bool tex_num_format = false;           // texture num_format scaling, offset-binary decode, Q16 (patch 0040)
  bool no_alpha_test = false;            // pixel shader variant without the alpha test
  bool no_color_outputs = false;         // pixel shader variant without colour outputs
};

struct Result {
  bool ok = false;
  std::string refused;           // when !ok: why (the renderer falls back and counts the reason)
  std::vector<uint32_t> words;   // the SPIR-V module
  bool pixel = false;
  bool writes_depth = false;
  bool uses_shared_memory = false;     // declares guest memory / the upload ring (set 1 bindings 96 / 97)
  uint32_t float_constants = 0;        // 1 + the highest float constant read; 256 when any read is relative
  uint32_t interpolators_written = 0;  // vertex shaders: bit per o#
  // Texture slots declared, by kind (bit per fetch constant), as hlsl::Translation reports them.
  uint32_t texture_slots_2d = 0, texture_slots_3d = 0, texture_slots_cube = 0;
};

Result Translate(const ucode::Program& program, const Options& options);

}  // namespace xenos::spirv_xlat
