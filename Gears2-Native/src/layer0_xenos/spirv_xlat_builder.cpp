// Layer 0: see include/xenos/spirv_xlat_builder.h. Our own code (MIT).
#include "xenos/spirv_xlat_builder.h"

#include <cstring>

namespace xenos::spirv_xlat {

ModuleBuilder::ModuleBuilder(uint32_t version) : version_(version) {}

// One instruction: the first word holds the word count (high half) and the opcode (low half).
void ModuleBuilder::put(Words& out, spv::Op opcode, std::initializer_list<uint32_t> operands) {
  out.push_back(uint32_t(operands.size() + 1) << 16 | uint32_t(opcode));
  out.insert(out.end(), operands.begin(), operands.end());
}

void ModuleBuilder::put(Words& out, spv::Op opcode, const std::vector<uint32_t>& operands) {
  out.push_back(uint32_t(operands.size() + 1) << 16 | uint32_t(opcode));
  out.insert(out.end(), operands.begin(), operands.end());
}

// Strings are UTF-8, nul-terminated, packed little-end first into words.
void ModuleBuilder::append_string(std::vector<uint32_t>& words, const std::string& text) {
  const size_t count = text.size() / 4 + 1;  // always room for the terminating nul
  const size_t start = words.size();
  words.resize(start + count, 0);
  for (size_t i = 0; i < text.size(); ++i) words[start + i / 4] |= uint32_t(uint8_t(text[i])) << (8 * (i % 4));
}

void ModuleBuilder::add_capability(spv::Capability capability) {
  if (capability_set_.insert(uint32_t(capability)).second) capability_order_.push_back(uint32_t(capability));
}

void ModuleBuilder::add_extension(const std::string& name) {
  for (const auto& e : extensions_)
    if (e == name) return;
  extensions_.push_back(name);
}

void ModuleBuilder::use_demote_to_helper() {
  add_capability(spv::CapabilityDemoteToHelperInvocation);
  if (version_ < 0x00010600) add_extension("SPV_EXT_demote_to_helper_invocation");
}

void ModuleBuilder::use_float_controls(spv::Capability capability) {
  add_capability(capability);
  if (version_ < 0x00010400) add_extension("SPV_KHR_float_controls");
}

// Capabilities that instructions imply. Image queries need ImageQuery; fine / coarse derivatives DerivativeControl.
void ModuleBuilder::capability_for(spv::Op opcode) {
  switch (opcode) {
    case spv::OpImageQuerySizeLod: case spv::OpImageQuerySize: case spv::OpImageQueryLod:
    case spv::OpImageQueryLevels: case spv::OpImageQuerySamples:
      add_capability(spv::CapabilityImageQuery);
      break;
    case spv::OpDPdxFine: case spv::OpDPdyFine: case spv::OpFwidthFine:
    case spv::OpDPdxCoarse: case spv::OpDPdyCoarse: case spv::OpFwidthCoarse:
      add_capability(spv::CapabilityDerivativeControl);
      break;
    case spv::OpDemoteToHelperInvocation: case spv::OpIsHelperInvocationEXT:
      use_demote_to_helper();
      break;
    default: break;
  }
}

Id ModuleBuilder::glsl450() {
  if (!glsl450_) glsl450_ = make_id();
  return glsl450_;
}

void ModuleBuilder::set_entry_point(spv::ExecutionModel model, Id function, const std::string& name) {
  entry_model_ = model;
  entry_function_ = function;
  entry_name_ = name;
  has_entry_ = true;
}

void ModuleBuilder::add_execution_mode(Id function, spv::ExecutionMode mode, std::initializer_list<uint32_t> literals) {
  switch (mode) {
    case spv::ExecutionModeDenormFlushToZero: use_float_controls(spv::CapabilityDenormFlushToZero); break;
    case spv::ExecutionModeDenormPreserve: use_float_controls(spv::CapabilityDenormPreserve); break;
    case spv::ExecutionModeSignedZeroInfNanPreserve: use_float_controls(spv::CapabilitySignedZeroInfNanPreserve); break;
    case spv::ExecutionModeRoundingModeRTE: use_float_controls(spv::CapabilityRoundingModeRTE); break;
    case spv::ExecutionModeRoundingModeRTZ: use_float_controls(spv::CapabilityRoundingModeRTZ); break;
    default: break;
  }
  Words operands{function, uint32_t(mode)};
  operands.insert(operands.end(), literals.begin(), literals.end());
  put(execution_modes_, spv::OpExecutionMode, operands);
}

void ModuleBuilder::set_name(Id id, const std::string& name) {
  Words operands{id};
  append_string(operands, name);
  put(names_, spv::OpName, operands);
}

void ModuleBuilder::decorate(Id id, spv::Decoration decoration, std::initializer_list<uint32_t> literals) {
  Words operands{id, uint32_t(decoration)};
  operands.insert(operands.end(), literals.begin(), literals.end());
  put(annotations_, spv::OpDecorate, operands);
}

void ModuleBuilder::decorate_member(Id struct_type, uint32_t member, spv::Decoration decoration,
                                    std::initializer_list<uint32_t> literals) {
  Words operands{struct_type, member, uint32_t(decoration)};
  operands.insert(operands.end(), literals.begin(), literals.end());
  put(annotations_, spv::OpMemberDecorate, operands);
}

// Looks a type or constant up by its opcode and operands; makes it when new.
Id ModuleBuilder::dedup(std::map<Words, Id>& table, spv::Op opcode, Words key_operands, bool has_type, Id type) {
  // Element-wise appends (not vector::insert, which GCC 13 -Warray-bounds misreads here).
  Words key;
  key.reserve(key_operands.size() + 2);
  key.push_back(uint32_t(opcode));
  key.push_back(type);
  for (uint32_t w : key_operands) key.push_back(w);
  auto it = table.find(key);
  if (it != table.end()) return it->second;
  const Id id = make_id();
  Words operands;
  operands.reserve(key_operands.size() + 2);
  if (has_type) operands.push_back(type);
  operands.push_back(id);
  for (uint32_t w : key_operands) operands.push_back(w);
  put(types_constants_globals_, opcode, operands);
  table.emplace(std::move(key), id);
  return id;
}

Id ModuleBuilder::type_void() { return dedup(types_, spv::OpTypeVoid, {}, false); }
Id ModuleBuilder::type_bool() { return dedup(types_, spv::OpTypeBool, {}, false); }
Id ModuleBuilder::type_int(bool is_signed) { return dedup(types_, spv::OpTypeInt, {32, is_signed ? 1u : 0u}, false); }
Id ModuleBuilder::type_float() { return dedup(types_, spv::OpTypeFloat, {32}, false); }
Id ModuleBuilder::type_vector(Id component, uint32_t count) {
  return dedup(types_, spv::OpTypeVector, {component, count}, false);
}
Id ModuleBuilder::type_array(Id element, uint32_t length) {
  const Id length_id = const_uint(length);
  return dedup(types_, spv::OpTypeArray, {element, length_id}, false);
}
Id ModuleBuilder::type_runtime_array(Id element) {
  const Id id = make_id();
  put(types_constants_globals_, spv::OpTypeRuntimeArray, {id, element});
  return id;
}
Id ModuleBuilder::type_image(spv::Dim dim, bool arrayed, Id sampled_type, uint32_t depth, bool ms, uint32_t sampled) {
  if (!sampled_type) sampled_type = type_float();
  if (dim == spv::Dim1D) add_capability(sampled == 1 ? spv::CapabilitySampled1D : spv::CapabilityImage1D);
  if (dim == spv::DimBuffer) add_capability(sampled == 1 ? spv::CapabilitySampledBuffer : spv::CapabilityImageBuffer);
  if (dim == spv::DimCube && arrayed) add_capability(spv::CapabilitySampledCubeArray);
  if (ms && arrayed && sampled == 2) add_capability(spv::CapabilityImageMSArray);
  return dedup(types_, spv::OpTypeImage,
               {sampled_type, uint32_t(dim), depth, arrayed ? 1u : 0u, ms ? 1u : 0u, sampled,
                uint32_t(spv::ImageFormatUnknown)},
               false);
}
Id ModuleBuilder::type_sampler() { return dedup(types_, spv::OpTypeSampler, {}, false); }
Id ModuleBuilder::type_sampled_image(Id image_type) {
  return dedup(types_, spv::OpTypeSampledImage, {image_type}, false);
}
Id ModuleBuilder::type_struct(const std::vector<Id>& members) {
  const Id id = make_id();
  Words operands{id};
  operands.insert(operands.end(), members.begin(), members.end());
  put(types_constants_globals_, spv::OpTypeStruct, operands);
  return id;
}
Id ModuleBuilder::type_pointer(spv::StorageClass storage, Id pointee) {
  return dedup(types_, spv::OpTypePointer, {uint32_t(storage), pointee}, false);
}
Id ModuleBuilder::type_function(Id return_type, const std::vector<Id>& parameters) {
  Words operands{return_type};
  operands.insert(operands.end(), parameters.begin(), parameters.end());
  return dedup(types_, spv::OpTypeFunction, operands, false);
}

Id ModuleBuilder::const_bool(bool value) {
  return dedup(constants_, value ? spv::OpConstantTrue : spv::OpConstantFalse, {}, true, type_bool());
}
Id ModuleBuilder::const_int(int32_t value) {
  return dedup(constants_, spv::OpConstant, {uint32_t(value)}, true, type_int(true));
}
Id ModuleBuilder::const_uint(uint32_t value) {
  return dedup(constants_, spv::OpConstant, {value}, true, type_int(false));
}
Id ModuleBuilder::const_float(float value) {
  uint32_t bits;
  std::memcpy(&bits, &value, 4);
  return const_float_bits(bits);
}
Id ModuleBuilder::const_float_bits(uint32_t bits) {
  return dedup(constants_, spv::OpConstant, {bits}, true, type_float());
}
Id ModuleBuilder::const_composite(Id type, const std::vector<Id>& parts) {
  return dedup(constants_, spv::OpConstantComposite, parts, true, type);
}
Id ModuleBuilder::const_null(Id type) { return dedup(constants_, spv::OpConstantNull, {}, true, type); }

Id ModuleBuilder::global_variable(Id pointer_type, spv::StorageClass storage, Id initializer) {
  const Id id = make_id();
  if (initializer)
    put(types_constants_globals_, spv::OpVariable, {pointer_type, id, uint32_t(storage), initializer});
  else
    put(types_constants_globals_, spv::OpVariable, {pointer_type, id, uint32_t(storage)});
  global_variables_.push_back(id);
  if (storage == spv::StorageClassInput || storage == spv::StorageClassOutput) interface_variables_.push_back(id);
  return id;
}

Id ModuleBuilder::local_variable(Id pointer_type, Id initializer) {
  const Id id = make_id();
  if (initializer)
    put(function_locals_, spv::OpVariable, {pointer_type, id, uint32_t(spv::StorageClassFunction), initializer});
  else
    put(function_locals_, spv::OpVariable, {pointer_type, id, uint32_t(spv::StorageClassFunction)});
  return id;
}

void ModuleBuilder::begin_function(Id function, Id return_type, Id function_type) {
  function_header_.clear();
  function_locals_.clear();
  function_prologue_.clear();
  function_body_.clear();
  put(function_header_, spv::OpFunction, {return_type, function, uint32_t(spv::FunctionControlMaskNone), function_type});
  current_label_ = make_id();
  put(function_header_, spv::OpLabel, {current_label_});
  in_function_ = true;
  block_open_ = true;
}

void ModuleBuilder::end_function() {
  // Layout: OpFunction, first OpLabel, its OpVariables, the prologue, then the body (the rest of the first block
  // and every later block).
  functions_.insert(functions_.end(), function_header_.begin(), function_header_.end());
  functions_.insert(functions_.end(), function_locals_.begin(), function_locals_.end());
  functions_.insert(functions_.end(), function_prologue_.begin(), function_prologue_.end());
  functions_.insert(functions_.end(), function_body_.begin(), function_body_.end());
  put(functions_, spv::OpFunctionEnd, {});
  in_function_ = false;
}

void ModuleBuilder::store_in_prologue(Id pointer, Id value) { put(function_prologue_, spv::OpStore, {pointer, value}); }

ModuleBuilder::Words& ModuleBuilder::block_words() { return to_prologue_ ? function_prologue_ : function_body_; }

void ModuleBuilder::begin_block(Id label) {
  put(function_body_, spv::OpLabel, {label});
  current_label_ = label;
  block_open_ = true;
}

void ModuleBuilder::branch(Id target) {
  put(block_words(), spv::OpBranch, {target});
  block_open_ = false;
}

void ModuleBuilder::branch_conditional(Id condition, Id true_label, Id false_label) {
  put(block_words(), spv::OpBranchConditional, {condition, true_label, false_label});
  block_open_ = false;
}

void ModuleBuilder::selection_merge(Id merge_label) {
  put(block_words(), spv::OpSelectionMerge, {merge_label, uint32_t(spv::SelectionControlMaskNone)});
}

void ModuleBuilder::loop_merge(Id merge_label, Id continue_label) {
  put(block_words(), spv::OpLoopMerge, {merge_label, continue_label, uint32_t(spv::LoopControlMaskNone)});
}

void ModuleBuilder::switch_(Id selector, Id default_label, const std::vector<std::pair<uint32_t, Id>>& cases) {
  Words operands{selector, default_label};
  for (const auto& [literal, label] : cases) {
    operands.push_back(literal);
    operands.push_back(label);
  }
  put(block_words(), spv::OpSwitch, operands);
  block_open_ = false;
}

void ModuleBuilder::ensure_block() {
  if (!block_open_) begin_block(make_id());
}

void ModuleBuilder::return_void() {
  put(block_words(), spv::OpReturn, {});
  block_open_ = false;
}

void ModuleBuilder::terminate_invocation() {
  if (version_ < 0x00010600) add_extension("SPV_KHR_terminate_invocation");
  put(block_words(), spv::OpTerminateInvocation, {});
  block_open_ = false;
}

void ModuleBuilder::kill() {
  put(block_words(), spv::OpKill, {});
  block_open_ = false;
}

Id ModuleBuilder::op(spv::Op opcode, Id result_type, std::initializer_list<uint32_t> operands) {
  return op(opcode, result_type, std::vector<uint32_t>(operands));
}

Id ModuleBuilder::op(spv::Op opcode, Id result_type, const std::vector<uint32_t>& operands) {
  capability_for(opcode);
  const Id id = make_id();
  Words all{result_type, id};
  all.insert(all.end(), operands.begin(), operands.end());
  put(block_words(), opcode, all);
  return id;
}

void ModuleBuilder::op_no_result(spv::Op opcode, std::initializer_list<uint32_t> operands) {
  capability_for(opcode);
  put(block_words(), opcode, operands);
}

void ModuleBuilder::op_no_result(spv::Op opcode, const std::vector<uint32_t>& operands) {
  capability_for(opcode);
  put(block_words(), opcode, operands);
}

Id ModuleBuilder::glsl(GLSLstd450 instruction, Id result_type, std::initializer_list<Id> operands) {
  std::vector<uint32_t> all{glsl450(), uint32_t(instruction)};
  all.insert(all.end(), operands.begin(), operands.end());
  return op(spv::OpExtInst, result_type, all);
}

std::vector<uint32_t> ModuleBuilder::finish() {
  Words out;
  // Header: magic, version, generator (0 = not registered), id bound, reserved.
  // Generator: Xenia's registered tool id 26 is Xenia's; ours is unregistered (0).
  out.insert(out.end(), {uint32_t(spv::MagicNumber), version_, 0u, 0u, 0u});
  for (uint32_t c : capability_order_) put(out, spv::OpCapability, {c});
  for (const auto& e : extensions_) {
    Words operands;
    append_string(operands, e);
    put(out, spv::OpExtension, operands);
  }
  if (glsl450_) {
    Words operands{glsl450_};
    append_string(operands, "GLSL.std.450");
    put(out, spv::OpExtInstImport, operands);
  }
  put(out, spv::OpMemoryModel, {uint32_t(spv::AddressingModelLogical), uint32_t(spv::MemoryModelGLSL450)});
  if (has_entry_) {
    Words operands{uint32_t(entry_model_), entry_function_};
    append_string(operands, entry_name_);
    const std::vector<Id>& listed = version_ >= 0x00010400 ? global_variables_ : interface_variables_;
    operands.insert(operands.end(), listed.begin(), listed.end());
    put(out, spv::OpEntryPoint, operands);
  }
  out.insert(out.end(), execution_modes_.begin(), execution_modes_.end());
  out.insert(out.end(), names_.begin(), names_.end());
  out.insert(out.end(), annotations_.begin(), annotations_.end());
  out.insert(out.end(), types_constants_globals_.begin(), types_constants_globals_.end());
  out.insert(out.end(), functions_.begin(), functions_.end());
  out[3] = next_id_;  // the bound: every id is below it
  return out;
}

}  // namespace xenos::spirv_xlat
