#pragma once
#include <SDL3/SDL.h>
namespace input {
// Main-thread calls from the SDL window/event loop.
void handle_event(const SDL_Event& event);
void update();
void set_prompt_window(SDL_Window* window);
void set_gamepad_window(SDL_Window* window);
// Before SDL_Init: on a Steam Deck (steam_deck), lets SDL see the built-in controller next to Steam
// Input's virtual pad, for its gyro only (motion/deck_gyro.h, issue #566; TPHD_DECK_GYRO=0: off)
void prepare_deck_gyro(bool steam_deck);
// While the game asks for text the window title shows the prompt (the frame-rate title waits).
bool text_prompt_active();
// Before SDL's gamepad subsystem starts (SDL_Init): SDL's own Steam Controller driver on (SDL turns it off
// by default), so a Steam Controller without Steam running is a gamepad and not only a mouse and keyboard.
// Normal priority: SDL_JOYSTICK_HIDAPI_STEAM in the environment still decides, and a game Steam starts gets
// SDL_JOYSTICK_HIDAPI=0 and the physical controllers in SDL_GAMECONTROLLER_IGNORE_DEVICES (Steam Input's pad).
void set_controller_hints();
// Steam Input switches a controller to a game's layout only while Steam sees the game's window has the focus,
// and it doesn't see that for a native Wayland window: the controller stays on Steam's desktop layout (keyboard
// and mouse). So a game Steam started (SteamEnv=1 or SteamAppId) on a Wayland desktop with XWayland asks SDL for
// X11 first: "x11,wayland", else nullptr. Set at normal priority by set_controller_hints, so SDL_VIDEO_DRIVER in
// the environment still decides.
const char* steam_video_driver(const char* steam_env, const char* steam_app_id, const char* wayland_display,
                               const char* display);
// Android: a touch device that belongs to a connected controller (GameSir and others register a
// virtual touch screen for their buttons); its touches are not the player's fingers
bool touch_from_controller(SDL_TouchID id);
}

// Stable physical key ID for an SDL scancode (or -1), shared with focused-window shortcuts.
namespace input { int physical_keycode(int scancode); }
