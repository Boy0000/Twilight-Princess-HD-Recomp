// Frame rate modes (interp.cpp): the API the menus, the settings overlay, the hosts and the
// renderers use.
#pragma once
#include <cstdint>
#include <utility>
#include <vector>

namespace interp {
int mode();                 // 0 off (30 fps), 1 frame interpolation (at fps())
void set_mode(int m);
int fps();                  // frame interpolation's chosen frame rate: 60, 120 or 240
void set_fps(int f);
void toggle_fps(int f);     // frame interpolation at f on, or off if it is on at f (menus, the 6 key)
const char* mode_name();    // "30 fps", "60 fps", "90 fps", "120 fps", "240 fps": the rate drawn (capped to the display)
int output_fps();           // the rate frame interpolation draws: fps() capped to the display
int frames_per_step();      // frames drawn per 30 Hz logic step: 1, 2, 3, 4 or 8

// "Keep game speed": in-between frames that do not fit are skipped instead of slowing the game down;
// one setting for 60 fps and one for 120/240 fps
bool paced_interpolation();  // at the current rate
void set_paced_interpolation(bool on);
bool paced_interpolation_at(int fps);
void set_paced_interpolation_at(int fps, bool on);
float paced_drawn_share();  // share of in-between frames drawn lately (paced and on), -1 otherwise

// the display (hosts and renderers): refresh rate of the TV window's screen (0: unknown), and
// whether presenting waits for its vsync (Metal, Vulkan FIFO)
void set_display_hz(int hz);
int display_hz();           // (TPHD_DISPLAY_HZ overrides the detected rate)
void set_present_vsync(bool on);
bool display_hz_overridden();  // TPHD_DISPLAY_HZ is set
// the lowest and highest refresh rate the host reported since start or reset_display_hz_seen(); 0 / 0 when none yet
void display_hz_seen(int* lo, int* hi);
void reset_display_hz_seen();
// the refresh rate the host asked the system for (Android); -1 when the host requests none (desktop)
void set_requested_display_hz(int hz);
int requested_display_hz();
void load_paced_interpolation_at(int fps, bool on);  // the saved setting (hosts, at start)

// the renderers' and gx2_core.cpp's view of the logic (gx2_core.cpp's virtual vsync, frame pacing)
uint64_t logic_steps();       // 30 Hz logic steps so far
uint64_t executed_steps();    // logic passes run (the performance overlay's logic steps a second)
uint32_t effective_swap_interval(uint32_t game);
uint32_t vsync_granule_ticks();  // ticks (twelfths of a 59.94 Hz vsync) per drawn frame
uint64_t step_ticks(uint32_t game);
bool paced_step_schedule();   // always false: TP HD's frame interpolation has no "Keep game speed" schedule
void step_done();             // GX2SwapScanBuffers, game thread
// even frame delivery (TPHD_INTERP_EVEN_PACING=0/1, on by default with the Steam Deck's smooth defaults):
// the intended distance (ns) of the frame being swapped to the previous one, 0 when frames go out as they come
bool even_pacing();
int64_t frame_interval_ns();
// test aid TPHD_DUMP_PASS: never due here (TPHD_DUMP_FRAMES dumps swapped frames)
bool dump_pass_take(int want, uint64_t* step);
void dump_pass_copy(uint32_t lr, uint32_t target);
// the eye of the camera drawn last (the renderer's grass draw distance); false: not known
bool drawn_eye(float eye[3]);

// J2DPane::draw (aspect.cpp): on hold passes, a pane's own matrix and alpha between the last two steps; the
// (address, word) pairs it changed go in `saved`, to be put back after the draw
void blend_pane(uint32_t pane, std::vector<std::pair<uint32_t, uint32_t>>& saved);
}  // namespace interp
