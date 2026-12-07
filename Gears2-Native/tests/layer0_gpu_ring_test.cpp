// Unit tests for xenos/gpu_ring.h (our graphics system's scratch register write-back). Game-free. Our code (MIT).
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstring>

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
