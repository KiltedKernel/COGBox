// Layer 3 (Gears of War 3): the beta's rewards without the beta (0.7.4, GitHub #549). Our code (MIT).
//
// Gears 3 gave players of its 2011 beta a few rewards: the Beta Tester medal, the Gold Retro Lancer, four Flaming weapon
// skins (one per beta week) and Thrashball Cole. After sign-in the front end checks the beta's own stored data through
// GearBetaDataPersistentStorage's HasUnlockedGoldRetro / HasUnlockedBetaTester / HasUnlockedWeek1Skin - Week4Skin /
// HasUnlockedThrashballCole (each one asks whether the beta recorded that award) and grants what they answer yes to,
// through the game's own award path. The beta's servers and data are long gone, so nobody can earn them now.
// With --gow3_beta_rewards each of those functions answers yes (its bytecode starts with `return true`: EX_Return 04,
// EX_True 27, written as one 16-bit store, as hide_crosshair.cpp does); the game then grants the rewards itself.
// Nothing else is changed; off by default. Whether the front end calls them without a beta save on the disk is checked
// by the bytecode job of 6 Dec (b1206d) - if it doesn't, this switch alone does nothing and logs so.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <thread>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/kernel/xam/net/ue3_script.h>

REXCVAR_DEFINE_BOOL(gow3_beta_rewards, false, "Gears3",
                    "The 2011 beta's rewards (Beta Tester medal, Gold Retro Lancer, Flaming weapons, Thrashball Cole) "
                    "can be earned: the game's beta checks answer yes (GitHub #549)");

namespace {

constexpr uint8_t kReturn = 0x04, kTrue = 0x27;

bool NotYetChanged(const uint8_t* code, uint32_t n) { return n >= 3 && !(code[0] == kReturn && code[1] == kTrue); }

int AnswerYes(const char* name) {
  int changed = 0;
  for (int i = 0; i < 8; ++i) {
    uint32_t n = 0;
    uint8_t* code = rex::kernel::xam::net::FindUe3FunctionMatching(name, NotYetChanged, &n);
    if (!code) break;
    if ((reinterpret_cast<uintptr_t>(code) & 63u) == 63u) break;   // the two bytes span a cache line: next round
    const uint16_t two = uint16_t(kReturn | (kTrue << 8));          // code[0] = 04, code[1] = 27
    std::memcpy(code, &two, 2);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    ++changed;
  }
  return changed;
}

}  // namespace

void Gow3InstallBetaRewardsIfRequested() {
  if (!REXCVAR_GET(gow3_beta_rewards)) return;
  std::thread([] {
    static const char* const kChecks[] = { "HasUnlockedBetaTester", "HasUnlockedGoldRetro", "HasUnlockedWeek1Skin",
                                           "HasUnlockedWeek2Skin", "HasUnlockedWeek3Skin", "HasUnlockedWeek4Skin",
                                           "HasUnlockedThrashballCole" };
    int total = 0;
    for (int round = 0; round < 300 && total < 7; ++round) {   // GearGame loads with the front end; 10 min at most
      for (const char* name : kChecks) total += AnswerYes(name);
      if (total >= 7) break;
      std::this_thread::sleep_for(std::chrono::seconds(2));
    }
    if (total) REXLOG_INFO("gow3_beta_rewards: {} of 7 beta checks answer yes - the game grants the beta rewards at sign-in", total);
    else REXLOG_WARN("gow3_beta_rewards: the beta checks were not found - unchanged");
  }).detach();
}
