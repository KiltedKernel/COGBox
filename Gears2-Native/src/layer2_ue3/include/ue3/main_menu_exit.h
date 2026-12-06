#pragma once

#include <string>
#include <string_view>
#include "ue3/config_bundle.h"

namespace ue3 {

enum class GameId {
  Gears2,
  Gears3,
  Judgment,
};
using Game = GameId;

struct ExitMenuStrings {
  std::string label;
  std::string tooltip;
};

// Returns localized Exit Game label and tooltip for the given language (e.g. "INT", "FRA") and game.
ExitMenuStrings GetExitStringsForLang(std::string_view lang, GameId game);

// Rewrites main menu DLC (Gears 3 / Judgment) or Credits (Gears 2) entries in the config bundle to localized Exit Game.
// Returns the number of keys replaced.
// 0.7.4 (GitHub #537): `game_own` is the game's own bundle when `bundle` is a mod's copy (or the mods' merged config).
// A label / tooltip key whose text there differs from the game's own (or that the game doesn't have) was set by a mod,
// and is left as the mod wrote it (a translation mod's own "Exit Game"); `kept_from_mod` counts those. The menu wiring
// (Judgment's AllOptions) is still applied.
int ApplyMainMenuExitToBundle(GameId game, std::string_view lang, ConfigBundle& bundle,
                              const ConfigBundle* game_own = nullptr, int* kept_from_mod = nullptr);

// Front-end tracking for the per-game exit hooks, so a credits map or a "need Xbox LIVE" message elsewhere in the
// game can't close it. Feed every guest path the game opens (the file-open observer); InFrontEndForExit() is true
// while GearStart*.xxx (the title screen and its menus) is the last level package the game opened.
void NoteFileOpenedForExit(std::string_view guest_path);
bool InFrontEndForExit();
// Gears 2 (Shagg 2026-11-10): back on the main menu after a level, GearStart.xxx is not opened again, so the file
// hook above never re-arms. The game's own lookup of the menu row's label (seen by the Localize hook) arms it instead.
void ArmFrontEndForExit(std::string_view why);

}  // namespace ue3
