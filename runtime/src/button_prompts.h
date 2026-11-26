// Button prompts: the game's A/B/X/Y icons drawn as the Wii U's, with the Xbox letter of the controller button bound to each, or with its PlayStation shape (mods/prompt_textures.h), as Controls > Prompts chooses (input_map::Mapping::prompts).
// With the default bindings A shows B, B shows A, X shows Y and Y shows X.
// See button_prompts.cpp and docs/button-prompts.md
#pragma once
#include "input_map.h"

namespace button_prompts {
// TP HD can draw the Xbox letters and the PlayStation shapes (with or without colours) and the numbered shoulder names; anything else in a look is the game's own
input_map::PromptStyle drawable(input_map::PromptStyle style);
// The look drawn this session, worked out on the first call from the loaded controls and the pad family known then.
// The game mounts its HUD archive at boot and the redrawn icons are content replacements, so it is fixed until the next start.
// TPHD_BUTTON_PROMPTS=original|xbox|playstation|auto and TPHD_BUTTON_PROMPT_COLOURS=0|1 override the saved choice
input_map::PromptStyle session();
// The look the saved controls would give now, to tell when a change waits for the next start
input_map::PromptStyle saved();
}  // namespace button_prompts
