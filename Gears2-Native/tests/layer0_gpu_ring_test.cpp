// Unit tests for xenos/gpu_ring.h (our graphics system's ring pointers and scratch register write-back). Game-free.
// Our code (MIT).
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#include "xenos/gpu_ring.h"

namespace gr = xenos::gpu_ring;

namespace {
// The four bytes as they land in guest memory (memcpy of the host value, as gpu_system.cpp stores it).
void Bytes(const gr::ScratchStore& s, uint8_t out[4]) { std::memcpy(out, &s.host_value, 4); }
}  // namespace

TEST_CASE("scratch write-back: off keeps 0.7.3.1 (address as written, big-endian)", "[gpu_ring][scratch]") {
  for (uint32_t order = 0; order < 4; ++order) {
    const gr::ScratchStore s = gr::ScratchWriteBack(0x1000'0004u, (order << 16) | 0xFFu, 3, 0x11223344u, false);
    CHECK(s.address == 0x1000'0004u + 12u);
    uint8_t b[4];
    Bytes(s, b);
    CHECK((b[0] == 0x11 && b[1] == 0x22 && b[2] == 0x33 && b[3] == 0x44));
  }
}

TEST_CASE("scratch write-back: on takes SCRATCH_UMSK bits 16-17 and aligns SCRATCH_ADDR", "[gpu_ring][scratch]") {
  const uint32_t v = 0x11223344u;
  struct Case {
    uint32_t order;
    uint8_t b[4];
  };
  const Case cases[] = {
      {0, {0x44, 0x33, 0x22, 0x11}},  // none: the value's own (little-endian host) bytes
      {1, {0x33, 0x44, 0x11, 0x22}},  // 8in16
      {2, {0x11, 0x22, 0x33, 0x44}},  // 8in32: big-endian, as off
      {3, {0x22, 0x11, 0x44, 0x33}},  // 16in32
  };
  for (const Case& c : cases) {
    const gr::ScratchStore s = gr::ScratchWriteBack(0x1000'001Fu, (c.order << 16) | 0x01u, 2, v, true);
    CHECK(s.address == 0x1000'0000u + 8u);
    uint8_t b[4];
    Bytes(s, b);
    CHECK(std::memcmp(b, c.b, 4) == 0);
    CHECK(gr::ScratchByteOrder((c.order << 16) | 0xFFu) == c.order);
  }
  // Code 2 at an aligned address stores exactly what off does.
  const gr::ScratchStore on = gr::ScratchWriteBack(0x2000'0040u, 2u << 16, 5, v, true);
  const gr::ScratchStore off = gr::ScratchWriteBack(0x2000'0040u, 2u << 16, 5, v, false);
  CHECK(on.address == off.address);
  CHECK(on.host_value == off.host_value);
}

TEST_CASE("ring reinit: pointers back to 0 and the new ring cleared", "[gpu_ring][ring]") {
  gr::RingPointers ring;
  std::vector<uint8_t> mem(256, 0xAB);
  ring.Reinit(mem.data(), 0x1000, 128);
  const gr::RingPointers::Snapshot s = ring.Get();
  CHECK(s.ptr == 0x1000);
  CHECK(s.bytes == 128);
  CHECK(s.read == 0);
  for (size_t i = 0; i < mem.size(); ++i) CHECK(mem[i] == (i < 128 ? 0x00 : 0xAB));  // the ring only
  CHECK(ring.Advance(s, 40));
  CHECK(ring.Get().read == 40);
  ring.Reinit(nullptr, 0x2000, 64);  // no memory (not mapped): pointers only
  CHECK(ring.Get().read == 0);
  CHECK(ring.Get().ptr == 0x2000);
}

TEST_CASE("ring reinit: a range that was running cannot move the new ring's read pointer", "[gpu_ring][ring]") {
  gr::RingPointers ring;
  ring.Reinit(nullptr, 0x1000, 1024);
  const gr::RingPointers::Snapshot running = ring.Get();  // the worker took the old ring
  ring.Reinit(nullptr, 0x3000, 1024);                       // the title sets it up again meanwhile
  CHECK_FALSE(ring.Advance(running, 200));                  // the worker's late write of the old write pointer
  CHECK(ring.Get().read == 0);
  CHECK(ring.Get().ptr == 0x3000);
  CHECK(ring.Get().generation == running.generation + 1);
  CHECK(ring.Advance(ring.Get(), 8));
  CHECK(ring.Get().read == 8);
}

TEST_CASE("ring reinit: worker and title threads together", "[gpu_ring][ring]") {
  // A worker advances as fast as it can while the title reinitialises; after the title's last Reinit nothing stale
  // lands, and every Advance that succeeded was against the generation current at the time.
  gr::RingPointers ring;
  ring.Reinit(nullptr, 0x1000, 4096);
  std::atomic<bool> stop{false};
  std::thread worker([&] {
    while (!stop.load()) {
      const gr::RingPointers::Snapshot s = ring.Get();
      ring.Advance(s, (s.read + 4) % 1024 + 4);  // never 0
    }
  });
  for (int i = 0; i < 2000; ++i) ring.Reinit(nullptr, 0x1000 + uint32_t(i) * 0x1000, 4096);
  stop = true;
  worker.join();
  const gr::RingPointers::Snapshot last = ring.Get();
  CHECK(last.ptr == 0x1000 + 1999u * 0x1000);
  CHECK(last.generation == 2001);
  // Read is 0 or the worker's own progress on the last ring, never a value carried over: check by a fresh stale try.
  ring.Reinit(nullptr, 0x9000, 4096);
  CHECK_FALSE(ring.Advance(last, 123));
  CHECK(ring.Get().read == 0);
}
