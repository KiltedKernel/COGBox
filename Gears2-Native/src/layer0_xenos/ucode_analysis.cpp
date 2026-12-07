// Layer 0: see include/xenos/ucode_analysis.h. Our own code (MIT).
#include "xenos/ucode_analysis.h"

#include <algorithm>

namespace xenos::ucode {
namespace {

constexpr uint32_t kRegisterCount = 128;

void NoteRegister(Analysis& a, uint32_t index, Addressing addressing) {
  if (addressing != Addressing::kAbsolute) {
    a.uses_register_dynamic_addressing = true;
    return;
  }
  a.register_static_bound = std::max(a.register_static_bound, std::min(index + 1, kRegisterCount));
}

void NoteOperand(Analysis& a, const Operand& o) {
  switch (o.source) {
    case Source::kRegister: NoteRegister(a, o.index, o.addressing); break;
    case Source::kConstantFloat:
      if (o.addressing != Addressing::kAbsolute) a.uses_float_constants_dynamic = true;
      else if (o.index < 256) a.float_constants_read.set(o.index);
      break;
    default: break;
  }
}

void NoteResult(Analysis& a, const Result& r, bool vertex) {
  const uint32_t mask = r.write_mask & 0xF;
  // A result whose components are all constants (0 / 1) still writes; a zero write mask writes nothing.
  if (!mask) return;
  switch (r.target) {
    case Target::kRegister: NoteRegister(a, r.index, r.addressing); break;
    case Target::kInterpolator:
      if (r.addressing != Addressing::kAbsolute) a.interpolators_written = 0xFFFF;
      else if (r.index < 16) a.interpolators_written |= 1u << r.index;
      break;
    case Target::kPosition: a.writes_position = true; break;
    case Target::kPointSizeEdgeFlagKillVertex: a.point_size_edge_flag_kill_vertex_written |= mask; break;
    case Target::kExportAddress: a.memexport_address_written = true; break;
    case Target::kExportData: if (r.index < 5) a.memexport_data_written |= 1u << r.index; break;
    case Target::kColor:
      if (r.addressing != Addressing::kAbsolute) a.color_targets_written = 0xF;
      else if (r.index < 4) a.color_targets_written |= 1u << r.index;
      break;
    case Target::kDepth: if (!vertex) a.writes_depth = true; break;
    default: break;
  }
}

bool IsKill(const Alu& alu) {
  switch (alu.vector_opcode) {
    case AluVectorOpcode::kKillEq: case AluVectorOpcode::kKillGt: case AluVectorOpcode::kKillGe:
    case AluVectorOpcode::kKillNe: if (!alu.IsVectorOpDefaultNop()) return true; break;
    default: break;
  }
  switch (alu.scalar_opcode) {
    case AluScalarOpcode::kKillsEq: case AluScalarOpcode::kKillsGt: case AluScalarOpcode::kKillsGe:
    case AluScalarOpcode::kKillsNe: case AluScalarOpcode::kKillsOne: return true;
    default: return false;
  }
}

bool SetsPredicate(const Alu& alu) {
  const auto v = alu.vector_opcode;
  const bool vector = !alu.IsVectorOpDefaultNop() &&
                      (v == AluVectorOpcode::kSetpEqPush || v == AluVectorOpcode::kSetpNePush ||
                       v == AluVectorOpcode::kSetpGtPush || v == AluVectorOpcode::kSetpGePush);
  const uint32_t s = uint32_t(alu.scalar_opcode);
  const bool scalar = s >= uint32_t(AluScalarOpcode::kSetpEq) && s <= uint32_t(AluScalarOpcode::kSetpRstr);
  return vector || scalar;
}

}  // namespace

Analysis Analyze(const Program& program) {
  Analysis a;
  const bool vertex = program.is_vertex_shader;
  uint32_t cf_count = 0;
  for (const ControlFlow& cf : program.control_flow) {
    cf_count = std::max(cf_count, cf.index + 1);
    switch (cf.opcode) {
      case CfOpcode::kCondExec: case CfOpcode::kCondExecEnd:
        a.bool_constants_used.set(cf.bool_constant & 0xFF);
        break;
      case CfOpcode::kCondExecPred: case CfOpcode::kCondExecPredEnd: case CfOpcode::kCondExecPredClean:
      case CfOpcode::kCondExecPredCleanEnd:
        a.uses_predicates = true;
        break;
      case CfOpcode::kLoopStart: case CfOpcode::kLoopEnd:
        a.uses_loops = true;
        a.loop_constants_used |= 1u << (cf.loop_constant & 31);
        if (cf.opcode == CfOpcode::kLoopEnd && cf.predicated_break) a.uses_predicates = true;
        break;
      case CfOpcode::kCondCall: case CfOpcode::kCondJmp:
        if (cf.opcode == CfOpcode::kCondCall) a.uses_subroutine_calls = true;
        if (cf.branch_type == ControlFlow::ExecType::kConditional) a.bool_constants_used.set(cf.bool_constant & 0xFF);
        else if (cf.branch_type == ControlFlow::ExecType::kPredicated) a.uses_predicates = true;
        break;
      case CfOpcode::kReturn: a.uses_subroutine_calls = true; break;
      default: break;
    }
    for (const Instruction& ins : cf.instructions) {
      switch (ins.kind) {
        case Instruction::Kind::kAlu: {
          const Alu& alu = ins.alu;
          if (alu.predicated || SetsPredicate(alu)) a.uses_predicates = true;
          if (!vertex && IsKill(alu)) a.kills_pixels = true;
          for (uint32_t i = 0; i < alu.vector_operand_count && i < 3; ++i) NoteOperand(a, alu.vector_operands[i]);
          for (uint32_t i = 0; i < alu.scalar_operand_count && i < 2; ++i) NoteOperand(a, alu.scalar_operands[i]);
          NoteResult(a, alu.vector_result, vertex);
          NoteResult(a, alu.scalar_result, vertex);
          break;
        }
        case Instruction::Kind::kVertexFetch: {
          const VertexFetch& f = ins.vfetch;
          if (f.predicated) a.uses_predicates = true;
          NoteOperand(a, f.address);
          NoteResult(a, f.result, vertex);
          if (f.fetch_constant < 96) a.vertex_fetch_constants_used.set(f.fetch_constant);
          break;
        }
        case Instruction::Kind::kTextureFetch: {
          const TextureFetch& f = ins.tfetch;
          if (f.predicated) a.uses_predicates = true;
          NoteOperand(a, f.coordinates);
          if (f.has_result) NoteResult(a, f.result, vertex);
          if (f.has_fetch_constant && f.fetch_constant < 32) {
            a.texture_fetch_constants_used |= 1u << f.fetch_constant;
            a.texture_dimensions[f.fetch_constant] |= uint8_t(1u << uint32_t(f.dimension));
          }
          if (f.mag_filter != TextureFilter::kUseFetchConst || f.min_filter != TextureFilter::kUseFetchConst ||
              f.mip_filter != TextureFilter::kUseFetchConst || f.aniso_filter != AnisoFilter::kUseFetchConst ||
              f.vol_mag_filter != TextureFilter::kUseFetchConst || f.vol_min_filter != TextureFilter::kUseFetchConst)
            a.texture_filter_overrides = true;
          break;
        }
      }
    }
  }
  a.cf_pair_count = (cf_count + 1) / 2;
  return a;
}

}  // namespace xenos::ucode
