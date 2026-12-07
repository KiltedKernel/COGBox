// Layer 0 (game-free): small pieces of our graphics system (gpu_system.cpp) kept apart so they can be unit tested -
// the primary ring's read pointer across a ring reinitialisation, and the scratch register write-back. Our code (MIT).
#pragma once

#include <bit>
#include <cstdint>
#include <cstring>
#include <mutex>

#include "xenos/colour_formats.h"  // EndianSwap32, Endian128

namespace xenos::gpu_ring {

// The primary ring's position, shared by the title's thread (InitializeRingBuffer) and the ring worker. The worker
// takes a snapshot, runs [read, write) without the lock, then moves the read pointer with Advance. A reinitialisation
// in between bumps the generation, so the worker's late Advance is dropped instead of writing the old ring's write
// pointer over the new ring's 0 (the race Xenia's CommandProcessor has, where the worker stores read_ptr_index_
// unconditionally after a range).
//
// What stays racy (as in Xenia): a worker part-way through a range of the OLD ring keeps reading it while the title
// clears the new one; if the title puts the new ring over the old memory, that range can see the zeroes. Titles set
// the ring up while their GPU is idle, so this only matters for a reinitialisation under load.
class RingPointers {
 public:
  struct Snapshot {
    uint64_t generation = 0;
    uint32_t ptr = 0, bytes = 0, read = 0;
  };
  // The title's thread. `host` is the new ring's memory (may be null): it is cleared, as Xenia Edge does, so stale
  // packets of an earlier ring are never run.
  void Reinit(uint8_t* host, uint32_t ptr, uint32_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    ++generation_;
    read_ = 0;
    ptr_ = ptr;
    bytes_ = bytes;
    if (host && bytes) std::memset(host, 0, bytes);
  }
  Snapshot Get() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return {generation_, ptr_, bytes_, read_};
  }
  // The worker, after running a range taken from `from`: false (and nothing changes) if the ring was set up again since.
  bool Advance(const Snapshot& from, uint32_t read) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (from.generation != generation_) return false;
    read_ = read;
    return true;
  }

 private:
  mutable std::mutex mutex_;
  uint64_t generation_ = 0;
  uint32_t ptr_ = 0, bytes_ = 0, read_ = 0;
};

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
