// The code mods' layer over the game: TP HD has no code mods, so there is nothing to draw
#include "guest_hud.h"

namespace overlay::guesthud {
bool active() { return false; }
void set_regions(float, float, float, float, bool, float, float, float, float, bool) {}
void blend_callback(const ImDrawList*, const ImDrawCmd*) {}
bool image_texture(uint64_t) { return false; }
void backend_destroyed() {}
void frame() {}
ImDrawData* gamepad_frame(float, float) { return nullptr; }
ImDrawData* gamepad_region(float, float, float, float, float, float, float) { return nullptr; }
}  // namespace overlay::guesthud
