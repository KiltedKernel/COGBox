// Layer 3 (Gears of War: Judgment): crosshair off, the rest of the HUD on (0.7.4, GitHub #584). Our code (MIT).
//
// The HUD draws the crosshair in GearHUD_Base.DrawWeaponCrosshair: it asks the weapon for its crosshair texture
// (GetCrosshairIcon - the weapon base class and each weapon that has its own crosshair), makes an icon of it and draws
// it with Canvas.DrawIcon, which draws nothing for an icon without a texture. GetCrosshairIcon is called from nowhere
// else (the game's own script, every class). With --gowj_hide_crosshair every script function called GetCrosshairIcon
// answers None, so the crosshair is not drawn. The ammo counter, the active reload bar, health and the rest of the HUD
// are drawn elsewhere and stay.
// It also draws the weapons' extra crosshair parts through DrawAdditionalCrosshair (the shotguns' spread, the mortar's
// arc) and DrawCustomCrosshair (Judgment's own crosshairs); those (void) return at once too. Left on screen: the small
// friendly / interact marks drawn from fixed textures, the mortar's range ticks, and the sniper scope overlay.
//
// How: each function's bytecode starts with `return None` (EX_Return 04, EX_NoObject 2A; `return` + EX_Nothing 0B for
// the void ones), written as one 16-bit store, so a thread running the function at that moment reads either the old
// two bytes or the new ones (a store across a cache line is left for the next round). Found through the SDK's script
// lookup (patch 148, by name, every class), on a worker thread: every 2 s for the first 10 min, then every 30 s, so a
// weapon class that a level loads later is changed too. Nothing else is changed; off by default (the launcher's
// "Crosshair" box is on = shown).

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <thread>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/kernel/xam/net/ue3_script.h>

REXCVAR_DEFINE_BOOL(gowj_hide_crosshair, false, "Judgment",
                    "Hide the crosshair; the ammo counter, active reload bar and the rest of the HUD stay (GitHub #584)");

namespace {

constexpr uint8_t kReturn = 0x04, kNothing = 0x0B, kNoObject = 0x2A;
uint8_t g_want = kNoObject;   // what the function being looked for should return (one worker thread)

bool NotYetChanged(const uint8_t* code, uint32_t n) { return n >= 3 && !(code[0] == kReturn && code[1] == g_want); }

// Every function called `name` returns `value` from its first byte; how many were changed now.
int StubAll(const char* name, uint8_t value) {
  g_want = value;
  int changed = 0;
  for (int i = 0; i < 64; ++i) {   // (a name has a few dozen at most - one per weapon class)
    uint32_t n = 0;
    uint8_t* code = rex::kernel::xam::net::FindUe3FunctionMatching(name, NotYetChanged, &n);
    if (!code) break;
    if ((reinterpret_cast<uintptr_t>(code) & 63u) == 63u) break;   // the two bytes span a cache line: next round
    const uint16_t two = uint16_t(kReturn | (value << 8));            // little-endian host: code[0] = 04, code[1] = value
    std::memcpy(code, &two, 2);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    ++changed;
  }
  return changed;
}

}  // namespace

void GowjInstallHideCrosshairIfRequested() {
  if (!REXCVAR_GET(gowj_hide_crosshair)) return;
  std::thread([] {
    int total = 0;
    for (int round = 0; round < 3000; ++round) {   // 10 min every 2 s, then every 30 s (about a day)
      int done = StubAll("GetCrosshairIcon", kNoObject);
    for (const char* name : {"DrawAdditionalCrosshair", "DrawCustomCrosshair"}) done += StubAll(name, kNothing);
      if (done) {
        total += done;
        REXLOG_INFO("gowj_hide_crosshair: {} more crosshair function(s) return at once ({} in all) - the crosshair is hidden",
                    done, total);
      }
      if (round == 300 && !total)
        REXLOG_WARN("gowj_hide_crosshair: no GetCrosshairIcon found after 10 min - the crosshair is unchanged");
      std::this_thread::sleep_for(std::chrono::seconds(round < 300 ? 2 : 30));
    }
  }).detach();
}
