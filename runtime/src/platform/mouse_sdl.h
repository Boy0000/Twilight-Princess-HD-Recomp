#pragma once
#include <SDL3/SDL.h>
namespace mods {
void mouse_init(SDL_Window* tv);
bool handle_mouse_event(const SDL_Event& event);
void update_mouse();
// Wind Waker HD's mouse camera mod, which captures the pointer: TP HD's mouse camera turns with the right button held
inline bool mouse_camera() { return false; }
inline bool mouse_captured() { return false; }
inline void mouse_release() {}
}
