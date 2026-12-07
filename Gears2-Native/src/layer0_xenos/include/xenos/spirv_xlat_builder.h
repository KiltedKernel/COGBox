#pragma once
// Layer 0 (game-free): a small SPIR-V module builder for the SPIR-V shader translator (spirv_xlat). It hands out
// result ids, deduplicates types and constants, keeps the module's sections apart while a shader is being emitted (so a
// type, a decoration or an output variable can be added at any time) and puts them in the order the SPIR-V
// specification requires when the module is finished. It also adds, by itself, the capabilities and extensions the
// instructions it writes need, chosen for the module's SPIR-V version (1.0 - 1.6), so a module for an older Vulkan
// driver (Android: Vulkan 1.1 = SPIR-V 1.3) stays valid. Nothing here knows about Xenos.
// Our own code (MIT), first written for the UR renderer; opcode and enum numbers come from Khronos SPIRV-Headers (MIT,
// include/spirv/unified1, licence beside it).
#include <cstdint>
#include <initializer_list>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "spirv/unified1/GLSL.std.450.h"
#include "spirv/unified1/spirv.hpp"

namespace xenos::spirv_xlat {

using Id = uint32_t;

class ModuleBuilder {
 public:
  // version: the SPIR-V version word, 0x00010500 = SPIR-V 1.5.
  explicit ModuleBuilder(uint32_t version = 0x00010500);

  uint32_t version() const { return version_; }
  Id make_id() { return next_id_++; }

  // --- Module level --------------------------------------------------------------------------------------------
  void add_capability(spv::Capability capability);           // each one once
  void add_extension(const std::string& name);               // each one once
  // Version-aware feature use: the capability, plus the extension that carries it before the version made it core.
  //   demote to helper: core 1.6, SPV_EXT_demote_to_helper_invocation before;
  //   float controls (denorm / signed zero-inf-nan / rounding modes): core 1.4, SPV_KHR_float_controls before.
  void use_demote_to_helper();
  void use_float_controls(spv::Capability capability);
  Id glsl450();                                               // the GLSL.std.450 import, made on first use
  // The one entry point. From SPIR-V 1.4 on its interface lists every global variable; before 1.4 only the Input and
  // Output ones (listing others is invalid there).
  void set_entry_point(spv::ExecutionModel model, Id function, const std::string& name);
  // Float-control modes (DenormFlushToZero, SignedZeroInfNanPreserve, RoundingModeRTE / RTZ) add their capability and,
  // before 1.4, the extension.
  void add_execution_mode(Id function, spv::ExecutionMode mode, std::initializer_list<uint32_t> literals = {});
  void set_name(Id id, const std::string& name);
  void decorate(Id id, spv::Decoration decoration, std::initializer_list<uint32_t> literals = {});
  void decorate_member(Id struct_type, uint32_t member, spv::Decoration decoration,
                       std::initializer_list<uint32_t> literals = {});
  // The result must be computed exactly as written (no fused multiply-add): decorates it NoContraction and returns it.
  Id no_contraction(Id id) {
    decorate(id, spv::DecorationNoContraction);
    return id;
  }

  // --- Types (the same type asked twice gives the same id) ----------------------------------------------------
  Id type_void();
  Id type_bool();
  Id type_int(bool is_signed);  // 32-bit
  Id type_float();              // 32-bit
  Id type_vector(Id component, uint32_t count);
  Id type_array(Id element, uint32_t length);
  Id type_struct(const std::vector<Id>& members);  // always a new type (structs carry their own decorations)
  Id type_pointer(spv::StorageClass storage, Id pointee);
  Id type_function(Id return_type, const std::vector<Id>& parameters = {});
  Id type_runtime_array(Id element);  // always a new type (carries its own ArrayStride)
  // A sampled image type, format unknown. sampled_type: float or int / uint; depth: 0 no, 1 yes, 2 unknown;
  // ms: multisampled; sampled: 1 with a sampler, 2 storage. Dim1D / Buffer / Cube / multisampled add their capability.
  Id type_image(spv::Dim dim, bool arrayed, Id sampled_type = 0, uint32_t depth = 0, bool ms = false,
                uint32_t sampled = 1);
  Id type_sampler();
  Id type_sampled_image(Id image_type);

  // --- Constants (deduplicated) -----------------------------------------------------------------------------
  Id const_bool(bool value);
  Id const_int(int32_t value);
  Id const_uint(uint32_t value);
  Id const_float(float value);              // by bit pattern, so -0.0 and +0.0 are different constants
  Id const_float_bits(uint32_t bits);
  Id const_composite(Id type, const std::vector<Id>& parts);
  Id const_null(Id type);

  // --- Variables -------------------------------------------------------------------------------------------
  // A module-scope variable (Input, Output, Uniform, Private ...). pointer_type must point to storage.
  Id global_variable(Id pointer_type, spv::StorageClass storage, Id initializer = 0);
  // A Function variable of the open function; it goes to the start of the function's first block.
  Id local_variable(Id pointer_type, Id initializer = 0);

  // --- Functions and blocks --------------------------------------------------------------------------------
  // Opens a function and its first block. Instructions then go to that block until it is ended.
  void begin_function(Id function, Id return_type, Id function_type);
  void end_function();  // the last block must have been ended (return / branch)
  // The "prologue": instructions placed at the start of the first block, after the local variables, whatever
  // block is open now. Used to set up state (zero registers, initial output values) for things created lazily.
  // Only constants, global and local variables may be used there.
  void store_in_prologue(Id pointer, Id value);
  // Sends op() / op_no_result() to the prologue until end_prologue(), for set-up that needs a load (an input).
  void begin_prologue() { to_prologue_ = true; }
  void end_prologue() { to_prologue_ = false; }

  bool block_open() const { return block_open_; }
  Id current_block() const { return current_label_; }
  void begin_block(Id label);  // no block may be open
  void branch(Id target);
  void branch_conditional(Id condition, Id true_label, Id false_label);
  void selection_merge(Id merge_label);
  void loop_merge(Id merge_label, Id continue_label);
  // OpSwitch on a 32-bit int: (literal, label) pairs. Ends the block.
  void switch_(Id selector, Id default_label, const std::vector<std::pair<uint32_t, Id>>& cases);
  // A new block when none is open (after a branch, code that follows is unreachable but must still sit in a
  // block - as Edge's EnsureBuildPointAvailable).
  void ensure_block();
  void return_void();
  void kill();  // OpKill: ends the block (fragment shaders without demote)
  // OpTerminateInvocation (core in SPIR-V 1.6; SPV_KHR_terminate_invocation before): ends the block.
  void terminate_invocation();

  // An instruction with a result id in the open block. Operands are raw words: ids or literals.
  Id op(spv::Op opcode, Id result_type, std::initializer_list<uint32_t> operands);
  Id op(spv::Op opcode, Id result_type, const std::vector<uint32_t>& operands);
  // An instruction without a result (OpStore, OpDemoteToHelperInvocation ...).
  void op_no_result(spv::Op opcode, std::initializer_list<uint32_t> operands);
  void op_no_result(spv::Op opcode, const std::vector<uint32_t>& operands);
  // A GLSL.std.450 extended instruction.
  Id glsl(GLSLstd450 instruction, Id result_type, std::initializer_list<Id> operands);

  // The whole module. The builder can't be used afterwards.
  std::vector<uint32_t> finish();

  static void append_string(std::vector<uint32_t>& words, const std::string& text);

 private:
  using Words = std::vector<uint32_t>;
  static void put(Words& out, spv::Op opcode, std::initializer_list<uint32_t> operands);
  static void put(Words& out, spv::Op opcode, const std::vector<uint32_t>& operands);
  Id dedup(std::map<Words, Id>& table, spv::Op opcode, Words key_operands, bool has_type, Id type = 0);
  Words& block_words();

  uint32_t version_;
  Id next_id_ = 1;
  std::set<uint32_t> capability_set_;
  std::vector<uint32_t> capability_order_;
  std::vector<std::string> extensions_;
  Id glsl450_ = 0;
  Words entry_points_, execution_modes_, names_, annotations_;
  Words types_constants_globals_;  // one section: SPIR-V allows these interleaved, in order of definition
  std::map<Words, Id> types_, constants_;
  std::vector<Id> global_variables_;
  std::vector<Id> interface_variables_;  // Input / Output only (the interface before SPIR-V 1.4)
  void capability_for(spv::Op opcode);   // capabilities instructions need without being asked (ImageQuery ...)
  Id entry_function_ = 0;
  spv::ExecutionModel entry_model_ = spv::ExecutionModelVertex;
  std::string entry_name_;
  bool has_entry_ = false;
  // The open function.
  Words function_header_, function_locals_, function_prologue_, function_body_;
  Words functions_;  // finished functions
  bool in_function_ = false;
  bool block_open_ = false;
  bool to_prologue_ = false;
  Id current_label_ = 0;
};

}  // namespace xenos::spirv_xlat
