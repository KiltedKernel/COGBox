// Layer 0 (game-free): small pieces of our graphics system (gpu_system.cpp) kept apart so they can be unit tested -
// the scratch register write-back. Our code (MIT).
#pragma once

#include <bit>
#include <cstdint>
#include <cstring>

#include "xenos/colour_formats.h"  // EndianSwap32, Endian128

namespace xenos::gpu_ring {

// A scratch register's write-back (SCRATCH_REG0-7 enabled in SCRATCH_UMSK bits 0-7): where it goes and the 32-bit
// value to store there as host bytes (memcpy). `honour_order` (--gow2_gpu_scratch_byte_order): SCRATCH_ADDR's low 5
// bits are ignored and SCRATCH_UMSK bits 16-17 give the byte order (Xenos endian codes: none, 8in16, 8in32, 16in32),
// as Xenia Edge 6b7590b4. Off: 0.7.3.1 - SCRATCH_ADDR as written and always big-endian (the same as code 2, 8in32).
struct ScratchStore {
  uint32_t address = 0;
  uint32_t host_value = 0;
};
constexpr uint32_t ScratchByteOrder(uint32_t umsk) { return (umsk >> 16) & 3u; }
constexpr ScratchStore ScratchWriteBack(uint32_t scratch_addr, uint32_t umsk, uint32_t n, uint32_t value,
                                        bool honour_order) {
  if (!honour_order) return {scratch_addr + n * 4u, std::byteswap(value)};
  return {(scratch_addr & ~31u) + n * 4u, colour::EndianSwap32(value, colour::Endian128(ScratchByteOrder(umsk)))};
}

}  // namespace xenos::gpu_ring
