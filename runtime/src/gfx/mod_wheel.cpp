// The mouse wheel over a code mod's touch claim: TP HD has no code mods that claim touches
#include "display_modes.h"

namespace gfx {
bool wheel_on_mod_claim(float, float, float*, float*, float*) { return false; }
}  // namespace gfx
