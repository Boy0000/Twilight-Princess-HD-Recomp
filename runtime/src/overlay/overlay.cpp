#include "render_objects.h"
#include "tooltip.h"
#include "controls_options.h"
#include "gfx/display_modes.h"
#include "gfx/gamepad_backdrop_options.h"
#include "platform/touch_options.h"
#include <mutex>
// In-game settings overlay: the Dear ImGui user interface (see overlay.h). The renderers draw the
// resulting ImDrawData (gfx/overlay_metal.mm, gfx/vulkan/overlay.cpp); the hosts feed input and apply
// changes on their main thread (hostui.h).
#include "overlay.h"
#include "imgui_internal.h"
#include "pointer.h"
#ifdef TPHD_SDL_HOST
#include "window_target.h"
#endif
#include "gfx/shader_prebuild.h"
#include "../audio_out.h"
#include "guest_hud.h"
#include "quit_dialog.h"
#include "gyro_popup.h"
#include "controller_setup.h"
#include "touch_question.h"
#include "controller_details.h"
#include "popup.h"
#include "widgets.h"
#include "gamepad_nav.h"
#include "perf_average.h"
#include "../framegen.h"
#ifdef __ANDROID__
#include "android_telemetry.h"
#include <SDL3/SDL_system.h>
#include <jni.h>
#endif

#include <algorithm>
#include <cstdarg>
#include <functional>
#include <atomic>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <set>
#include <thread>
#include <vector>

#include "imgui.h"
#include "trace.h"
#include "hostui.h"
#include "controls_view.h"
#include "binding_widget.h"
#include "extensions.h"
#include "release_gate.h"
#include "text_entry.h"
#include "../amiibo.h"
#include "../aspect.h"
#include "../button_prompts.h"
#include "../look.h"
#include "../mods/boss_rush.h"
#include "../mods/builtin.h"
#include "../mods/photo.h"
#include "../mods/posture.h"
#include "../warp.h"
#include "gfx/stereo.h"
#include "gfx/hdr.h"
#include "../crashrec.h"
#include "../game_languages.h"
#include "../gfx/renderer.h"
#ifdef __ANDROID__
#include "../gfx/vulkan/android_driver.h"
#endif
#ifdef TPHD_HAS_VULKAN
#include "../gfx/vulkan/settings.h"
namespace gfxvk { bool buffer_cache_enabled(); unsigned submission_pool_slots(); }  // buffer_cache.h, submission_pool.h
#endif
#include "../input.h"
#include "../input_map.h"
#include "../mods/packages.h"
#include "guest_addr.h"
#include "../motion/motion.h"
#include "../platform/keycodes.h"
#include "../rumble.h"
#ifdef __ANDROID__
#include "../platform/phone_rumble.h"
#include "../platform/heat_guard.h"
#include "../platform/android_documents.h"
#include "../mods/mod_archive.h"
#endif
#include "../interp.h"
#if TPHD_DECOMP
#include "../t60/t60.h"  // (Frame rate: true logic)
#endif
#include "../interp_pacing.h"
#include "../runtime.h"
#include "../savestate.h"
#include "../screenshot.h"
#include "../render_prof.h"
#include "../background_shaders.h"
#include <cctype>
#include "../perf_metrics.h"
#include "../build_info.h"
#include "settings_shortcut.h"
#include "layer_escape.h"
#include "toggle_guard.h"
#include "open_reason.h"
#include "host_focus.h"
#include "binding_capture.h"
#include "mobile_ui.h"
#include "../report_header.h"
#include "../dynres.h"
#ifdef TPHD_DECOMP_FAST
#include "../cheapib/render_replay.h"  // Frame rate: "Faster rendering" (decomp build, fast mode)
#endif
#ifdef TPHD_VK_SMOOTH
#include "gfx/vulkan/smooth_defaults.h"
#endif

namespace gx2 { uint64_t flips_presented(); bool uncapped(); void set_uncapped(bool on); }

namespace overlay {
namespace {

using clock = std::chrono::steady_clock;
double now_s() { return std::chrono::duration<double>(clock::now().time_since_epoch()).count(); }

std::atomic<bool> g_open{false};
std::atomic<int> g_perf{int(PerfOverlay::Off)};  // PerfOverlay
std::atomic<bool> g_stereo_pointer_visible{false};
PerfAverage g_average;
#if TPHD_DECOMP
// the decomp build's true logic: logic steps a second with every true-60 step counted (t60::steps_run; the logic
// steps/s of g_average count 30 Hz frames: 30 while true 60 runs), over 2-second windows (sampled with g_average)
struct T60Rate {
    double t0 = 0, rate = 0;
    uint64_t s0 = 0;
    void sample(double t) {
        const uint64_t s = t60::steps_run();
        if (t0 == 0 || t < t0) t0 = t, s0 = s;
        else if (t - t0 >= 2.0) rate = double(s - s0) / (t - t0), t0 = t, s0 = s;
    }
    // "True logic: N 2 chosen, 59.9 steps/s" (empty while N 1 is chosen and no true-60 step ran)
    std::string line() const {
        const int n = t60::requested_n();
        if (n <= 1 && rate < 31) return {};
        char b[96];
        snprintf(b, sizeof b, "True logic: %d steps per frame chosen, %.1f logic steps/s", n, rate);
        return b;
    }
};
T60Rate g_t60_rate;
#endif
std::atomic<float> g_density{1.0f};
std::atomic<float> g_android_dpi{160.0f};
std::atomic<int> g_ui_size{0};
std::atomic<double> g_last_frame{0};      // frame() ran (alive(): the game's text prompt can show)
const bool g_no_host = getenv("TPHD_NO_HOST_INPUT") != nullptr;  // test runs ignore the user's input
// ... except keys a test posts itself (TPHD_TEST_POST_KEYS, gfx/input.mm; the hidden test window never
// has the user's keyboard)
const bool g_no_host_keys = g_no_host && !getenv("TPHD_TEST_POST_KEYS");
// ... and the mouse events a test posts (TPHD_TEST_POST_MOUSE, gfx/overlay_appkit.mm: only those reach here then)
const bool g_no_host_mouse = g_no_host && !getenv("TPHD_TEST_POST_MOUSE");
bool g_pad_b_used = false;  // B answered a dialog this frame: it does not also close the menu
// a dialog (or a list) is open in Settings: Esc and Android's Back close it, not the menu (popup.h)
std::atomic<bool> g_dialog_open{false};
// A host shortcut requests the render thread's existing confirmation. Keep the source until it is
// answered: cancelling a shortcut used in play returns to play; Settings > Quit stays in Settings.
enum class QuitShortcut { None, PendingGame, PendingSettings, Game, Settings };
std::atomic<QuitShortcut> g_quit_shortcut{QuitShortcut::None};

// input events from the host's main thread, replayed into ImGui on the render thread
struct Event {
    enum Kind { Key, MousePos, MouseButton, Wheel, Focus, Text } kind;
    int code = 0;
    bool down = false;
    float x = 0, y = 0;
    int mods = 0;
    bool touch = false;
    std::string text = {};  // Text: typed characters (UTF-8)
};
std::mutex g_mu;
std::vector<Event> g_events;
// the system clipboard as the host last read it (main thread, before it passes the paste shortcut on);
// Dear ImGui reads it on the render thread when Ctrl/Cmd+V reaches a text field
std::string g_clipboard;
std::atomic<bool> g_wants_text{false};  // a text field of the overlay has the keyboard
std::atomic<bool> g_shortcut_capture{false};
std::atomic<int> g_capture_mods{0};
std::atomic<int> g_capture_key{-2};  // remap: key pressed while capturing (-2 means none)
std::atomic<bool> g_capturing_keys{false};
std::atomic<bool> g_external_capture{false}, g_external_capture_finished{false};
// keys held while the overlay is open (the Controls tab lights them; the game never sees them)
std::atomic<bool> g_held_keys[256];

void push(const Event& e) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_events.size() < 4096) g_events.push_back(e);
}

ImGuiKey imgui_key(int code) {
    switch (code) {
    case kVK_ANSI_A: return ImGuiKey_A; case kVK_ANSI_B: return ImGuiKey_B; case kVK_ANSI_C: return ImGuiKey_C;
    case kVK_ANSI_D: return ImGuiKey_D; case kVK_ANSI_E: return ImGuiKey_E; case kVK_ANSI_F: return ImGuiKey_F;
    case kVK_ANSI_G: return ImGuiKey_G; case kVK_ANSI_H: return ImGuiKey_H; case kVK_ANSI_I: return ImGuiKey_I;
    case kVK_ANSI_J: return ImGuiKey_J; case kVK_ANSI_K: return ImGuiKey_K; case kVK_ANSI_L: return ImGuiKey_L;
    case kVK_ANSI_M: return ImGuiKey_M; case kVK_ANSI_N: return ImGuiKey_N; case kVK_ANSI_O: return ImGuiKey_O;
    case kVK_ANSI_P: return ImGuiKey_P; case kVK_ANSI_Q: return ImGuiKey_Q; case kVK_ANSI_R: return ImGuiKey_R;
    case kVK_ANSI_S: return ImGuiKey_S; case kVK_ANSI_T: return ImGuiKey_T; case kVK_ANSI_U: return ImGuiKey_U;
    case kVK_ANSI_V: return ImGuiKey_V; case kVK_ANSI_W: return ImGuiKey_W; case kVK_ANSI_X: return ImGuiKey_X;
    case kVK_ANSI_Y: return ImGuiKey_Y; case kVK_ANSI_Z: return ImGuiKey_Z;
    case kVK_ANSI_0: return ImGuiKey_0; case kVK_ANSI_1: return ImGuiKey_1; case kVK_ANSI_2: return ImGuiKey_2;
    case kVK_ANSI_3: return ImGuiKey_3; case kVK_ANSI_4: return ImGuiKey_4; case kVK_ANSI_5: return ImGuiKey_5;
    case kVK_ANSI_6: return ImGuiKey_6; case kVK_ANSI_7: return ImGuiKey_7; case kVK_ANSI_8: return ImGuiKey_8;
    case kVK_ANSI_9: return ImGuiKey_9;
    case kVK_Return: case kVK_ANSI_KeypadEnter: return ImGuiKey_Enter;
    case kVK_Tab: return ImGuiKey_Tab;
    case kVK_Space: return ImGuiKey_Space;
    case kVK_Delete: return ImGuiKey_Backspace;
    case kVK_ForwardDelete: return ImGuiKey_Delete;
    case kVK_Escape: return ImGuiKey_Escape;
    case kVK_LeftArrow: return ImGuiKey_LeftArrow; case kVK_RightArrow: return ImGuiKey_RightArrow;
    case kVK_UpArrow: return ImGuiKey_UpArrow; case kVK_DownArrow: return ImGuiKey_DownArrow;
    case kVK_Home: return ImGuiKey_Home; case kVK_End: return ImGuiKey_End;
    case kVK_PageUp: return ImGuiKey_PageUp; case kVK_PageDown: return ImGuiKey_PageDown;
    case kVK_Shift: return ImGuiKey_LeftShift; case kVK_RightShift: return ImGuiKey_RightShift;
    case kVK_Control: return ImGuiKey_LeftCtrl; case kVK_RightControl: return ImGuiKey_RightCtrl;
    case kVK_Option: return ImGuiKey_LeftAlt; case kVK_RightOption: return ImGuiKey_RightAlt;
    case kVK_Command: return ImGuiKey_LeftSuper; case kVK_RightCommand: return ImGuiKey_RightSuper;
    default: return ImGuiKey_None;
    }
}

// ---------------------------------------------------------------- UI state (render thread)
// the built-in tabs (extensions.h kBuiltinTabs: ids and names); the tab bar is ext::tabs(), which a
// platform may extend (added tabs, hidden ones)
enum Tab { kSaves, kGraphics, kDisplay, kAudio, kMods, kControls, kShortcuts, kAbout, kTabs };
static_assert(kTabs == ext::kBuiltinCount, "a built-in tab per kBuiltinTabs entry");

struct Ui {
    bool init = false;
    // tab: the open tab, an index in ext::tabs() (remembered while the game runs); select_tab: switch to
    // this one next frame (shoulder buttons, tests)
    int tab = 0, select_tab = -1;
    double last_time = 0;
    // controller
    float values[input_map::kPadCount] = {};
    float prev[input_map::kPadCount] = {};
    PadValues nav_values{}, nav_prev{};
    ReleaseGate capture_navigation_gate;
    bool capture_completed = false;
    GamepadNavigation gamepad_navigation;
    ImVec2 mouse_position = {-FLT_MAX, -FLT_MAX};
    // remap capture: action, column (0, 1 keys; 2 controller)
    int cap_action = -1, cap_col = 0;
    BindingCapture binding_capture;
    double cap_started = 0;
    std::string cap_note;
    // save state slots, refreshed twice a second while the Saves tab is shown
    ss::SlotInfo slots[ss::kSlots + 1];
    crashrec::AutoInfo autos[crashrec::kAutoSlots + 1];
    double slots_time = -1;
    // performance
    double fps_t0 = 0, fps = 0;
    uint64_t fps_n0 = 0;
    float frame_ms[120] = {};
    int frame_i = 0;
    double last_present = 0;
    // language (applies on the next start)
    int language = -1;
    int language_at_start = -1;  // the language this start runs with (game_lang: the one on the disc)
    int language_region = 0;     // game_lang region of a language source (0: the installed game)
    int language_region_at_start = 0;
    bool linearized = false;
    bool just_opened = false;
    int controls_page = 0, select_controls_page = -1;
#ifdef __ANDROID__
    bool list_view = true;
#else
    bool list_view = false;
#endif  // Controls: the table instead of the drawing
    int hover_action = -1;   // Controls: input under the cursor (status line)
};
Ui U;

bool controller_down(int p) { return U.values[p] > 0.5f; }
bool controller_pressed(int p) { return U.values[p] > 0.5f && U.prev[p] <= 0.5f; }
bool navigation_pressed(int p) { return U.cap_action < 0 && !U.capture_completed && U.gamepad_navigation.pressed(U.nav_values.data(), U.nav_prev.data(), p); }
int shown_builtin() { return ext::builtin_tab(U.tab); }  // the open tab's Tab, -1 for an added one

void post_changed(std::function<void()> fn) {
    hostui::post([fn] {
        fn();
        hostui::graphics_changed();
    });
}

// ---------------------------------------------------------------- style
void setup_style() {
    ImGuiStyle& s = ImGui::GetStyle();
    ImGui::StyleColorsDark(&s);
    s.WindowRounding = 10;
    s.ChildRounding = 6;
    s.FrameRounding = 5;
    s.PopupRounding = 6;
    s.GrabRounding = 5;
    s.TabRounding = 6;
    s.WindowPadding = ImVec2(16, 14);
    s.FramePadding = ImVec2(9, 5);
#ifdef __ANDROID__
    mobile_ui::apply_touch_style(s, mobile_ui::Layout{});  // touch-sized controls; each frame sizes them for the screen
#endif
    s.ItemSpacing = ImVec2(10, 7);
    s.WindowBorderSize = 1;
    s.FrameBorderSize = 1;  // unchecked boxes and radio buttons stay visible on the dark background
    // Locked controls must look locked (issue #593): ImGui's 0.6 barely dims them, the more so as
    // sRGB targets blend in linear light.
    s.DisabledAlpha = 0.35f;
    s.WindowTitleAlign = ImVec2(0.5f, 0.5f);
    ImVec4* c = s.Colors;
    // deep sea blue with a teal accent
    c[ImGuiCol_WindowBg] = ImVec4(0.03f, 0.07f, 0.12f, 0.975f);  // sRGB targets blend in linear light: keep it dense
    c[ImGuiCol_ChildBg] = ImVec4(0.06f, 0.13f, 0.20f, 0.35f);
    c[ImGuiCol_PopupBg] = ImVec4(0.05f, 0.11f, 0.18f, 0.98f);
    c[ImGuiCol_Border] = ImVec4(0.30f, 0.62f, 0.70f, 0.45f);
    c[ImGuiCol_TitleBg] = ImVec4(0.05f, 0.20f, 0.30f, 1.0f);
    c[ImGuiCol_TitleBgActive] = ImVec4(0.06f, 0.27f, 0.38f, 1.0f);
    c[ImGuiCol_FrameBg] = ImVec4(0.10f, 0.22f, 0.32f, 0.85f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.14f, 0.34f, 0.46f, 0.90f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.17f, 0.42f, 0.54f, 1.0f);
    c[ImGuiCol_Button] = ImVec4(0.12f, 0.36f, 0.48f, 0.90f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.18f, 0.50f, 0.62f, 1.0f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.22f, 0.60f, 0.70f, 1.0f);
    c[ImGuiCol_Header] = ImVec4(0.12f, 0.36f, 0.48f, 0.70f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.18f, 0.50f, 0.62f, 0.85f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.22f, 0.60f, 0.70f, 1.0f);
    c[ImGuiCol_Tab] = ImVec4(0.08f, 0.24f, 0.34f, 0.90f);
    c[ImGuiCol_TabHovered] = ImVec4(0.20f, 0.52f, 0.64f, 1.0f);
    c[ImGuiCol_TabSelected] = ImVec4(0.16f, 0.44f, 0.56f, 1.0f);
    c[ImGuiCol_CheckMark] = ImVec4(0.55f, 0.95f, 0.85f, 1.0f);
    c[ImGuiCol_SliderGrab] = ImVec4(0.40f, 0.80f, 0.80f, 1.0f);
    c[ImGuiCol_SliderGrabActive] = ImVec4(0.55f, 0.95f, 0.90f, 1.0f);
    c[ImGuiCol_Separator] = ImVec4(0.30f, 0.62f, 0.70f, 0.35f);
    c[ImGuiCol_NavCursor] = ImVec4(1.0f, 0.85f, 0.35f, 1.0f);  // controller cursor: gold, easy to follow
    c[ImGuiCol_TableHeaderBg] = ImVec4(0.08f, 0.24f, 0.34f, 1.0f);
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1, 1, 1, 0.03f);
}

// a font with arrows and accents if the system has one; Dear ImGui's own scalable font otherwise
void setup_fonts() {
    ImGuiIO& io = ImGui::GetIO();
    if (const ext::FontLoader& load = ext::font_loader(); load && load(io)) return;  // the platform's (extensions.h)
    static const char* const candidates[] = {
#if defined(__APPLE__)
        "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",
        "/System/Library/Fonts/Supplemental/Arial.ttf",
#elif defined(_WIN32)
        "C:/Windows/Fonts/segoeui.ttf",
        "C:/Windows/Fonts/arial.ttf",
#else
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",
#endif
    };
    for (const char* path : candidates) {
        if (FILE* f = fopen(path, "rb")) {
            fclose(f);
            if (io.Fonts->AddFontFromFileTTF(path, 17.0f)) {
                LOG("[overlay] font %s", path);
                return;
            }
        }
    }
    ImFontConfig cfg;
    cfg.SizePixels = 17.0f;
    io.Fonts->AddFontDefaultVector(&cfg);
}

// Kana and kanji for Japanese games only (the Japanese build, a Japanese start through a language source, or
// the game's text prompt in Japanese): a system font merged into the overlay's font as a fallback, so a run
// without Japanese text never reads it (these fonts are 9-14 MB). Dear ImGui bakes glyphs on demand, so the
// merge can come after the first frames (the game reads its language after the overlay starts); called
// before NewFrame, while the atlas is not locked. Tried once.
bool japanese_text_wanted() {
    return text_entry::japanese_requested();
}
void merge_japanese_font() {
    static bool tried = false;
    if (tried || !japanese_text_wanted()) return;
    tried = true;
    static const char* const candidates[] = {
#if defined(__APPLE__)
        "/System/Library/Fonts/\xE3\x83\x92\xE3\x83\xA9\xE3\x82\xAE\xE3\x83\x8E\xE8\xA7\x92\xE3\x82\xB4\xE3\x82\xB7\xE3\x83\x83\xE3\x82\xAF W3.ttc",  // Hiragino Kaku Gothic W3 (UTF-8)
        "/System/Library/Fonts/Hiragino Sans GB.ttc",
        "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",
#elif defined(_WIN32)
        "C:/Windows/Fonts/YuGothM.ttc",
        "C:/Windows/Fonts/meiryo.ttc",
        "C:/Windows/Fonts/msgothic.ttc",
#elif defined(__ANDROID__)
        "/system/fonts/NotoSansCJK-Regular.ttc",
#else
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/opentype/noto/NotoSansCJKjp-Regular.otf",
        "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
#endif
    };
    ImGuiIO& io = ImGui::GetIO();
    if (io.Fonts->Fonts.empty()) return;
    for (const char* path : candidates) {
        if (FILE* f = fopen(path, "rb")) {
            fclose(f);
            ImFontConfig cfg;
            cfg.MergeMode = true;           // a fallback: the main font's own glyphs come first
            cfg.DstFont = io.Fonts->Fonts[0];
            cfg.SizePixels = 0.0f;          // the main font's scale (it may have an implicit size: the platform's)
            if (io.Fonts->AddFontFromFileTTF(path, 0.0f, &cfg)) {
                LOG("[overlay] Japanese font %s", path);
                return;
            }
        }
    }
    LOG("[overlay] no Japanese font found: kana and kanji show as boxes");
}

void init_context() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // nothing written next to the game
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    io.BackendPlatformName = "tphd";
    io.ConfigNavCaptureKeyboard = true;
#ifdef NDEBUG
    // Dear ImGui's red "conflicting ID" box is for developers: release builds never show it to players (debug
    // builds and the offscreen tests keep it, and mods_tab_ids checks the Mods tab for conflicts)
    io.ConfigDebugHighlightIdConflicts = false;
#endif
    ImGuiPlatformIO& pio = ImGui::GetPlatformIO();
    pio.Platform_GetClipboardTextFn = [](ImGuiContext*) -> const char* {
        static std::string copy;
        std::lock_guard<std::mutex> lk(g_mu);
        copy = g_clipboard;
        return copy.c_str();
    };
    pio.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) {
        std::string copy = text ? text : "";
        { std::lock_guard<std::mutex> lk(g_mu); g_clipboard = copy; }
        hostui::post([copy] { hostui::set_clipboard(copy); });
    };
    setup_style();
    setup_fonts();
    ImGui::GetStyle().FontSizeBase = 17.0f;
    U.init = true;
}

// ---------------------------------------------------------------- test switch
struct TestSwitch {
    bool open = false, perf = false, perf_minimal = false, quit = false;
    int tab = -1;
    uint64_t at = 1;
    bool done = false;
};
TestSwitch parse_test() {
    TestSwitch t;
    const char* e = getenv("TPHD_TEST_OVERLAY");
    if (!e || !*e) { t.done = true; return t; }
    std::string s = e;
    if (size_t at = s.find('@'); at != std::string::npos) {
        t.at = strtoull(s.c_str() + at + 1, nullptr, 10);
        s.resize(at);
    }
    std::string what = s, tab;
    if (size_t c = s.find(':'); c != std::string::npos) { what = s.substr(0, c); tab = s.substr(c + 1); }
    // quit: open the menu and choose Quit Game (its confirmation stays up unless TPHD_TEST_QUIT_ANSWER answers)
    t.quit = what == "quit";
    t.open = what == "open" || t.quit;
    t.perf = what == "perf";
    t.perf_minimal = what == "perf-minimal";
    if (!tab.empty()) t.tab = ext::tab_index(tab);  // built-in or added (extensions.h)
    return t;
}

// ---------------------------------------------------------------- controller
// debug: TPHD_TEST_PAD=320-400:B+LeftStickRight:0.8+LeftStickUp:0.4 holds host controller inputs
// (controls.json names, value 1 unless given) during TV frames 320..400. They reach only the
// Controls tab's live display and the game's text prompt (not the menu navigation, capture or the game).
void test_pad(float* v) {
    struct Hold { uint64_t from, to; int pad; float value; };
    static const std::vector<Hold> holds = [] {
        std::vector<Hold> out;
        const char* e = getenv("TPHD_TEST_PAD");
        while (e && *e) {
            unsigned long long a, b;
            int n;
            if (sscanf(e, "%llu-%llu:%n", &a, &b, &n) != 2) break;
            e += n;
            for (;;) {
                size_t len = strcspn(e, "+,");
                std::string item(e, len), id = item;
                float value = 1;
                if (size_t c = item.find(':'); c != std::string::npos) { id = item.substr(0, c); value = (float)atof(item.c_str() + c + 1); }
                int p = input_map::pad_from_id(id);
                if (p > 0) out.push_back({a, b, p, value});
                else LOG("[overlay] TPHD_TEST_PAD: unknown controller input %s", id.c_str());
                e += len;
                if (*e != '+') break;
                e++;
            }
            if (*e != ',') break;
            e++;
        }
        return out;
    }();
    const uint64_t f = render::frame_count();
    for (const Hold& h : holds)
        if (f >= h.from && f <= h.to) v[h.pad] = std::max(v[h.pad], h.value);
}

void read_controller() {
    std::copy(std::begin(U.values), std::end(U.values), std::begin(U.prev));
    if (g_no_host) {
        std::fill(std::begin(U.values), std::end(U.values), 0.0f);
#ifndef TPHD_SDL_HOST
        if (getenv("TPHD_TEST_PAD")) { test_pad(U.values); poll_controller_shortcuts(U.values); }
#endif
        return;
    }
    input::host_controller_values(U.values);
    if (ext::text_input()) {
        // a platform keyboard of a text field (text_entry::field) has the controller: the inputs held
        // there stay from the menu until each one is released, as from the game (release_gate.h)
        static ReleaseGate keyboard_gate;
        keyboard_gate.filter(U.values, text_entry::field_active());
    }
    using namespace input_map;
#ifndef TPHD_SDL_HOST
    // The AppKit host still supplies controller state on its render path.
    poll_controller_shortcuts(U.values);
#endif
}

// ---------------------------------------------------------------- widgets
using widgets::help;
using widgets::note;
using widgets::radio;
using widgets::check;
using widgets::selectable;
void heading(const char* text) {
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.95f, 0.85f, 1.0f));
    ImGui::SeparatorText(text);
    ImGui::PopStyleColor();
}
void warn(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void warn(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.80f, 0.35f, 1.0f));
    ImGui::TextWrappedV(fmt, ap);
    ImGui::PopStyleColor();
    va_end(ap);
}

bool combo(const char* label, int* current, const char* items) {
#ifndef __ANDROID__
    return ImGui::Combo(label, current, items);
#else
    const char* preview = items;
    for (int i = 0; i < *current && *preview; ++i) preview += strlen(preview) + 1;
    bool changed = false;
    if (ImGui::BeginCombo(label, preview)) {
        int index = 0;
        for (const char* item = items; *item; item += strlen(item) + 1, ++index) {
            const bool selected = index == *current;
            if (selectable(item, selected)) { *current = index; changed = true; }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    return changed;
#endif
}

// ---------------------------------------------------------------- tabs
void refresh_slots(bool force) {
    double t = now_s();
    if (!force && U.slots_time >= 0 && t - U.slots_time < 0.5) return;
    U.slots_time = t;
    for (int i = 1; i <= ss::kSlots; i++) U.slots[i] = ss::slot_info(i);
    for (int i = 1; i <= crashrec::kAutoSlots; i++) U.autos[i] = crashrec::auto_info(i);
}

void tab_saves() {
    refresh_slots(false);
    std::string msg = ss::last_message();
    if (!msg.empty()) note("%s", msg.c_str());
    heading("Save states");
    note("A save state is the whole running game, restored exactly (large, contains game data: never share it). "
         "In game, F2..F6 load slots 1 to 5 and Shift+F2..F6 save them (F1 opens this menu).");
    if (ImGui::BeginTable("slots", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Slot", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Saved");
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed);
        for (int i = 1; i <= ss::kSlots; i++) {
            const ss::SlotInfo& s = U.slots[i];
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("Slot %d", i);
            ImGui::TableNextColumn();
            if (!s.used) ImGui::TextDisabled("empty");
            else {
                std::string d = s.when + (s.area.empty() ? "" : "  -  " + s.area);
                if (!s.compatible) d += "  (incompatible)";
                ImGui::TextUnformatted(d.c_str());
            }
            ImGui::TableNextColumn();
            if (ImGui::Button("Save")) {
                ss::request_save(i);
                U.slots_time = -1;
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(!s.used || !s.compatible);
            if (ImGui::Button("Load")) {
                ss::request_load(i);
                set_open(false);
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    // bug reports: the save folder, never a state
    static double copiedAt = -10;
    if (ImGui::Button("Copy save for bug report")) {
        std::string text = ss::bug_report_text();
        hostui::post([text] { hostui::set_clipboard(text); });
        copiedAt = ImGui::GetTime();
    }
    if (ImGui::GetTime() - copiedAt < 2.0) {
        ImGui::SameLine();
        ImGui::TextDisabled("Copied");
    }
    help("Copies the path of your save folder: attach its files to the bug report.");
    note("States folder: %s", ss::states_dir().c_str());
    heading("Crash Recovery");
    bool on;
    if (check("Crash Recovery (automatic state every few minutes)", crashrec::enabled(), &on)) crashrec::set_enabled(on);
    help("Saves the game into automatic states in the background and records the controller input since the latest "
         "one. After a crash, the crash log says how to load it. Saving freezes the game for a moment.");
    for (int i = 1; i <= crashrec::kAutoSlots; i++) {
        const crashrec::AutoInfo& a = U.autos[i];
        ImGui::PushID(100 + i);
        ImGui::BeginDisabled(!a.used);
        if (ImGui::Button("Load")) {
            crashrec::request_load(i);
            set_open(false);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        if (a.used) ImGui::Text("Automatic state %d:  %s%s%s", i, a.when.c_str(), a.area.empty() ? "" : "  -  ", a.area.c_str());
        else ImGui::TextDisabled("Automatic state %d:  empty", i);
        ImGui::PopID();
    }
}

std::string performance_device() {
    std::string device = render::device();
#ifdef __APPLE__
    if (!render::vulkan()) device += ", driver: " + reporthdr::os_description();
#endif
#ifdef __ANDROID__
    const auto driver = gfxvk::drivers::active_name();
    if (!driver.empty()) device += " (" + driver + ")";
#endif
    return device.empty() ? "GPU/driver: n/a" : device;
}

std::string performance_report() {
    float sum = 0, worst = 0;
    for (float f : U.frame_ms) { sum += f; worst = std::max(worst, f); }
    char frame[180];
    snprintf(frame, sizeof frame, "Output FPS %.1f (average %.1f), render interval %.2f ms (worst %.2f), average logic steps/s %.1f\n",
             U.fps, g_average.fps, sum / 120.0f, worst, g_average.logic);
    std::string report = std::string(frame);
#if TPHD_DECOMP
    if (const std::string t60line = g_t60_rate.line(); !t60line.empty()) report += t60line + "\n";
#endif
    report += perf::summary();
    report += render_objects::line() + "\n";  // live shaders/pipelines, memory mappings (render_objects.h)
    report += dynres::status() + "\n";
#ifdef __ANDROID__
    report += android_telemetry() + "\n";
#endif
    report += "CPU time is thread running time per output frame. GPU submission intervals may include stalls; not GPU load.\n";
    report += bgshaders::report_line();  // Shader compile level: draws left out, waits
    report += rprof::report_section();  // the detailed sections, or a line on how to turn them on
    // which build, system, GPU and rendering-path switches (report_header.h)
    reporthdr::Info h;
    h.version = build::version();
    h.commit = build::commit();
    h.variant = build::variant();
    h.os = reporthdr::os_description();
    h.gpu = performance_device();
    h.renderer = render::api_name(render::active());
    h.host = hostui::name();
    h.fps = framegen::requested() ? "60 fps (generated)" : interp::mode() == 1 ? std::to_string(interp::fps()) + " fps interpolation" : "30 fps";
    if (interp::mode() == 1) h.keepGameSpeed = interp::paced_interpolation();  // at that rate
    h.scale = hostui::res_scale();
#ifdef TPHD_HAS_VULKAN
    if (render::vulkan()) {
        h.bufferCache = gfxvk::buffer_cache_enabled();
        h.submissionPool = int(gfxvk::submission_pool_slots());
        h.overrides = reporthdr::vulkan_overrides([](const char* n) -> const char* { return getenv(n); });
    }
#endif
    if (const int g = motion::settings().source; g != motion::kOff) h.gyro = motion::source_id(g);
    reporthdr::Display d;
    d.hz = interp::display_hz();
    d.overridden = interp::display_hz_overridden();
    d.requestedHz = interp::requested_display_hz();
    interp::display_hz_seen(&d.seenLo, &d.seenHi);
    // the drawn rate: frame interpolation's (capped to the display) or the original 30
    d.fps = interp::mode() == 1 ? interp::output_fps() : 30;
    h.display = reporthdr::display_line(d);
    report = reporthdr::format(h) + report;
    return report;
}

// Graphics > Shader cache. Left out with a platform backend (gfx/renderer_ext.h), which keeps its own
// shader caches: the rebuild request and the template export work on Metal's and Vulkan's.
static void shader_cache_section() {
    heading("Shader cache");
    static bool rebuildFailed = false;
    if (ImGui::Button("Rebuild shader cache"))
        rebuildFailed = !shaderprebuild::request_rebuild();
    if (rebuildFailed) note("Could not save the request. Check that the settings folder is writable.");
    else if (shaderprebuild::requested()) note(shaderprebuild::setup_hint());
    help(shaderprebuild::setup_hint());
}

void tab_graphics() {
    if (!render::platform()) shader_cache_section();
#ifdef __ANDROID__
    heading("GPU driver (Snapdragon / Adreno)");
    note("Active: %s", gfxvk::drivers::active_name().c_str());
    auto driver_action = [](auto fn) { hostui::post([fn] { try { fn(); } catch (const std::exception& e) { LOG("[vulkan driver] %s", e.what()); } }); };
    if (ImGui::Button("Install driver ZIP...")) driver_action([] { gfxvk::drivers::request_install(); });
    auto selected = gfxvk::drivers::selection();
    if (radio("System driver", selected.empty())) driver_action([] { gfxvk::drivers::select(""); });
    for (const auto& driver : gfxvk::drivers::installed()) {
        ImGui::PushID(driver.id.c_str());
        auto id = driver.id;
        if (radio((driver.name + " " + driver.version).c_str(), selected == id))
            driver_action([id] { gfxvk::drivers::select(id); });
        ImGui::SameLine();
        if (ImGui::Button("Remove")) driver_action([id] { gfxvk::drivers::remove(id); });
        ImGui::PopID();
    }
    note("%s", gfxvk::drivers::message().c_str());
    help("Driver changes take effect on restart. An unfinished first 120-frame probe selects the system driver on the next start.");
#endif
    if (render::can_choose()) {
        heading("Renderer (takes effect after a restart)");
        for (render::Api a : {render::Api::Metal, render::Api::Vulkan}) {
            std::string label = a == render::Api::Vulkan ? "Vulkan (MoltenVK)" : "Metal";
            if (a == render::active()) label += "  - in use";
            if (radio(label.c_str(), render::preferred() == a, render::compiled(a)))
                post_changed([a] { render::set_preferred(a); });
            ImGui::SameLine();
        }
        ImGui::NewLine();
        if (!render::fallback_reason().empty()) note("This start: %s", render::fallback_reason().c_str());
        if (render::restart_pending()) {
            note("The game uses %s after a restart. Progress since your last save is lost.", render::api_name(render::preferred()));
            if (ImGui::Button("Restart now")) hostui::post([] { render::restart(); });
        }
    }
    heading("Frame rate");
    int m = interp::mode(), f = interp::fps();
#if TPHD_DECOMP
    // the decomp build's true logic (t60/t60.h): its own choices below; every other choice returns to 30 logic steps
    const int tn = t60::requested_n();
    static constexpr auto logic30 = [] { interp::set_true_logic(1); };
#else
    constexpr int tn = 1;
    static constexpr auto logic30 = [] {};
#endif
    // 60 fps (generated, framegen.h): Vulkan only; one choice with the others (picking another clears it)
    const bool genShown = framegen::available(), gen = genShown && m == 0 && framegen::chosen(), genFixed = framegen::env_override();
    if (radio("30 fps (original)", m == 0 && !gen && tn <= 1)) post_changed([] { logic30(); interp::set_mode(0); framegen::set_chosen(false); });
    for (int r : {40, 60, 120, 240}) {
        ImGui::SameLine();
        char label[16];
        snprintf(label, sizeof label, "%d fps", r);
        if (radio(label, m == 1 && f == r && tn <= 1))
            post_changed([r] { logic30(); framegen::set_chosen(false); interp::set_fps(r); interp::set_mode(1); });
    }
    help("40, 60, 120 and 240 fps: frame interpolation. The game logic keeps its 30 steps a second, and the\n"
         "frames in between are drawn blended (1 in-between frame per step at 60 fps, 3 at 120 fps,\n"
         "7 at 240 fps). The display shows at most its refresh rate: higher choices draw that many.\n"
         "40 fps draws 4 frames for every 3 steps (1 in-between frame per 3 steps), for 40, 80 and\n"
         "120 Hz screens (a Steam Deck set to 40 Hz or 80 Hz, phones with a 120 Hz panel).");
    if (genShown) {
        if (radio("60 fps (generated, experimental)", gen && tn <= 1, !genFixed))
            post_changed([] { logic30(); interp::set_mode(0); framegen::set_chosen(true); });
        help("The game runs at its own 30 fps, and every other frame is made on the graphics chip from the\n"
             "frame before it: the picture moves on by half the camera's last step (and objects by half of\n"
             "their own), while the HUD stays where it is. Costs much less than frame interpolation, so it\n"
             "holds 60 where the processor cannot draw 60 frames. Moving edges can look less exact than\n"
             "real frames. Not with fast forward or stereo 3D (the real 30 frames are shown then).");
        if (genFixed) note("Set by TPHD_FRAMEGEN for this start.");
    }
#if TPHD_DECOMP
    if (radio("60 fps (true logic)", tn == 2)) post_changed([] { interp::set_true_logic(2); });
    ImGui::SameLine();
    if (radio("120 fps (true logic, experimental)", tn == 4)) post_changed([] { interp::set_true_logic(4); });
    help("True logic (this build only): the game itself runs 60 (or 120) steps a second instead of 30,\n"
         "and every frame is drawn from its own step. Takes effect at once (with the next frame). Events,\n"
         "messages, menus and stage changes still run at 30 steps. 120 needs a 120 Hz display and a fast\n"
         "computer (experimental).");
    if (t60::n_from_env()) note("Set by TPHD_T60_STEPS for this start (not saved).");
#endif
    // the display's refresh rate, and what the chosen rate draws on it (interp::output_fps)
    if (const int hz = interp::display_hz(); hz > 0) {
        const int out = interp::output_fps();
        if (m == 1 && f == 40 && !interp::pacing::even_on_display(40, hz))
            note("Your display: %d Hz. 40 fps needs a 40, 80 or 120 Hz screen: here each frame stays on\n"
                 "screen for 1 or 2 refreshes in turn (uneven motion). Choose 30 or 60 fps, or set the\n"
                 "screen to 40, 80 or 120 Hz.", hz);
        else if (m == 1 && out < f)
            note("Your display: %d Hz. %d fps needs a %d Hz display; %d fps are drawn (the display cannot show more).", hz, f, f, out);
        else if (m == 1 && f > hz + 2)
            note("Your display: %d Hz. Frames beyond %d a second are drawn but not shown (presentation without vsync).", hz, hz);
        else
            note("Your display: %d Hz", hz);
    } else if (m == 1 && f > 60) {
        note("Display refresh rate unknown: %d fps are drawn; frames beyond the display's rate are not shown.", f);
    }
    if (m == 1) {
        bool paced;
        if (check("Keep game speed (recommended)", interp::paced_interpolation(), &paced, !getenv("TPHD_INTERP_PACED")))
            post_changed([paced] { interp::set_paced_interpolation(paced); });
        help("When the computer cannot draw all frames, skip in-between frames instead of slowing the\n"
             "whole game down. The performance overlay shows how many are drawn.\n"
             "Off: every logic step waits for all of its frames, so if the frame target is not reached\n"
             "(e.g. 120/240 fps at a high internal resolution) the whole game runs in slow motion.\n"
             "Saved separately for 40/60 fps (off by default; on by default on Android and Windows on ARM)\n"
             "and 120/240 fps (on by default).");
        if (!interp::paced_interpolation())
            note("Off: if this computer cannot reach %d fps, the whole game slows down (the performance\n"
                 "overlay then shows fewer than 30 logic steps/s). Turn it on to keep the game's speed.", interp::fps());
    }
#ifdef TPHD_DECOMP_FAST
    // decomp build, fast mode: cheap in-between frames + c2 as one set (cheapib/render_replay.h; saved, read at start)
    {
        static bool renderReplay = cheapib::render_replay::chosen();
        const bool fixed = getenv("TPHD_RENDER_REPLAY") != nullptr;
        bool on;
        if (check("Faster rendering (replays unchanged draws)", renderReplay, &on, !fixed)) {
            renderReplay = on;
            hostui::post([on] { hostui::set("renderReplay", on ? "1" : "0"); });
        }
        help("Applies after restarting the game. On by default. With 40-240 fps, the frames between two game\n"
             "steps replay the step's draws and update only what moves, instead of drawing everything again,\n"
             "and no more of them are planned than the GPU can draw in time: faster, steadier rendering (on a\n"
             "phone at 120 fps about a quarter less render time, up to a tenth more frames, fewer late frames).\n"
             "Needs the Vulkan renderer and \"Record graphics on a second thread\" (Advanced; on by default\n"
             "on phones).");
        if (fixed) note("Set by TPHD_RENDER_REPLAY for this start.");
        else if (renderReplay != cheapib::render_replay::chosen()) note("Restart the game to apply.");
        else if (const char* why = cheapib::render_replay::inactive_reason()) note("%s", why);
    }
#endif
#ifdef __ANDROID__
    // the heat guard exists on Android only (platform/perf_hint.cpp); TPHD_HEAT_GUARD wins and is not saved
    {
        const int hg = heat_guard::choice.load();
        const bool editable = !heat_guard::env_override();
        ImGui::TextUnformatted("Heat guard");
        static const char* const hgNames[] = {"Normal", "Relaxed", "Off"};
        for (int i = heat_guard::kNormal; i <= heat_guard::kOff; i++) {
            ImGui::SameLine();
            char label[24];
            snprintf(label, sizeof label, "%s##heatguard", hgNames[i]);
            if (radio(label, hg == i, editable)) post_changed([i] { heat_guard::choice = i; });
        }
        help("When the device gets hot, 60 fps pauses until it cools down. Relaxed and Off keep 60 fps\n"
             "longer, but the device may slow down or get warm. Normal suits this device; Relaxed waits\n"
             "longer on any device; Off never pauses 60 fps for heat.");
    }
#endif
    // debug only, not saved (gx2::uncapped)
    bool unc;
    if (check("Uncapped (debug: the game runs too fast)", gx2::uncapped(), &unc)) hostui::post([unc] { gx2::set_uncapped(unc); });
    help("Debug only, to see how many frames a second this computer can draw: no frame limit and no\n"
         "vsync. The game counts frames, so it runs faster than normal. The frame rate is in the window\n"
         "title and the performance overlay. Not saved. (With frame interpolation and Keep game speed\n"
         "on, the game logic still keeps 30 steps a second.)");

    heading("Internal resolution");
    static const float scales[] = {0.5f, 2.0f / 3.0f, 1.0f, 4.0f / 3.0f, 1.5f, 2.0f};
    static const char* const names[] = {"0.5x  (960x540)", "0.67x  (1280x720)", "1x  (1920x1080)", "1.33x  (2560x1440)",
                                        "1.5x  (2880x1620)", "2x  (3840x2160)"};
    float cur = hostui::res_scale();
    for (int i = 0; i < 6; i++) {
        if (i) flow::next(flow::check(names[i]));
        float s = scales[i];
        if (radio(names[i], std::fabs(cur - s) < 0.01f)) post_changed([s] { hostui::set_res_scale(s); });
    }

    heading("Dynamic resolution");
    {
        static const float mins[] = {0.0f, 0.75f, 0.5f};
        static const char* const dnames[] = {"Off##dynres", "Down to 75%##dynres", "Down to 50%##dynres"};
        const float dm = dynres::min_factor();
        for (int i = 0; i < 3; i++) {
            if (i) ImGui::SameLine();
            const float m = mins[i];
            if (radio(dnames[i], std::fabs(dm - m) < 0.01f, !dynres::min_from_env()))
                post_changed([m] { dynres::set_min(m); hostui::set("dynResMin", m > 0 ? std::to_string(m) : "0"); });
        }
        help("Lowers the internal resolution while the graphics chip cannot keep up with the frame rate, down to\n"
             "the chosen share of it, and raises it again when there is room. The picture is softer while it is\n"
             "lower. Helps where the graphics chip is the limit (phones, older computers at a high resolution);\n"
             "when the processor is the limit, the resolution stays.");
        if (dynres::on()) note("%s", dynres::status().c_str());
    }

    heading("Aspect ratio");
    int am = aspect::mode();
    for (int i = aspect::kOriginal; i <= aspect::k32x9; i++) {
        if (i) flow::next(flow::check(aspect::mode_name(i)));
        if (radio(aspect::mode_name(i), am == i)) post_changed([i] { aspect::set_mode(i); });
    }

#if defined(TPHD_HAS_VULKAN) && defined(TPHD_HDR_OUTPUT)
    if(render::vulkan()) {
        heading("HDR output");
        note("HDR expands the game's SDR picture; it cannot recover clipped lighting. Highlight expansion controls the HDR effect. For an SDR comparison, use Gamma 2.2, exposure 0 and highlight expansion 0. SDR screenshots remain SDR.");
        // On XWayland the saved HDR choice applies from the next start (it falls back to SDR now).
        const bool restart=hdr::waylandAfterRestart.load();
        const bool chosen=hdr::enabled.load()||(restart&&hdr::fellBackToSdr.load());
        if(radio("SDR",!chosen))post_changed([] {hdr::enabled=false;hdr::fellBackToSdr=false;hostui::set("hdrEnabled","0");});
        ImGui::SameLine();
        // Report the active swapchain; Auto prefers scRGB (backend.cpp make_swapchain).
        const bool pq=hdr::enabled.load()?hdr::pqOutput.load():!hdr::scrgbSupported.load()&&hdr::pqSupported.load();
        const bool display=hdr::displayEnabled.load(),formatOk=hdr::formatSupported.load();
        if(radio(restart?"HDR (after restart)":pq?"HDR (HDR10 PQ)":"HDR (scRGB)",chosen,
                 restart||hdr::selectable(hdr::kWindowsHost,display,formatOk)))
            post_changed([] {hdr::enabled=true;hdr::fellBackToSdr=false;hostui::set("hdrEnabled","1");});
        if(restart)note("The game is running through XWayland, which has no HDR. Choose HDR and restart the game to use Wayland.");
        else {
            if(hdr::fellBackToSdr.load())note("HDR is unavailable on this display. Using SDR output.");
#ifdef _WIN32
            // Issue #593: Windows' own HDR state for this window's monitor (DXGI), not SDL's flag. HDR stays
            // selectable whenever the GPU offers an HDR format; Windows shows it as SDR until HDR is on.
            switch(hdr::availability_note(display,formatOk)) {
            case hdr::Note::NoFormat: note("Your GPU driver offers neither scRGB nor HDR10 output for this window, so HDR can't be chosen."); break;
            case hdr::Note::DisplayOff:
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.80f, 0.35f, 1.0f));
                ImGui::TextWrapped("Windows reports HDR off for the display this window is on. You can still choose HDR, but it "
                                   "will look like SDR until \"Use HDR\" is turned on for this display in Settings > System > Display.");
                ImGui::PopStyleColor();
                break;
            case hdr::Note::None: break;
            }
#else
            if(!hdr::displayEnabled.load())note("Enable HDR in your compositor for the display containing this window.");
            else if(!hdr::formatSupported.load())note("This Vulkan surface supports neither scRGB nor HDR10 PQ output.");
#endif
        }
        auto slider=[](const char* label,const char* key,std::atomic<float>& setting,float lo,float hi,const char* fmt) {
            float v=setting.load();ImGui::SetNextItemWidth(260);
            if(ImGui::SliderFloat(label,&v,lo,hi,fmt,ImGuiSliderFlags_AlwaysClamp)) {
                auto* dst=&setting;
                post_changed([dst,v,lo,hi,key] {hdr::set(*dst,v,lo,hi);hostui::set(key,std::to_string(v));});
            }
        };
        if(hdr::enabled.load() && hdr::format.load()!=0 &&
           ((hdr::format.load()==1 && hdr::pqOutput.load()) || (hdr::format.load()==2 && !hdr::pqOutput.load())))
            note(hdr::pqOutput.load()?"scRGB is unavailable on this surface. Using HDR10 (PQ).":"HDR10 (PQ) is unavailable on this surface. Using scRGB.");
        ImGui::BeginDisabled(!hdr::enabled.load());
        int curve=hdr::sdrCurve.load();
        if(combo("SDR curve in HDR",&curve,"Gamma 2.2\0Gamma 2.4\0sRGB\0"))
            post_changed([curve] {hdr::sdrCurve=curve;hostui::set("hdrSdrCurve",std::to_string(curve));});
        help("How the game's picture is turned into HDR. Gamma 2.2 matches most monitors in SDR; try 2.4 for a darker, TV-like look; sRGB is the old setting.");
        int format=hdr::format.load();
        if(combo("HDR format",&format,"Auto\0scRGB\0HDR10 (PQ)\0"))
            post_changed([format] {hdr::format=format;hostui::set("hdrFormat",std::to_string(format));});
        help("Which HDR signal is sent to the display. Auto is best for most setups.");
        slider("Paper white","hdrPaperWhite",hdr::paperWhite,80,500,"%.0f nits");
        help("Brightness of normal whites, including the HUD. The value that matches SDR depends on your desktop; see docs/hdr.md.");
        bool autoPeak=hdr::peakAuto.load();
        if(ImGui::Checkbox("Automatic peak brightness",&autoPeak))
            post_changed([autoPeak] {hdr::peakAuto=autoPeak;hostui::set("hdrPeakAuto",autoPeak?"1":"0");});
        help("Recommended. Uses the peak reported by your display or desktop. Turn it off if the value shown looks wrong. Your manual value is kept.");
        if(autoPeak) {
            ImGui::Text("Peak brightness: %.0f nits",hdr::parameters().peak);
            if(!hdr::valid_automatic_peak(hdr::paperWhite.load(),hdr::headroom.load()))
#ifdef _WIN32
                note("The display reports no peak brightness above the Windows SDR content brightness. Auto uses "
                     "1025 nits; disable Auto to set Peak manually.");
#else
                note("HDR headroom is unavailable. Auto uses 1025 nits; disable Auto to set Peak manually.");
#endif
        }
        else {
            slider("Peak brightness","hdrPeak",hdr::peak,200,4000,"%.0f nits");
            help("The brightest the game can go. Only needed with Automatic peak brightness off.");
        }
        slider("Exposure","hdrExposure",hdr::exposure,-3,3,"%+.2f EV");
        help("Makes the whole picture brighter or darker. Keep it at 0 to match SDR.");
        slider("Highlight expansion","hdrHighlights",hdr::highlights,0,1,"%.2f");
        help("This controls the HDR effect. At 0, HDR aims to match SDR. Higher values brighten highlights beyond normal white. Try 0.15-0.30.");
        slider("Settings menu brightness","hdrMenuWhite",hdr::menuWhite,80,500,"%.0f nits");
        help("Brightness of this settings menu only. It does not change the game's picture.");
        ImGui::EndDisabled();
    }
#endif
    heading("Effects");
    bool v;
    if (check("16x anisotropic filtering", render::aniso(), &v, render::feature_available(render::kFeatureAniso)))
        post_changed([v] { render::set_aniso(v); });
    flow::next(flow::check("Edge smoothing (FXAA)"), 30);
    if (check("Edge smoothing (FXAA)", render::fxaa(), &v, render::feature_available(render::kFeatureFXAA)))
        post_changed([v] { render::set_fxaa(v); });

    heading("Texture sharpness");
    for (int s = 0; s < look::kSharpnessModes; s++) {
        if (s) flow::next(flow::check(look::sharpness_name(s)));
        if (radio(look::sharpness_name(s), look::sharpness() == s, render::feature_available(render::kFeatureLodBias)))
            post_changed([s] { look::set_sharpness(s); });
    }
    help("Finer texture detail at a distance and at an angle (not with MoltenVK). Sharpest can shimmer in motion.");

    heading("Bloom");
    for (int b = 0; b < look::kBloomModes; b++) {
        if (b) flow::next(flow::check(look::bloom_name(b)));
        if (radio(look::bloom_name(b), look::bloom() == b)) post_changed([b] { look::set_bloom(b); });
    }
    help("The glow around bright areas, strongest in the Twilight. Reduced halves it.");
    if (check("Show the HUD", look::hud(), &v)) post_changed([v] { look::set_hud(v); });
    help("Hearts, rupees, the buttons and the map icon. Menus and messages always show.");

    heading("Distant fog");
    for (int f = 0; f < look::kBloomModes; f++) {
        if (f) flow::next(flow::check(look::bloom_name(f)));
        if (radio(look::bloom_name(f), look::fog() == f)) post_changed([f] { look::set_fog(f); });
    }
    help("The haze over far land, which takes on the sky's color. Reduced halves it.");

    heading("Shader compiling");
    // background_shaders.h: what a draw does while its shader compiles (off / fast)
    {
        static const char* const names[] = {"Shader compile: Off (exact)", "Fast (not exact)"};
        static const char* const tips[] = {
            "Default. Frames wait for their shaders, so pictures are complete, but a first visit to a place can "
            "stutter. (Metal waits up to 25 ms per frame, then leaves that object out for a moment.)",
            "Fast: smoother first visits, objects, shadows or effects may be missing for a moment. Anything the "
            "game reads back or keeps (photos, snapshots) still waits."};
        const bool env = bgshaders::env_override() != nullptr;
        const bgshaders::Level shown = env ? bgshaders::level() : bgshaders::requested();
        for (int i = 0; i < bgshaders::kLevels; i++) {
            if (i) flow::next(flow::check(names[i]));
            if (radio(names[i], shown == i, !env)) {
                const auto l = bgshaders::Level(i);
                bgshaders::set_level(l);  // applies to the next draw
                hostui::post([l] { hostui::set(bgshaders::kSettingKey, bgshaders::level_value(l)); });
            }
            help(tips[i]);
        }
        if (env) note("TPHD_BG_SHADERS=%s is set for this start and takes precedence.", bgshaders::env_override());
    }
#if defined(TPHD_HAS_VULKAN) && !defined(__ANDROID__)
    if (render::vulkan()) {
        heading("GPU (Vulkan)");
        const bool env = gfxvk::device_from_env();
        if (radio("Automatic", gfxvk::device_setting().empty(), !env))
            post_changed([] { gfxvk::set_device_setting(""); });
        for (size_t i = 0; i < gfxvk::device_inventory.size(); ++i) {
            const auto& gpu = gfxvk::device_inventory[i];
            ImGui::PushID(int(i));
            const auto label = gpu.name + " (" + gpu.type + ")";
            if (radio(label.c_str(), gfxvk::device_setting() == gpu.identity, !env && gpu.usable())) {
                const auto identity = gpu.identity;
                post_changed([identity] { gfxvk::set_device_setting(identity); });
            }
            if (!gpu.usable()) note("%s", gpu.unavailable.c_str());
            ImGui::PopID();
        }
        note("GPU changes apply after a restart. Currently using %s.", gfxvk::active_device.c_str());
#ifndef _WIN32
        if (ImGui::Button("Restart now##gpu")) hostui::post([] { render::restart(); });
#endif
        if (env) note("TPHD_VK_DEVICE=%s takes precedence for this start.", getenv("TPHD_VK_DEVICE"));
        if (!gfxvk::device_fallback.empty()) note("%s", gfxvk::device_fallback.c_str());
    }
#endif
    heading("Presentation (Vulkan)");
#ifdef TPHD_HAS_VULKAN
    {
        const bool vk = render::vulkan(), env = gfxvk::present_mode_from_env();
        static const char* const names[] = {"Vsync (smooth)", "Low latency", "Off (may tear)"};
        static const char* const tips[] = {"FIFO: every frame waits for the display's refresh; no tearing (default)",
                                           "MAILBOX: the newest finished frame is shown at the next refresh; no tearing, less delay",
                                           "IMMEDIATE: frames are shown at once; lowest delay, may tear"};
        // the mode in use: the setting, or vsync when this driver does not offer it
        const int in_use = gfxvk::present_mode_offered(gfxvk::present_mode()) ? gfxvk::present_mode() : gfxvk::kPresentFifo;
        for (int i = 0; i < gfxvk::kPresentModes; i++) {
            if (i) ImGui::SameLine();
            const bool offered = gfxvk::present_mode_offered(i);
            if (radio(names[i], in_use == i, vk && !env && offered)) post_changed([i] { gfxvk::set_present_mode(i); });
            if (vk && !offered) help("not offered by this driver");
            else help(tips[i]);
        }
        if (!vk) note("Used by the Vulkan renderer only (Metal always presents with vsync).");
        else if (env) note("TPHD_VK_PRESENT_MODE=%s is set for this start and takes precedence.", getenv("TPHD_VK_PRESENT_MODE"));
        else {
            std::string missing;
            for (int i = 1; i < gfxvk::kPresentModes; i++)
                if (!gfxvk::present_mode_offered(i)) missing += std::string(missing.empty() ? "" : ", ") + names[i];
            if (!missing.empty()) note("Not offered by this driver: %s.", missing.c_str());
        }
    }
#else
    ImGui::BeginDisabled();
    radio("Vsync (smooth)", true);
    ImGui::EndDisabled();
    note("This build has no Vulkan renderer.");
#endif
    heading("Overlay");
    {
        int mode = int(perf_mode());
        if (combo("Performance overlay", &mode, "Off\0Minimal (one line: fps, frame time)\0Full\0"))
            set_perf_mode(PerfOverlay(mode));
        help("Minimal: one small line in the top-left corner with the frame rate, the frame time and the render "
             "thread's CPU time per frame (R). Full: frame times, averages, CPU and GPU times and a graph. The "
             "Performance overlay shortcut (Shortcuts tab) cycles through Off, Minimal, Full.");
    }
    if (ImGui::Button("Reset performance averages")) { g_average.reset(); perf::reset(); interp::reset_display_hz_seen(); }
    // the render-thread profiler (render_prof.h): its report is the detailed part of the performance report
    if (check("Detailed performance profiling", rprof::requested(), &v, !rprof::env_override())) {
        rprof::set_requested(v);  // applied at the next frame
        hostui::post([v] { hostui::set(rprof::kSettingKey, v ? "1" : "0"); });
    }
    if (rprof::env_override()) note("TPHD_PROFILE=%s is set for this start and takes precedence.", rprof::env_override());
    else help("Adds timings, uploads and draw classes to Copy performance report. Takes effect at once; the first "
              "report is ready a few seconds later. Costs a little speed, so leave it off unless you send a "
              "performance report. Off by default.");
    // the render-thread profiler's latest report (render_prof.h), for performance bug reports
    if (ext::features().clipboard) {
        static double copiedAt = -10;
        if (ImGui::Button("Copy performance report")) {
            std::string report = performance_report();
            hostui::post([report] { hostui::set_clipboard(report); });
            copiedAt = ImGui::GetTime();
        }
        if (ImGui::GetTime() - copiedAt < 2.0) {
            ImGui::SameLine();
            ImGui::TextDisabled("Copied");
        }
        help("Where the renderer spends its time over the last few seconds, as text for a bug report");
    }
#ifdef TPHD_HAS_VULKAN
    heading("Advanced");
    // Vulkan commands recorded and submitted on a worker thread (gfx/vulkan/record_worker.h)
#ifdef TPHD_VK_SMOOTH
    // (on for phones and the Steam Deck, gfx/vulkan/smooth_defaults.h)
    static const bool recordWorkerDefault = gfxvk::smooth_defaults::record_worker();
#else
    constexpr bool recordWorkerDefault = false;  // gfx/vulkan/record_worker.h record_worker_default()
#endif
    static bool recordWorker = [] { std::string value; return hostui::get("vkRecordWorker", value) ? value == "1" : recordWorkerDefault; }();
    if (check("Record graphics on a second thread", recordWorker, &v, !getenv("TPHD_VK_RECORD_WORKER"))) {
        recordWorker = v;
        hostui::post([v] { hostui::set("vkRecordWorker", v ? "1" : "0"); });
    }
#ifdef TPHD_VK_SMOOTH
    help(recordWorkerDefault
         ? "Applies after restarting the game. Hands the graphics work to a second CPU thread, which raises the "
           "frame rate on this device. Uses a little more CPU and battery. On by default here."
         : "Applies after restarting the game. Hands the graphics work to a second CPU thread. This can raise "
           "the frame rate on devices whose CPU holds it back (phones, handhelds). On other computers it can "
           "make frame times less even (more short hitches). Uses a little more CPU and battery. Off by default.");
    // Smooth frame pacing (gfx/vulkan/smooth_defaults.h, display_timing.h): phones and the Steam Deck
    if (gfxvk::smooth_defaults::device()) {
        static bool smoothPacing = [] { std::string value; return !hostui::get("vkSmoothPacing", value) || value != "0"; }();
        if (check("Smooth frame pacing", smoothPacing, &v, !getenv("TPHD_VK_DISPLAY_PACING"))) {
            smoothPacing = v;
            hostui::post([v] { hostui::set("vkSmoothPacing", v ? "1" : "0"); });
        }
        help("Applies after restarting the game. Each frame asks the screen for its own refresh, so frames reach the "
             "screen evenly (fewer short hitches at 60 fps). Shows frames about one refresh later. Needs a display "
             "driver that can time frames (VK_GOOGLE_display_timing); without it nothing changes. On by default.");
    }
#else
    help("Applies after restarting the game. Hands the graphics work to a second CPU thread. This can raise "
         "the frame rate on devices whose CPU holds it back (phones, handhelds). On other computers it can "
         "make frame times less even (more short hitches). Uses a little more CPU and battery. Off by default.");
#endif
    static bool forceVertexFallback = [] { std::string value; return hostui::get("vkVertexFallback", value) && value == "1"; }();
    if (check("Force RGB vertex fallback", forceVertexFallback, &v, !getenv("TPHD_VK_VERTEX_FALLBACK"))) {
        forceVertexFallback = v;
        hostui::post([v] { hostui::set("vkVertexFallback", v ? "1" : "0"); });
    }
    help("Applies after restarting the game. Splits RGB vertex inputs for driver troubleshooting.");
    // issue #207 driver troubleshooting (gfx/vulkan/vertex_format_policy.h VertexDiagnostics)
    struct Diagnostic { const char* label; const char* key; const char* env; const char* tip; };
    static const Diagnostic diagnostics[] = {
        {"Convert vertices on the CPU", "vkCpuVertices", "TPHD_VK_CPU_VERTICES",
         "Applies after restarting the game. Byte swap and format conversion of the game's vertices run on the "
         "CPU instead of the vertex shader (slower; for driver troubleshooting)."},
        {"Full precision in shaders", "vkFullPrecision", "TPHD_VK_FULL_PRECISION",
         "Applies after restarting the game. Removes reduced-precision hints from every shader (driver troubleshooting)."},
        {"No vertex reuse", "vkNoVertexReuse", "TPHD_VK_NO_VERTEX_REUSE",
         "Applies after restarting the game. Copies and binds every vertex buffer in full for every draw "
         "(slower; for driver troubleshooting)."},
    };
    static bool diagnosticOn[3] = {};
    static bool diagnosticRead = false;
    if (!diagnosticRead) {
        diagnosticRead = true;
        for (int i = 0; i < 3; ++i) { std::string value; diagnosticOn[i] = hostui::get(diagnostics[i].key, value) && value == "1"; }
    }
    static int cpuMode = [] { std::string value; hostui::get("vkCpuVertices", value);
        return value == "1" ? 1 : value == "0" ? 2 : 0; }();
    ImGui::BeginDisabled(getenv("TPHD_VK_CPU_VERTICES") != nullptr);
    if (ImGui::Combo("Convert vertices on the CPU", &cpuMode, "Automatic\0On (all)\0Off\0")) {
        const std::string value = cpuMode == 1 ? "1" : cpuMode == 2 ? "0" : "auto";
        hostui::post([value] { hostui::set("vkCpuVertices", value); });
    }
    ImGui::EndDisabled();
    help("Applies after restarting. Automatic converts only what PowerVR GPUs decode wrongly (32-bit byte-swapped data). On converts every attribute; Off disables it.");
    if (ImGui::TreeNode("Vertex conversion diagnostics")) {
        static int cpuClass = [] { std::string value; hostui::get("vkCpuVertexClasses", value);
            const char* names[] = {"", "none", "swap16", "swap32", "snorm", "scaled", "3comp", "unaligned", "integer", "unorm", "all"};
            for (int i = 0; i < 11; ++i) if (value == names[i]) return i;
            return 0; }();
        ImGui::BeginDisabled(cpuMode != 0 || getenv("TPHD_VK_CPU_VERTICES") || getenv("TPHD_VK_CPU_VERTEX_CLASSES"));
        if (ImGui::Combo("CPU conversion class", &cpuClass,
            "Driver default\0None\0Swap16\0Swap32\0SNORM\0Scaled integers\0Three components\0Unaligned offset\0Integer\0UNORM\0All\0")) {
            const char* names[] = {"", "none", "swap16", "swap32", "snorm", "scaled", "3comp", "unaligned", "integer", "unorm", "all"};
            const std::string value = names[cpuClass];
            hostui::post([value] { hostui::set("vkCpuVertexClasses", value); });
        }
        ImGui::EndDisabled();
        help("For driver testing. Use Automatic above, select one class, then restart. The log records the active classes.");
        ImGui::TreePop();
    }
    for (int i = 1; i < 3; ++i) {
        if (check(diagnostics[i].label, diagnosticOn[i], &v, !getenv(diagnostics[i].env))) {
            diagnosticOn[i] = v;
            const char* key = diagnostics[i].key;
            hostui::post([key, v] { hostui::set(key, v ? "1" : "0"); });
        }
        help(diagnostics[i].tip);
    }
#endif
    heading("Bug reports");
#ifdef __ANDROID__
    // off at every start: the save files go along only when the player ticks it for this share
    static bool share_saves = false;
    const bool saves = share_saves;
    if (ImGui::Button("Share log")) hostui::post([saves] {
        auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
        auto activity = static_cast<jobject>(SDL_GetAndroidActivity());
        if (!env || !activity) return;
        auto cls = env->GetObjectClass(activity);
        auto method = env->GetMethodID(cls, "shareLogWithSaves", "(Z)V");
        if (method) env->CallVoidMethod(activity, method, jboolean(saves));
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteLocalRef(cls);
        env->DeleteLocalRef(activity);
    });
    check("Include my save files", share_saves, &share_saves);
    help("Adds your save file (with every name replaced by \"Link\") and your Picto Box photos to the shared log, so a "
         "problem with a save can be reproduced. Off unless you tick it.");
#endif
    // read once at start-up (main.cpp start_log_file); TPHD_LOG_FILE decides when set
    static bool logFile = [] { std::string v;
#ifdef __ANDROID__
        return !hostui::get("logFile", v) || v != "0";
#else
        return hostui::get("logFile", v) && v == "1";
#endif
    }();
    if (check("Write a log file", logFile, &v, !getenv("TPHD_LOG_FILE"))) {
        logFile = v;
        hostui::post([v] { hostui::set("logFile", v ? "1" : "0"); });
    }
#ifdef __ANDROID__
    help("Logging is on by default. Share the current and previous run after reproducing a bug. "
         "User paths are removed; each log stops at 64 MiB. Changes apply on the next start.");
#else
    help("From the next start: captures/tphd.log in the game's data folder (the previous run's is kept as "
         "tphd-previous.log), with your user paths removed. Turn it on before reproducing a bug and attach "
         "the file to the bug report.");
#endif
}

// Both previews use the exact same geometry as the host compositor.
static gfx::Box pip_tv_box() {
    float x = 0, y = 0, w = 1, h = 1;
    gfx::main_picture(&x, &y, &w, &h);
    const ImVec2 ds = ImGui::GetIO().DisplaySize;
    return {x * ds.x, y * ds.y, w * ds.x, h * ds.y};
}
// Dragging and the D-pad place the picture freely (#221): passing over a preset never catches it.
static void pip_move(gfx::Box tv, float x, float y) {
    gfx::pip_set_position(gfx::pip_place(tv, gfx::g_drc_aspect, gfx::g_pip_size, x, y));
}
// The nine preset targets in the diagram: large enough to see and to hit with a finger.
static float pip_target_radius() { return std::max(7.0f, ImGui::GetFontSize() * 0.5f); }
static void pip_diagram() {
    const gfx::Box screen = pip_tv_box();
    const float w = std::min(320.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const gfx::Box tv{origin.x, origin.y, w, w * screen.h / screen.w};
    ImGui::InvisibleButton("Placement diagram", ImVec2(tv.w, tv.h), ImGuiButtonFlags_EnableNav);
    const bool active = ImGui::IsItemActive(), focused = ImGui::IsItemFocused();
    auto b = gfx::pip_box(tv, gfx::g_drc_aspect, gfx::g_pip_size, gfx::pip_position());
    const float radius = pip_target_radius();
    // A press only becomes a drag once the pointer moves past ImGui's drag threshold. A press that is
    // released without dragging is a click/tap: on a preset target it snaps there, elsewhere outside the
    // picture it moves the picture's centre to that point.
    static ImVec2 offset;
    static bool pointer = false, dragged = false, grabbed = false;
    if (ImGui::IsItemActivated()) {
        pointer = ImGui::GetCurrentContext()->ActiveIdSource == ImGuiInputSource_Mouse;
        dragged = false;
        const ImVec2 m = ImGui::GetIO().MousePos;
        grabbed = m.x >= b.x && m.x <= b.x + b.w && m.y >= b.y && m.y <= b.y + b.h;
        offset = grabbed ? ImVec2(m.x - b.x - b.w / 2, m.y - b.y - b.h / 2) : ImVec2(0, 0);
    }
    if (active && pointer && ImGui::IsMouseDown(0) && ImGui::IsMouseDragging(0))
        dragged = true;
    if (active && pointer && dragged) {
        const auto m = ImGui::GetIO().MousePos;
        pip_move(tv, (m.x - offset.x - tv.x) / tv.w, (m.y - offset.y - tv.y) / tv.h);
    }
    if (ImGui::IsItemDeactivated()) {
        if (pointer && !dragged) {
            const ImVec2 m = ImGui::GetIO().MouseClickedPos[0];
            const int a = gfx::pip_target_at(tv, m.x, m.y, radius * 1.5f);
            if (a >= 0)
                gfx::pip_set_position({a, gfx::g_pip_x, gfx::g_pip_y});
            else if (!grabbed)
                pip_move(tv, (m.x - tv.x) / tv.w, (m.y - tv.y) / tv.h);
        }
        pointer = dragged = false;
        hostui::post([] { hostui::save_pip_position(); });
    }
    if (focused) {
        for (auto key :
             {ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadDpadDown,
              ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_UpArrow, ImGuiKey_DownArrow})
            ImGui::SetKeyOwner(key, ImGui::GetItemID(), ImGuiInputFlags_LockThisFrame);
        auto pressed = [](ImGuiKey key) {
            return ImGui::IsKeyPressed(key, ImGuiInputFlags_Repeat, ImGui::GetItemID());
        };
        float dx = 0, dy = 0;
        if (pressed(ImGuiKey_GamepadDpadLeft) || pressed(ImGuiKey_LeftArrow))
            dx = -0.01f;
        if (pressed(ImGuiKey_GamepadDpadRight) || pressed(ImGuiKey_RightArrow))
            dx = 0.01f;
        if (pressed(ImGuiKey_GamepadDpadUp) || pressed(ImGuiKey_UpArrow))
            dy = -0.01f;
        if (pressed(ImGuiKey_GamepadDpadDown) || pressed(ImGuiKey_DownArrow))
            dy = 0.01f;
        if (dx || dy) {
            pip_move(tv, (b.x - tv.x + b.w / 2) / tv.w + dx, (b.y - tv.y + b.h / 2) / tv.h + dy);
            hostui::post([] { hostui::save_pip_position(); });
        }
    }
    b = gfx::pip_box(tv, gfx::g_drc_aspect, gfx::g_pip_size, gfx::pip_position());
    auto *d = ImGui::GetWindowDrawList();
    d->AddRectFilled(origin, ImVec2(tv.x + tv.w, tv.y + tv.h), IM_COL32(18, 28, 36, 255));
    d->AddRect(origin, ImVec2(tv.x + tv.w, tv.y + tv.h),
               focused ? IM_COL32(255, 210, 80, 255) : IM_COL32(180, 190, 200, 255));
    d->AddRectFilled(ImVec2(b.x, b.y), ImVec2(b.x + b.w, b.y + b.h),
                     IM_COL32(75, 180, 220, int(255 * gfx::g_pip_opacity)));
    d->AddRect(ImVec2(b.x, b.y), ImVec2(b.x + b.w, b.y + b.h), IM_COL32(235, 245, 255, 255));
    // Targets on top of the picture, so they stay visible at large sizes; the chosen preset is filled.
    const int anchor = gfx::g_pip_anchor;
    for (int a = 0; a < gfx::kPipCustom; ++a) {
        ImVec2 c;
        gfx::pip_target_centre(tv, a, &c.x, &c.y);
        d->AddCircleFilled(c, radius, a == anchor ? IM_COL32(255, 210, 80, 235) : IM_COL32(18, 28, 36, 170));
        d->AddCircle(c, radius, a == anchor ? IM_COL32(255, 240, 200, 255) : IM_COL32(220, 230, 240, 230), 0,
                     std::max(1.5f, radius * 0.22f));
    }
    note("Drag to place the picture anywhere. Click or tap a circle to snap it to that spot. "
         "Focus the diagram and use the D-pad to move.");
}
static void pip_live_drag() {
    if (!gfx::g_pip_preview)
        return;
    const auto tv = pip_tv_box();
    const auto b = gfx::pip_box(tv, gfx::g_drc_aspect, gfx::g_pip_size, gfx::pip_position());
    ImGui::SetNextWindowPos(ImVec2(b.x, b.y));
    ImGui::SetNextWindowSize(ImVec2(b.w, b.h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing;
    ImGui::Begin("##pip_live_drag", nullptr, flags);
    ImGui::InvisibleButton("##drag", ImVec2(b.w, b.h));
    static ImVec2 offset;
    if (ImGui::IsItemActivated()) {
        const auto m = ImGui::GetIO().MousePos;
        offset = ImVec2(m.x - b.x - b.w / 2, m.y - b.y - b.h / 2);
    }
    if (ImGui::IsItemActive() && ImGui::IsMouseDown(0)) {
        const auto m = ImGui::GetIO().MousePos;
        pip_move(tv, (m.x - offset.x - tv.x) / tv.w, (m.y - offset.y - tv.y) / tv.h);
    }
    if (ImGui::IsItemDeactivated())
        hostui::post([] { hostui::save_pip_position(); });
    ImGui::GetForegroundDrawList(ImGui::GetMainViewport())->AddRect(ImVec2(b.x, b.y), ImVec2(b.x + b.w, b.y + b.h), IM_COL32(255, 220, 90, 255),
                                            0, 1.5f);
    ImGui::End();
    ImGui::PopStyleVar();
}

// One slider per value; the bounds hold for mouse, touch, controller and ImGui's Ctrl+click typing.
static void pip_percent(const char* label, float value, float minimum, float maximum, void (*save)(float)) {
    const int lo = int(std::lround(minimum * 100)), hi = int(std::lround(maximum * 100));
    int percent = std::clamp(int(std::lround(value * 100)), lo, hi);
    if (ImGui::SliderInt(label, &percent, lo, hi, "%d%%", ImGuiSliderFlags_AlwaysClamp))
        hostui::post([percent, save] { save(percent / 100.0f); });
}

void tab_display() {
    bool v;
    heading("GamePad screen");
#ifdef __ANDROID__
    if (check("Swap TV and GamePad displays", hostui::displays_swapped(), &v))
        hostui::post([v] { hostui::set_displays_swapped(v); });
#endif
    // Offer separate-window mode while Android has a usable display, including
    // when its surface has been released.
    const int mode = hostui::drc_mode();
    if (hostui::drc_modes() >= 4) {
        static const char* const modes[] = {"Separate window", "Picture-in-picture", "Automatic picture-in-picture", "Off", "GamePad only"};
        if (ImGui::BeginCombo("View", modes[mode])) {
            for (int i=0; i<5; ++i) {
                if (hostui::drc_mode_offered(i) && ImGui::Selectable(modes[i],mode==i))
                    hostui::post([i] { hostui::set_drc_mode(i); });
            }
            ImGui::EndCombo();
        }
        if (mode == 0)
            note("Gaming Mode shows one window at a time. A separate GamePad window may make the game picture blurry.");
        if (mode == 2)
            note("TP HD does not report its GamePad screen yet: the automatic picture-in-picture stays hidden.");
        if (mode == 4)
            note("Only the GamePad picture. In the game, Minus switches to Off-TV "
                 "Play (the game on the GamePad).");
    }
    if (check(mode == 2 ? "Pin GamePad picture-in-picture" : "Show GamePad screen", hostui::drc_shown(), &v,
              hostui::drc_available() && (gfx::g_second_display_available ||
                  !(hostui::drc_modes() >= 4 && (mode == 3 || mode == 4)))))
        hostui::post([v] { hostui::show_drc(v); });
    if (hostui::drc_modes() >= 4 && (mode == 1 || mode == 2 || mode == 3)) {
        bool eligible = true;
#ifdef __ANDROID__
        eligible = !gfx::g_has_drc_window;
#endif
        if (eligible && ImGui::CollapsingHeader("Picture-in-picture placement", ImGuiTreeNodeFlags_DefaultOpen)) {
            gfx::g_pip_preview = true;
            static const char *const names[] = {"Top left",     "Top centre",   "Top right",   "Centre left",
                                                "Centre",       "Centre right", "Bottom left", "Bottom centre",
                                                "Bottom right", "Custom"};
            if (ImGui::BeginCombo("Position", names[hostui::pip_anchor()])) {
                for (int i = 0; i < 10; ++i)
                    if (ImGui::Selectable(names[i], hostui::pip_anchor() == i))
                        hostui::post([i] { hostui::set_pip_anchor(i); });
                ImGui::EndCombo();
            }
            pip_diagram();
            pip_percent("Size (%)", hostui::pip_size(), gfx::kPipSizeMin, gfx::kPipSizeMax, hostui::set_pip_size);
            pip_percent("Opacity (%)", hostui::pip_opacity(), gfx::kPipOpacityMin, gfx::kPipOpacityMax,
                        hostui::set_pip_opacity);
            note("The game picture previews changes while this section is open.");
        }
    }
    heading("Window");
    if (check("Full screen", hostui::fullscreen(), &v))
        hostui::post([v] { hostui::set_fullscreen(v); });
#ifndef __ANDROID__ // always full screen there
    help(!strcmp(hostui::name(), "AppKit") ? "The TV window (Cmd+F); remembered for the next start"
                                           : "The TV window (F11 or Alt+Enter); remembered for the next start");
#endif
#ifdef __ANDROID__
    heading("Interface");
    int uiSize = g_ui_size;
    if (combo("UI size", &uiSize, "Automatic\0Small\0Medium\0Large\0"))
        hostui::post([uiSize] {
            g_ui_size = uiSize;
            hostui::set("uiSize", std::to_string(uiSize));
        });
    help("Automatic sizes Settings for your screen: more compact on a phone, larger on a tablet or handheld, "
         "with every button at least 7 mm tall. Small, Medium and Large set the size yourself.");
    heading("Touch controls");
    int touchMode = gfx::g_touch_buttons;
    if (combo("Touch buttons", &touchMode, "Automatic\0Always show\0Hide\0"))
        hostui::post([touchMode] {
            gfx::g_touch_buttons = touchMode;
            hostui::set("touchButtons", std::to_string(touchMode));
        });
    help("Automatic hides the floating buttons while a controller is connected. "
         "Tap near the top-left corner to reveal them for five seconds.");
    if (check("On-screen controls", gfx::g_touch_controls, &v))
        hostui::post([v] {
            gfx::g_touch_controls = v;
            hostui::set("touchControls", v ? "1" : "0");
        });
    {
        // touch_style.h; the same options as the item menu's settings page (game_settings.cpp)
        const touch_style::Options to = touch_options::get();
        auto apply = [](touch_style::Options o) { hostui::post([o] { touch_options::set(o); }); };
        int style = to.style;
        if (combo("Touch style", &style, "Classic\0Flexible\0")) { auto o = to; o.style = style; apply(o); }
        help("Flexible (the default): a stick appears where your thumb lands, the left half moves Link and "
             "the right half turns the camera. Classic: sticks and buttons stay where the layout puts them. "
             "Hold the controller button (top left) to edit the layout of either style.");
        const bool flexible = to.style == touch_style::Flexible;
        if (!flexible) ImGui::BeginDisabled();
        int right = to.right;
        if (combo("Right half", &right, "Swipe camera\0Camera stick\0")) { auto o = to; o.right = right; apply(o); }
        if (check("Show sticks", to.show_sticks, &v)) { auto o = to; o.show_sticks = v; apply(o); }
        help("Off: the floating sticks work without being drawn.");
        if (!flexible) ImGui::EndDisabled();
        if (check("Left stick follows the thumb", to.follow, &v)) { auto o = to; o.follow = v; apply(o); }
        help("When your thumb slides past the stick's edge, the stick comes along, so a short slide back is enough.");
        if (!flexible || to.right != touch_style::RightSwipe) ImGui::BeginDisabled();
        float speed = to.swipe_speed * 100.0f, boat = to.swipe_boat;
        if (ImGui::SliderFloat("Swipe speed", &speed, mods::camera_swipe::kSpeedMin * 100, mods::camera_swipe::kSpeedMax * 100,
                               "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
            auto o = to; o.swipe_speed = std::round(speed / 5.0f) * 0.05f; apply(o);
        }
        if (ImGui::SliderFloat("Swipe speed on the boat", &boat, mods::camera_swipe::kBoatMin, mods::camera_swipe::kBoatMax,
                               "%.2fx", ImGuiSliderFlags_AlwaysClamp)) {
            auto o = to; o.swipe_boat = std::round(boat * 20.0f) / 20.0f; apply(o);
        }
        help("Swiping turns the camera this much faster while Link sails. The telescope and other "
             "first-person views keep the normal speed.");
        if (!flexible || to.right != touch_style::RightSwipe) ImGui::EndDisabled();
    }
    // the context buttons (mods/context_touch.cpp, touch_play.h): each applies at once
    if (check("Context buttons", mods::context_buttons_on(), &v)) hostui::post([v] { mods::set_context_buttons_on(v); });
    help("Only the buttons that do something now show, with the game's own word or item on them (Open, Lift, "
         "Speak, the bow...); the game's button display is hidden then. A golden ring shows when A offers "
         "something new. Off: every button always shows. The Classic style always shows every button.");
    if (!mods::context_buttons_on()) ImGui::BeginDisabled();
    if (check("Link in the button pictures", link_poses::enabled(), &v)) hostui::post([v] { link_poses::set_enabled(v); });
    help("A small picture of Link in the pose of the action shows on the button: jumping on Jump, a sword swing on the "
         "sword, crouching on Crouch. It is drawn from your own game files when the game starts. Off: the game's words only.");
    if (!mods::context_buttons_on()) ImGui::EndDisabled();
    if (check("Items by tap", mods::item_tap_on(), &v)) hostui::post([v] { mods::set_item_tap_on(v); });
    help("A tap on the bow, boomerang, hookshot or grappling hook takes it out and keeps it aimed; each tap "
         "then shoots, B puts it away. Off: hold the button as on the Wii U.");
    if (!mods::item_tap_on()) ImGui::BeginDisabled();
    if (check("Only aiming buttons while aiming", mods::aim_only_on(), &v)) hostui::post([v] { mods::set_aim_only_on(v); });
    help("While an item is aimed only its button (shoot), B, ZL and ZR show, so a stray tap can't lose the aim.");
    if (!mods::item_tap_on()) ImGui::EndDisabled();
    if (check("Put away the sword and the Deku Leaf", mods::auto_put_away_on(), &v)) hostui::post([v] { mods::set_auto_put_away_on(v); });
    help("The sword goes back 5 seconds after the last swing or step, the Deku Leaf once Link stands still. "
         "Only while you play by touch: with a controller they stay out until you put them away.");
    {
        int zl = mods::zl_latch_mode();
        if (combo("ZL tapped", &zl, "Holds nothing\0Locks on until tapped; lets go after a defeat\0Locks on until tapped; next target after a defeat\0"))
            hostui::post([zl] { mods::set_zl_latch_mode(zl); });
        help("A tap on ZL with a target in reach keeps the lock until the next tap. When the enemy is defeated "
             "it lets go (default), or locks the next enemy in reach. A tap with no target turns the camera "
             "behind Link, as in the game.");
    }
#endif
    heading("Picture scaling");
    static const char *const f[] = {"Smooth", "Sharp", "Integer scale (pixel exact)"};
    const bool fok = hostui::scale_filter_available();
    for (int i = 0; i < 3; i++) {
        if (i)
            flow::next(flow::check(f[i]));
        if (radio(f[i], hostui::scale_filter() == i, fok))
            hostui::post([i] { hostui::set_scale_filter(i); });
    }
    help("Smooth blends the game's pixels. Sharp is pixel perfect: each rendered pixel shows as a crisp block of the "
         "same size at any window size, with no bars. Integer scale uses whole-number sizes only and leaves a border. "
         "While dynamic resolution has lowered the resolution, the picture is scaled smoothly.");

}



void restart_notice_frame(bool) {}

// The one-time native code confirmation (packages.h confirm_native): asked before enable() for each
// native package the player has not confirmed; Cancel (also B) leaves everything disabled.
struct NativeConfirm {
    std::string id, name;                                // the package the player is enabling
    std::vector<std::pair<std::string, std::string>> native;  // what needs confirming (it, dependencies)
    bool open_now = false;
};
void native_confirm_dialog(NativeConfirm& c, std::string& error) {
    using namespace mods::packages;
    const char* title = "Native code##native_confirm";
    if (c.open_now) { ImGui::OpenPopup(title); c.open_now = false; }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    bool answered = c.native.empty(), accept = false;
    if (!answered) {
        std::string names;
        for (size_t i = 0; i < c.native.size(); i++)
            names += (i == 0 ? "" : i + 1 == c.native.size() ? " and " : ", ") + c.native[i].second;
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28);
        ImGui::TextWrapped("%s %s native code. It runs with the game's full permissions and can do anything a program "
                           "on your computer can. Only enable mods from sources you trust.",
                           names.c_str(), c.native.size() == 1 ? "contains" : "contain");
        if (c.native.size() > 1 || c.native[0].first != c.id) note("Enabling %s also enables these packages.", c.name.c_str());
        note("You won't be asked again for this version of the mod.");
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        accept = ImGui::Button("Enable", ImVec2(120, 0));
        ImGui::SameLine();
        answered = ImGui::Button("Cancel", ImVec2(120, 0)) || accept;
        ImGui::SetItemDefaultFocus();  // keyboard and controller start on Cancel
        if (controller_pressed(input_map::kPadB)) { answered = true; accept = false; g_pad_b_used = true; }
    }
    if (accept) {
        bool ok = true;
        for (const auto& [id, name] : c.native) ok = ok && confirm_native(id, error);
        if (ok) enable(c.id, true, error);
    }
    if (answered) {
        c = NativeConfirm{};
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void package_controls() {
    using namespace mods::packages;
    static std::string error;
    static NativeConfirm confirm;
    // debug: TPHD_TEST_MOD_ENABLE=<package id> ticks that package's checkbox once in test runs (the
    // confirmation then shows for unconfirmed native code)
    static const char* test_enable = g_no_host ? getenv("TPHD_TEST_MOD_ENABLE") : nullptr;
    static char source[1024] = {}, new_profile[65] = {};
    static std::mutex picker_mutex;
    static std::string picked;
    {
        std::lock_guard guard(picker_mutex);
        if (!picked.empty()) { snprintf(source, sizeof source, "%s", picked.c_str()); picked.clear(); }
    }
    heading("Profiles");
    auto current = current_profile();
    if (ImGui::BeginCombo("Active profile", current.c_str())) {
        for (const auto& name : profiles())
            if (ImGui::Selectable(name.c_str(), name == current)) select_profile(name, error);
        ImGui::EndCombo();
    }
    ImGui::InputText("New profile", new_profile, sizeof new_profile);
    ImGui::SameLine();
    if (ImGui::Button("Clone current") && create_profile(new_profile, error)) new_profile[0] = 0;
    static std::string delete_choice;
    auto saved_profiles = profiles();
    if (delete_choice == current || std::find(saved_profiles.begin(), saved_profiles.end(), delete_choice) == saved_profiles.end()) delete_choice.clear();
    if (delete_choice.empty()) for (const auto& name : saved_profiles) if (name != current) { delete_choice = name; break; }
    if (ImGui::BeginCombo("Delete profile", delete_choice.empty() ? "No inactive profile" : delete_choice.c_str())) {
        for (const auto& name : saved_profiles) if (name != current && ImGui::Selectable(name.c_str(), name == delete_choice)) delete_choice = name;
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(delete_choice.empty());
    if (ImGui::Button("Delete selected")) { if (delete_profile(delete_choice, error)) delete_choice.clear(); }
    ImGui::EndDisabled();
    note("Your active profile is protected from deletion.");
    heading("Installed packages");
    note("Install a local package, a content/ mod folder or ZIP, or a Cemu graphic pack.");
    if (ImGui::Button("Choose package…")) hostui::choose_mod_source(false, [](std::string path) {
        std::lock_guard guard(picker_mutex); picked = std::move(path);
    });
    ImGui::SameLine();
    if (ImGui::Button("Choose folder…")) hostui::choose_mod_source(true, [](std::string path) {
        std::lock_guard guard(picker_mutex); picked = std::move(path);
    });
    ImGui::SetNextItemWidth(-140);
    ImGui::InputText("Package path", source, sizeof source);
    if (ImGui::Button("Install package")) install(source, error);
    ImGui::SameLine();
    if (ImGui::Button("Refresh packages")) refresh(error);
    auto path = directory();
    if (!path.empty()) note("Mods folder: %s", path.c_str());
    if (!error.empty()) ImGui::TextWrapped("%s", error.c_str());
    auto installed = list();
    if (installed.empty()) note("No external packages installed.");
    for (const auto& mod : installed) {
        ImGui::PushID(mod.id.c_str());
        bool on = mod.enabled;
        bool toggled = ImGui::Checkbox("##package_enabled", &on);
        if (test_enable && mod.id == test_enable) { toggled = on = true; test_enable = nullptr; }
        if (toggled) {
            auto native = on ? unconfirmed_native(mod.id) : decltype(unconfirmed_native(mod.id)){};
            if (native.empty()) enable(mod.id, on, error);
            else confirm = {mod.id, mod.name, std::move(native), true};
        }
        ImGui::SameLine();
        if (installed.size() == 1) ImGui::SetNextItemOpen(true, ImGuiCond_Once);
        bool expanded = ImGui::TreeNode("details", "%s · %s", mod.name.c_str(), mod.version.c_str());
        if (expanded) {
            note("%s · %s", mod.kind == "native" ? "Native mod" : mod.kind == "cemu" ? "Cemu graphics / shader pack" : mod.kind == "content" ? "Model / texture / UI replacement" : "Mod package",
                 mod.pending_restart ? "Restart required" : mod.active ? "Active" : mod.enabled ? "Waiting for game update" : "Disabled");
            if (mod.kind == "native" && mod.compatible)
                note(mod.native_confirmed ? "Runs native code with the game's permissions (you confirmed this version)."
                                          : "Runs native code with the game's permissions. Enabling it asks you to confirm first.");
            if (!mod.author.empty()) note("By %s", mod.author.c_str());
            ImGui::TextWrapped("%s", mod.description.c_str());
            if (!mod.reason.empty()) ImGui::TextWrapped("%s", mod.reason.c_str());
            if (!mod.status.empty()) ImGui::TextWrapped("%s", mod.status.c_str());
            for (const auto& dependency : mod.dependencies) note("Requires %s", dependency.c_str());
            for (const auto& conflict : mod.conflicts) note("Conflicts with %s", conflict.c_str());
            for (const auto& option : mod.options) {
                ImGui::PushID(option.id.c_str());
                if (option.type == "bool") {
                    bool value = option.value.boolean;
                    if (ImGui::Checkbox(option.name.c_str(), &value)) configure(mod.id, option.id, value, error);
                } else if (option.type == "number") {
                    double value = option.value.number;
                    if (ImGui::SliderScalar(option.name.c_str(), ImGuiDataType_Double, &value,
                                            &option.minimum, &option.maximum, "%.3f"))
                        configure(mod.id, option.id, value, error);
                } else if (option.type == "enum") {
                    if (ImGui::BeginCombo(option.name.c_str(), option.value.text.c_str())) {
                        for (const auto& choice : option.choices)
                            if (ImGui::Selectable(choice.c_str(), choice == option.value.text))
                                configure(mod.id, option.id, choice, error);
                        ImGui::EndCombo();
                    }
                } else {
                    char value[1025]; snprintf(value, sizeof value, "%s", option.value.text.c_str());
                    if (ImGui::InputText(option.name.c_str(), value, sizeof value, ImGuiInputTextFlags_EnterReturnsTrue))
                        configure(mod.id, option.id, std::string(value), error);
                }
                if (!option.description.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", option.description.c_str());
                ImGui::PopID();
            }
            if(mod.restart_required) note("Changes apply on the next game start. Active files stay loaded until exit.");
            ImGui::BeginDisabled(mod.enabled || mod.active);
            if (ImGui::Button("Remove package")) remove(mod.id, error);
            ImGui::EndDisabled();
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    native_confirm_dialog(confirm, error);
}

// The Warp menu mod: an area, then one of its places as the map select lists them (stage, room, entrance, story layer)
void warp_controls() {
    static int area = 0, place = 0;
    const auto& groups = warp::groups();
    if (groups.empty()) return ImGui::TextDisabled("The map select's data was not found in the game files.");
    area = std::clamp(area, 0, (int)groups.size() - 1);
    if (ImGui::BeginCombo("Area", groups[area].name.c_str())) {
        for (int i = 0; i < (int)groups.size(); i++)
            if (ImGui::Selectable(groups[i].name.c_str(), i == area)) area = i, place = 0;
        ImGui::EndCombo();
    }
    const auto& places = groups[area].places;
    place = std::clamp(place, 0, (int)places.size() - 1);
    const auto label = [](const warp::Place& p) {
        char s[96];
        snprintf(s, sizeof s, "%s, room %d, entrance %d%s", p.stage.c_str(), p.room, p.point,
                 p.layer < 0 ? "" : (", layer " + std::to_string(p.layer)).c_str());
        return std::string(s);
    };
    if (ImGui::BeginCombo("Place", label(places[place]).c_str())) {
        for (int i = 0; i < (int)places.size(); i++) {
            ImGui::PushID(i);
            if (ImGui::Selectable(label(places[i]).c_str(), i == place)) place = i;
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::BeginDisabled(!ld32(0x1014B5B0));  // no Link: not playing a file
    if (ImGui::Button("Warp")) warp::go(places[place]);
    ImGui::EndDisabled();
}

// The Boss rush mod: its start, and where it is
void boss_rush_controls() {
    ImGui::BeginDisabled(!ld32(0x1014B5B0));  // no Link: not playing a file
    if (ImGui::Button("Start the boss rush")) mods::boss_rush::start();
    ImGui::EndDisabled();
    if (const std::string s = mods::boss_rush::status(); !s.empty()) {
        ImGui::SameLine();
        ImGui::TextUnformatted(s.c_str());
    }
}

// Built-in mods (mods/builtin.h): a switch each, and their options, kept in the active profile
void builtin_controls() {
    static std::string error;
    heading("Built-in mods");
    for (const auto& mod : mods::builtin::catalogue()) {
        ImGui::PushID(mod.id.c_str());
        bool on = mods::builtin::on(mod.id);
        const bool turned_on = ImGui::Checkbox("##builtin_on", &on) && mods::builtin::set_on(mod.id, on, error) && on;
        ImGui::SameLine();
        if ((mod.id == "warp" || mod.id == "boss-rush") && on)  // their controls
            ImGui::SetNextItemOpen(true, turned_on ? ImGuiCond_Always : ImGuiCond_Once);
        if (ImGui::TreeNode("details", "%s", mod.name.c_str())) {
            ImGui::TextWrapped("%s", mod.description.c_str());
            for (const auto& option : mod.options) {
                const int current = mods::builtin::choice(mod.id, option.id);
                if (ImGui::BeginCombo(option.name.c_str(), option.choices[current].c_str())) {
                    for (int i = 0; i < (int)option.choices.size(); i++)
                        if (ImGui::Selectable(option.choices[i].c_str(), i == current)) mods::builtin::set_choice(mod.id, option.id, i, error);
                    ImGui::EndCombo();
                }
            }
            if (mod.id == "warp" && on) warp_controls();
            if (mod.id == "boss-rush" && on) boss_rush_controls();
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (!error.empty()) ImGui::TextWrapped("%s", error.c_str());
}

void tab_mods() {
    heading("Mod manager");
    note("Built-in mods and mod packages, saved in the active profile.");
    if (ImGui::Button("Disable all mods")) hostui::post([] { mods::packages::disable_all(); });
    builtin_controls();
    package_controls();
}

void tab_shortcuts() {
    using namespace input_map;
    static int capture_hold = 0;
    auto m = current();
    note("Tap a controller button, or hold one and press another. Right-click to clear; Delete, Backspace or X clears the focused binding. Home is listed under Settings. Select used as a hold button is reserved for combinations.");
    if (ImGui::Button("Reset to defaults")) {
        m.shortcuts = shortcut_defaults();
        m.pad[kScreenshot] = kPadNone;
        set_current(m);
        U.cap_action = -1; g_capturing_keys = false; capture_hold = 0;
    }
    if (U.cap_action >= kActionCount) {
        int a = U.cap_action - kActionCount;
        int code = g_capture_key.exchange(-2);
        bool done = false;
        if (U.cap_col < 2 && code >= 0 && code < kInputCount && code != kVK_Shift && code != kVK_RightShift &&
            code != kVK_Control && code != kVK_RightControl && code != kVK_Option && code != kVK_RightOption &&
            code != kVK_Command && code != kVK_RightCommand) {
            m.shortcuts[a].keys[U.cap_col] = {code, g_capture_mods.load() & 15};
            done = true; set_current(m);
        }
        if (U.cap_col == 2 && !done) {
            // Wait for the button that activated the UI to be released before capturing a hold.
            // (BindingCapture: each input against its resting value; one held at the start counts
            // once let go and pressed again)
            int& hold = capture_hold;
            const int pressed = U.binding_capture.poll(U.values);
            if (pressed > 0 && !hold) hold = pressed;
            if (hold && !U.binding_capture.down(U.values, hold)) {
                m.shortcuts[a].hold = kPadNone; m.shortcuts[a].button = hold;
                if (a == kPhoto) m.pad[kScreenshot] = kPadNone;
                set_current(m); done = true; hold = 0;
            }
            if (hold) for (int p = 1; p < kPadCount; ++p) if (p != hold && U.binding_capture.down(U.values, p)) {
                m.shortcuts[a].hold = hold; m.shortcuts[a].button = p;
                if (a == kPhoto) m.pad[kScreenshot] = kPadNone;
                set_current(m); done = true; hold = 0; break;
            }
            if (done) hold = 0;
        }
        if (done || now_s() - U.cap_started > 15) { U.capture_completed = true; U.cap_action = -1; g_capturing_keys = false; capture_hold = 0; g_pad_b_used = true; }
        else note(U.cap_col == 2 ? "Tap a controller button, or hold one and press another." : "Press a key or mouse button with optional modifiers.");
    }
    if (ImGui::BeginTable("shortcut bindings", 4, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch, 1.4f);
        ImGui::TableSetupColumn("Key"); ImGui::TableSetupColumn("Alternate"); ImGui::TableSetupColumn("Controller");
        ImGui::TableHeadersRow();
        std::string group;
        for (int a = 0; a < kShortcutCount; ++a) {
            if (group != shortcut_info(a).group) {
                group = shortcut_info(a).group;
                ImGui::TableNextRow(); ImGui::TableNextColumn(); ImGui::TextUnformatted(group.c_str());
            }
            ImGui::PushID(a); ImGui::TableNextRow(); ImGui::TableNextColumn();
            const bool conflict = shortcut_conflict(m, a);
            if (conflict) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0.45f, 0.3f, 1));
            ImGui::TextWrapped("%s%s", shortcut_info(a).name, conflict ? " (conflict)" : "");
            if (conflict) ImGui::PopStyleColor();
            for (int col = 0; col < 3; ++col) {
                ImGui::TableNextColumn(); ImGui::PushID(col);
                const auto& b = m.shortcuts[a];
                std::string label = col < 2 ? shortcut_key_label(b.keys[col]) :
                    b.hold ? "Hold " + std::string(pad_short_label(b.hold)) + " + " + pad_short_label(b.button) :
                    b.button ? std::string(pad_short_label(b.button)) :
                    a == kPhoto && m.pad[kScreenshot] ? std::string(pad_short_label(m.pad[kScreenshot])) + " (legacy)" : "Unbound";
                if (U.cap_action == kActionCount + a && U.cap_col == col) label = "Press...";
                if (ImGui::Button((label + "###shortcut_binding").c_str(), ImVec2(-FLT_MIN, 0)) && U.cap_action < 0) {
                    U.cap_action = kActionCount + a; U.cap_col = col; U.cap_started = now_s();
                    U.binding_capture.reset(); capture_hold = 0; g_capture_key = -2; g_shortcut_capture = true; g_capturing_keys = true;
                }
                if (binding_clear_requested(U.cap_action >= 0 || U.capture_completed)) {
                    if (col < 2) m.shortcuts[a].keys[col] = {};
                    else { m.shortcuts[a].hold = m.shortcuts[a].button = 0; if (a == kPhoto) m.pad[kScreenshot] = 0; }
                    if (settings_reachable(m)) set_current(m);
                    U.cap_action = -1; g_capturing_keys = false; capture_hold = 0;
                }
                ImGui::PopID();
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

// P6: per-controller bindings, the setup and its offer (see controller_setup_frame below)
std::mutex g_offer_mu;
std::vector<std::pair<std::string, std::string>> g_offers;  // guid, name: offers waiting for the menu
// (made on first use: a State holds a Mapping, which tests that include this file without input_map
// must not construct at start-up)
controller_setup::State& setup_state() {
    static controller_setup::State s;
    return s;
}
std::atomic<bool> g_setup_opened_menu{false};  // the offer opened Settings: closing the setup closes it
bool g_setup_capture = false;
controller_setup::Displacing g_displace;
bool g_details_open = false;
bool g_edit_controller = false;  // the Controls tab edits g_edit_guid / g_edit_name's bindings
std::string g_edit_guid, g_edit_name;
// "Bindings for" opens on the controller in use (its own bindings when it has them, input_map::
// BindingChoice); a set the user picks wins while that controller stays in use. Due again each time
// the menu opens.
input_map::BindingChoice g_binding_choice;
std::atomic<bool> g_binding_choice_due{true};  // (set where the menu opens: any thread)

int edit_index(const input_map::Mapping& m) {
    return g_edit_controller ? input_map::profile_index(m, g_edit_guid, g_edit_name) : -1;
}
input_map::Mapping edit_current() {
    const input_map::Mapping m = input_map::current();
    return input_map::view_for(m, edit_index(m));
}
void edit_set(const input_map::Mapping& view) {
    input_map::Mapping m = input_map::current();
    input_map::store_view(m, view, edit_index(m));
    input_map::set_current(m);
}

void start_capture(int a, int col) {
    g_shortcut_capture = false;
    U.cap_action = a;
    U.cap_col = col;
    U.binding_capture.reset();
    U.cap_started = now_s();
    U.cap_note.clear();
    g_capture_key = -2;
    g_capturing_keys = true;
}

void clear_binding(int a, int col) {
    input_map::Mapping m = edit_current();
    if (col == kColPad) input_map::set_pad_binding(m, a, input_map::kPadNone);
    else m.keys[a][col] = input_map::kNoKey;
    edit_set(m);
}

void apply_capture() {
    // Shortcuts owns its encoded action IDs and must receive the pending input itself.
    if (U.cap_action < 0 || U.cap_action >= input_map::kActionCount) return;
    using namespace input_map;
    input_map::Mapping m = edit_current();
    const int a = U.cap_action, colm = U.cap_col;
    int code = g_capture_key.exchange(-2);
    bool done = false;
    if (code >= 0 && colm != kColPad) {
        if (const char* r = input_map::reserved_key(code)) U.cap_note = std::string("That key is used for ") + r;
        else {
            m.keys[a][colm == kColAny ? 0 : colm] = code;
            edit_set(m);
            done = true;
        }
    }
    if (!done) {
        // controller: the first input pressed clearly above its resting value (BindingCapture; one held
        // at the start counts once let go and pressed again) (controller slots); for a key slot, any
        // controller input (B too) cancels
        const int pressed = U.binding_capture.poll(U.values);
        if (pressed > 0) {
            if ((colm == kColPad || colm == kColAny) && is_virtual(a)) {
                // Jump or the moon jump on a game button: Move / Move to L1 or d-pad down / Take off
                if (controller_setup::bind_or_ask(g_displace, m, a, pressed)) edit_set(m);
            } else if (colm == kColPad || colm == kColAny) {
                set_pad_binding(m, a, pressed);
                edit_set(m);
            }
            done = true;  // (key slots: any controller input cancels)
            g_pad_b_used = true;  // issue #111: the input just assigned (B too) does not also close the menu this frame
        }
    }
    if (!done && now_s() - U.cap_started > 8) done = true;  // nothing pressed: give up
    if (done) {
        U.capture_completed = true;
        U.cap_action = -1;
        g_capturing_keys = false;
    }
}

std::string summary(const input_map::Mapping& m, int a) {
    std::string out;
    for (int k : m.keys[a])
        if (k != input_map::kNoKey) out += (out.empty() ? "" : "  -  ") + input_map::key_label(k);
    if (m.pad[a] != input_map::kPadNone) out += (out.empty() ? "controller " : "  -  controller ") + std::string(input_map::pad_label(m.pad[a]));
    return out.empty() ? "not bound" : out;
}

// the table (List view)
void controls_list(input_map::Mapping& m, float h) {
    if (ImGui::BeginTable("map", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchSame,
                          ImVec2(0, h))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Wii U input", ImGuiTableColumnFlags_WidthStretch, 1.6f);
        ImGui::TableSetupColumn("Key");
        ImGui::TableSetupColumn("Key 2");
        ImGui::TableSetupColumn("Controller");
        ImGui::TableHeadersRow();
        for (int a = 0; a < input_map::kScreenshot; a++) {
            ImGui::PushID(a);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            const bool conflict = input_map::has_conflict(m, a);
            if (conflict) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.62f, 0.20f, 1.0f));
            ImGui::TextUnformatted(input_map::action_label(a));
            if (conflict) ImGui::PopStyleColor();
            for (int col = 0; col < 3; col++) {
                ImGui::TableNextColumn();
                std::string label;
                if (U.cap_action == a && (U.cap_col == col || (U.cap_col == kColAny && col != kColKey1))) label = "...";
                else if (col < 2) label = m.keys[a][col] == input_map::kNoKey ? "-" : input_map::key_label(m.keys[a][col]);
                else label = m.pad[a] == input_map::kPadNone ? "-" : input_map::pad_label(m.pad[a]);
                label += "##c" + std::to_string(col);
                if (ImGui::Button(label.c_str(), ImVec2(-FLT_MIN, 0)) && U.cap_action < 0) start_capture(a, col);
                if (binding_clear_requested(U.cap_action >= 0 || U.capture_completed))
                    clear_binding(a, col);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

// ---------------------------------------------------------------- gyro (motion/motion.h)
void save_gyro(const motion::Settings& g) {
    hostui::post([g] {
        motion::set_settings(g);
        for (const char* k : motion::kKeys) hostui::set(k, motion::value_of(g, k));
    });
}
void load_gyro() {
    std::vector<std::pair<std::string, std::string>> saved;
    std::string v;
    for (const char* k : motion::kKeys)
        if (hostui::get(k, v)) saved.emplace_back(k, v);
    motion::set_settings(motion::from_saved(saved));
}
// the Gyro dialog (Controls > Controller > Gyro..., gyro_popup.h): what it changes is saved at once
void gyro_window(bool& open) {
    motion::Settings g = motion::settings(), before = g;
    const bool back = navigation_pressed(input_map::face_input(input_map::kB));
    if (gyro::dialog(open, g, back)) g_pad_b_used = true;  // B closed the dialog: the menu stays open
    open = false;
    if (!(g == before)) save_gyro(g);
}

// ---------------------------------------------------------------- controllers (P6 of the controls plan)
// The controller setup (controller_setup.h) and its offer on a new controller's first press, Controller
// details (controller_details.h), Jump anywhere and the moon jump on inputs of their own, and which
// bindings the Controls tab edits: the shared ones, or one controller's own (input_map profiles).
// Idea from the GreenNaugahyde Android fork, reimplemented.
// the connected controller a setup is for: the one being edited, else the one in use, else the first
bool setup_target(std::string& guid, std::string& name) {
    const auto list = controller_details::ordered(input::controllers());
    if (g_edit_controller) {
        guid = g_edit_guid;
        name = g_edit_name;
        return true;
    }
    for (const auto& c : list)
        if (!c.is_virtual) {
            guid = c.guid;
            name = c.name;
            return true;
        }
    return false;
}

const input::ControllerInfo* find_controller(const std::vector<input::ControllerInfo>& list, const std::string& guid,
                                             const std::string& name) {
    for (const auto& c : list)
        if (!c.is_virtual && c.guid == guid && c.name == name) return &c;
    for (const auto& c : list)
        if (!c.is_virtual && ((!guid.empty() && c.guid == guid) || c.name == name)) return &c;
    return nullptr;
}

// Settings' frame: the setup and its offer, over any tab
void controller_setup_frame() {
    using namespace controller_setup;
    if (!setup_state().active() && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
        std::lock_guard<std::mutex> lk(g_offer_mu);
        if (!g_offers.empty()) {
            const auto [guid, name] = g_offers.front();
            g_offers.erase(g_offers.begin());
            if (input_map::setup_offer_due(input_map::current(), guid, name, false)) setup_state().begin(guid, name, true);
        }
    }
    if (!setup_state().active()) return;
    static std::vector<input::ControllerInfo> list;
    list = input::controllers();
    const input::ControllerInfo* pad = find_controller(list, setup_state().guid, setup_state().name);
    input_map::FaceLabel labels[4];
    for (int i = 0; i < 4; i++) labels[i] = pad ? input_map::FaceLabel(pad->labels[i]) : input_map::FaceLabel::kUnknown;
    Io io;
    io.values = pad && int(pad->values.size()) >= input_map::kPadCount ? pad->values.data() : nullptr;
    io.labels = labels;
    io.now = now_s();
    io.back = !setup_state().takes_controller() && navigation_pressed(input_map::face_input(input_map::kB));
    const Answer a = frame(setup_state(), input_map::current(), io);
    if (io.back) g_pad_b_used = true;  // B answered the setup: the menu stays open
    // its own steps take the controller: no shortcut (hold Select closes the menu) while they run
    if (setup_state().takes_controller() != g_setup_capture) {
        g_setup_capture = setup_state().takes_controller();
        external_binding_capture(g_setup_capture);
    }
    if (a == Answer::kDone) {
        input_map::set_current(setup_state().result.mapping);
        LOG("[input] controller setup: %s has its own bindings%s", setup_state().name.c_str(),
            setup_state().result.jump_on ? "; Jump anywhere on" : "");
        g_edit_controller = true;  // the Controls tab shows what was made
        g_edit_guid = setup_state().guid;
        g_edit_name = setup_state().name;
        g_binding_choice_due = false;
    } else if (a == Answer::kNeverAsk) {
        input_map::Mapping m = input_map::current();
        m.setup_declined.push_back(input_map::controller_key(setup_state().guid, setup_state().name));
        input_map::set_current(m);
    }
    if (a != Answer::kNone && !setup_state().active() && g_setup_opened_menu.exchange(false)) {
        if (a != Answer::kDone) set_open(false, OpenReason::API);  // back to the game (after Done: Controls stays)
    }
    if (!setup_state().active() && g_setup_capture) {
        g_setup_capture = false;
        external_binding_capture(false);
    }
}

// The first-start question (controls plan P8; touch_style.h ask_first_start): "Use the new touch controls?",
// once, over the game's first pictures on a touch device. Test aid on the Mac: TPHD_TEST_TOUCH_QUESTION=1 asks it
// there (never answered by the test: an answer is saved) and takes a screenshot of it.
std::atomic<bool> g_touch_question{false}, g_question_opened_menu{false};
void touch_question_check(bool open) {
    static bool decided = false;
    if (decided || render::frame_count() < 120) return;  // (the game's first pictures are up)
    decided = true;
#ifdef __ANDROID__
    // test runs (TPHD_NO_HOST_INPUT, e.g. tools/android/bench_phone.py) read no settings.ini, so the question
    // would open Settings over every run; they skip it unless the test asks for it
    const bool touch = !getenv("TPHD_NO_HOST_INPUT") || getenv("TPHD_TEST_TOUCH_QUESTION");
#else
    const bool touch = getenv("TPHD_TEST_TOUCH_QUESTION") != nullptr;
#endif
    if (!touch_style::ask_first_start(touch, gfx::g_touch_controls.load(), touch_options::style_saved(), touch_options::first_start_asked()))
        return;
    LOG("[touch] first start: asking which touch controls to use");
    g_touch_question = true;
    if (!open) {
        g_question_opened_menu = true;
        set_open(true, OpenReason::API);
    }
}
void touch_question_frame() {
    if (!g_touch_question.load()) return;
    const bool back = navigation_pressed(input_map::face_input(input_map::kB));
    const touch_question::Answer answer = touch_question::frame(back);
    if (back) g_pad_b_used = true;
    static int test_frames = 0;
    if (getenv("TPHD_TEST_TOUCH_QUESTION") && ++test_frames == 30) screenshot::request();
    if (answer == touch_question::kNone) return;
    const bool flexible = answer == touch_question::kNew;
    hostui::post([flexible] { touch_options::answer_first_start(flexible); });
    LOG("[touch] first start: %s touch controls", flexible ? "the new (Flexible)" : "the classic");
    g_touch_question = false;
    if (g_question_opened_menu.exchange(false)) set_open(false, OpenReason::API);
}


void start_controller_setup(const std::string& guid, const std::string& name) {
    setup_state().begin(guid, name, false);
}

// Controls profile chooser, with optional setup and controller-details actions.
void controller_row(bool tools = true) {
    const input_map::Mapping cur = input_map::current();
    const auto connected = controller_details::ordered(input::controllers());
    const auto entries = input_map::binding_targets(cur, connected);
    std::string active_guid, active_name;
    input_map::active_controller(active_guid, active_name);
    if (U.cap_action < 0 && g_binding_choice_due.exchange(false)) {  // the page opens on the controller in use
        bool own = false;
        std::string guid, name;
        if (g_binding_choice.open(cur, active_guid, active_name, own, guid, name)) {
            g_edit_controller = own;
            g_edit_guid = guid;
            g_edit_name = name;
        }
    }
    if (g_edit_controller) { // still listed (connected or with bindings of its own)?
        bool listed = false;
        for (const auto& e : entries)
            listed |= e.guid == g_edit_guid && e.name == g_edit_name;
        if (!listed)
            g_edit_controller = false;
    }
    const bool own = g_edit_controller && edit_index(cur) >= 0;
    const std::string preview =
        !g_edit_controller ? std::string("All controllers") : g_edit_name + (own ? " (its own)" : " (shared)");
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Bindings for");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(
        std::min(ImGui::GetFontSize() * 16, std::max(ImGui::GetFontSize() * 8, ImGui::GetContentRegionAvail().x)));
    if (ImGui::BeginCombo("##bindings_for", preview.c_str())) {
        if (selectable("All controllers (shared)", !g_edit_controller)) {
            g_edit_controller = false;
            g_binding_choice.choose(active_guid, active_name);
        }
        for (size_t i = 0; i < entries.size(); i++) {
            const auto& e = entries[i];
            const bool has = input_map::profile_index(cur, e.guid, e.name) >= 0;
            const std::string label = e.name + (has ? " - its own buttons" : " - the shared buttons") +
                                      (e.connected ? "" : " (not connected)") + "##pad" + std::to_string(i);
            if (selectable(label.c_str(), g_edit_controller && e.guid == g_edit_guid && e.name == g_edit_name)) {
                g_edit_controller = true;
                g_edit_guid = e.guid;
                g_edit_name = e.name;
                g_binding_choice.choose(active_guid, active_name);
            }
        }
        ImGui::EndCombo();
    }
    help("Each controller can keep its own buttons (Set up controller makes them). The others use the shared "
         "ones. The options here edit the bindings chosen here; the keyboard is always shared.");
    if (tools) {
        if (g_edit_controller) {
            const char* label = own ? "Use the shared buttons" : "Give it its own buttons";
            flow::next(flow::button(label));
            if (ImGui::Button(label)) {
                input_map::Mapping m = cur;
                if (own)
                    input_map::remove_profile(m, input_map::profile_index(m, g_edit_guid, g_edit_name));
                else
                    input_map::ensure_profile(m, g_edit_guid, g_edit_name);
                input_map::set_current(m);
            }
        }
        std::string guid, name;
        const bool target = setup_target(guid, name);
        flow::next(flow::button("Set up controller..."));
        ImGui::BeginDisabled(!target);
        if (ImGui::Button("Set up controller..."))
            start_controller_setup(guid, name);
        ImGui::EndDisabled();
        help(target ? "Face buttons by position or by letters, where Jump anywhere goes, and a Try it screen."
                    : "Connect a controller to set it up.");
        flow::next(flow::button("Controller details..."));
        if (ImGui::Button("Controller details..."))
            g_details_open = true;
        help("What the system reports about each connected controller: IDs, battery, motors, sensors, buttons, axes.");
    }
    // the shared bindings while the controller in use plays with its own: edits here don't reach it
    if (!own) {
        const std::string notice = input_map::shared_view_notice(cur, active_guid, active_name);
        if (!notice.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.62f, 0.20f, 1.0f));
            ImGui::TextWrapped("%s", notice.c_str());
            ImGui::PopStyleColor();
        }
    }
}

// Slow walk (issue #626): hold its input and the left stick (keys or a controller) walks at a share of
// its tilt. Its own line under the jumps: a controller input and a key, and the share.
void slow_walk_row(const input_map::Mapping& m) {
    using namespace input_map;
    ImGui::PushID("slowwalk");
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Slow walk (hold)");
    for (int col : {(int)kColPad, (int)kColKey0}) {
        std::string label = U.cap_action == kSlowWalk && (U.cap_col == col || U.cap_col == kColAny) ? std::string("Press...")
                          : col == kColPad ? (m.pad[kSlowWalk] == kPadNone ? std::string("-") : std::string(pad_short_label(m.pad[kSlowWalk])))
                                           : (m.keys[kSlowWalk][0] == kNoKey ? std::string("-") : key_short_label(m.keys[kSlowWalk][0]));
        label += "##s" + std::to_string(col);
        flow::next(flow::button(label.c_str()));
        if (ImGui::Button(label.c_str()) && U.cap_action < 0) start_capture(kSlowWalk, col);
        if (binding_clear_requested(U.cap_action >= 0 || U.capture_completed)) clear_binding(kSlowWalk, col);
        help(col == kColPad ? "Controller input: press to change. A button the game uses asks what happens to its use."
                            : "Key: press to change.");
    }
    float share = std::round(m.slow_walk_share * 100.0f);
    const float width = flow::item_width(ImGui::GetFontSize() * 9, "Speed", ImGui::GetFontSize() * 6);
    flow::next(flow::labeled(width, "Speed"));
    ImGui::SetNextItemWidth(width);
    if (ImGui::SliderFloat("Speed", &share, kMinSlowWalk * 100.0f, kMaxSlowWalk * 100.0f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
        input_map::Mapping e = edit_current();
        e.slow_walk_share = std::clamp(std::round(share) / 100.0f, kMinSlowWalk, kMaxSlowWalk);
        edit_set(e);
    }
    help("While the slow walk's input is held, the left stick (keys or a controller) moves Link at this share "
         "of its tilt: a full tilt walks instead of running. Unbound by default.");
    ImGui::PopID();
}

// Jump anywhere, the moon jump and the slow walk: their own inputs (they never press the game's L)

// The item ring (mods/item_ring.h): hold X, Y or R to pick an item. One switch (on for touch by default,
// off for controllers: it holds a tap back for a moment), the game's pace while it is open, and the item
// buttons' names. Each applies at once.

// camera extras (mods/steer.cpp): each applies at once
// talks, answers and shops by touch or mouse, hold to go on (mods/touch_talk.cpp): each applies at once
// Keep automatic-resolution hints beside their choices when there is room.
void controls_resolved_note(const std::string& text) {
    flow::next(flow::text(text.c_str()));
    ImGui::TextDisabled("%s", text.c_str());
}

void controls_bindings_page(input_map::Mapping& m, bool pro) {
    controller_row();
    m = edit_current();
    const bool compact = ImGui::GetContentRegionAvail().x < 900;
    bool list_view = U.list_view || compact;
    ImGui::BeginDisabled(compact);
    if (ImGui::Checkbox("List view", &list_view))
        U.list_view = list_view;
    ImGui::EndDisabled();
    help(compact ? "The list keeps every binding readable in this window. Widen it to use the controller drawing."
                 : "A plain table of all inputs instead of the controller drawing.");
    // status line: capture prompt > note > hovered input > duplicates > help
    std::string status;
    ImVec4 sc(0.70f, 0.78f, 0.84f, 1.0f);
    if (U.cap_action >= 0) {
        sc = ImVec4(1.0f, 0.85f, 0.35f, 1.0f);
        status = std::string(input_map::action_label(U.cap_action)) + ": " +
                 (U.cap_col == kColPad   ? "press a controller button or stick direction (the next input is recorded)"
                  : U.cap_col == kColAny ? "press a key, mouse button or controller button (the next input is recorded)"
                                         : "press a key or mouse button (the next input is recorded)");
    } else if (!U.cap_note.empty()) {
        status = U.cap_note;
    } else if (U.hover_action >= 0) {
        status = std::string(input_map::action_label(U.hover_action)) + "  -  " + summary(m, U.hover_action) +
                 ".  A / Enter / click: rebind; X / Delete / right-click: clear.";
    } else if (int n = input_map::conflict_count(m)) {
        sc = ImVec4(1.0f, 0.62f, 0.20f, 1.0f);
        status = std::to_string(n) + " input(s) are bound to more than one action (orange).";
    } else {
        status = "Select a controller button or a binding to change it. Changes are saved automatically.";
    }
    // The drawing owns a full page. Reserve the actual wrapped status height.
    const float bottom = ImGui::CalcTextSize(status.c_str(), nullptr, false, ImGui::GetContentRegionAvail().x).y +
                         ImGui::GetStyle().ItemSpacing.y;
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const bool use_list = U.list_view || compact;
    const float h = std::max(use_list ? ImGui::GetFrameHeightWithSpacing() * 3 : 360.0f, avail.y - bottom);
    U.hover_action = -1;
    if (use_list) {
        controls_list(m, h);
    } else {
        ControlsView cv;
        cv.m = m;
        cv.pro = pro;
        cv.cap_action = U.cap_action;
        cv.cap_col = U.cap_col;
        static float live[input_map::kPadCount];
        std::copy(std::begin(U.values), std::end(U.values), live);
        test_pad(live);
        cv.pad = live;
        cv.t = now_s();
        // live display: pressed inputs and stick deflection through the current mapping, from the raw
        // host state (as the Controls window's poll; camera inversion left out)
        static bool keys[256];
        for (int i = 0; i < 256; i++)
            keys[i] = g_held_keys[i].load(std::memory_order_relaxed);
        cv.keys = keys;
        for (int a = 0; a < input_map::kScreenshot; a++) {
            float x = 0;
            for (int key : m.keys[a])
                if (key != input_map::kNoKey && keys[key])
                    x = 1;
            if (int p = m.pad[a]; p != input_map::kPadNone)
                x = std::max(x, live[p]);
            cv.act[a] = x;
        }
        input::PadState ks = input_map::keyboard_state(m, keys), cs = input_map::controller_state(m, live);
        const bool kl = ks.lx || ks.ly, kr = ks.rx || ks.ry;
        cv.stick[0][0] = kl ? ks.lx : cs.lx;
        cv.stick[0][1] = kl ? ks.ly : cs.ly;
        cv.stick[1][0] = kr ? ks.rx : cs.rx;
        cv.stick[1][1] = kr ? ks.ry : cs.ry;
        draw_controls(cv, avail.x, h);
        U.hover_action = cv.hover_action;
        if (cv.start_action >= 0)
            start_capture(cv.start_action, cv.start_col);
        if (cv.clear_action >= 0)
            clear_binding(cv.clear_action, cv.clear_col);
    }
    ImGui::PushStyleColor(ImGuiCol_Text, sc);
    ImGui::TextWrapped("%s", status.c_str());
    ImGui::PopStyleColor();
}

void controls_controller_page(input_map::Mapping& m, bool pro) {
    bool v;
    auto disabled_after = controls_resolved_note;
    controller_row(false);
    m = edit_current();
    heading("Wii U controller");
    // the game's start-up prompt chooses it (hle/pad_choice.h): shown here, not a setting
    ImGui::Text("Keyboard and controllers act as the Wii U %s", pro ? "Pro Controller" : "GamePad");
    help("Chosen in the game: its start-up prompt offers the GamePad or the Pro Controller (the game on the TV "
         "only). Until it asks, they act as the Pro Controller.");
    heading("Face-button layout");
    // face-button preset (issue #78): which host face buttons drive A/B/X/Y
    const input_map::FaceLayout fl = input_map::face_layout(m);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Face buttons");
    flow::next(flow::check(input_map::face_layout_label(input_map::FaceLayout::kPosition)));
    if (radio(input_map::face_layout_label(input_map::FaceLayout::kPosition),
              !m.face_auto && !m.preset.gamecube && fl == input_map::FaceLayout::kPosition)) {
        input_map::apply_face_layout(m, input_map::FaceLayout::kPosition);
        edit_set(m);
    }
    flow::next(flow::check(input_map::face_layout_label(input_map::FaceLayout::kLabels)));
    if (radio(input_map::face_layout_label(input_map::FaceLayout::kLabels),
              !m.face_auto && !m.preset.gamecube && fl == input_map::FaceLayout::kLabels)) {
        input_map::apply_face_layout(m, input_map::FaceLayout::kLabels);
        edit_set(m);
    }
    if (input_map::automatic_face_available(g_edit_controller)) {
        flow::next(flow::check("automatic"));
        if (radio("automatic", m.face_auto)) {
            input_map::set_face_auto(m, true);
            edit_set(m);
        }
    }
    help("Which physical button does each Wii U action. By position: right is A, bottom B, "
         "top X and left Y. By label: A does A, B does B, X does X and Y does Y. Automatic "
         "reads the connected pad's labels. The Prompts page chooses how those buttons "
         "look in the game. Only the four face bindings change.");
    if (m.face_auto) {
        disabled_after(std::string("Using ") + input_map::face_layout_label(fl));
    } else if (!m.preset.gamecube && fl == input_map::FaceLayout::kCustom) {
        disabled_after("Custom bindings");
    }
    bool legacy_gc_faces = false;
    std::string gc_guid = g_edit_guid, gc_name = g_edit_name;
    if (!g_edit_controller)
        input_map::active_controller(gc_guid, gc_name);
    for (const auto& c : input::controllers())
        if (c.guid == gc_guid && c.name == gc_name)
            legacy_gc_faces = input_map::legacy_gamecube_faces(c);
    flow::next(flow::check("GameCube"));
    if (radio("GameCube", m.preset.gamecube)) {
        // A selected controller gets its own profile before applying the preset.
        if (g_edit_controller) {
            auto all = input_map::current();
            const int index = input_map::ensure_profile(all, g_edit_guid, g_edit_name);
            auto view = input_map::view_for(all, index);
            input_map::apply_gamecube(view, legacy_gc_faces);
            input_map::store_view(all, view, index);
            input_map::set_current(all);
        } else {
            input_map::apply_gamecube(m, legacy_gc_faces);
            edit_set(m);
        }
    }
    help("GameCube: A action, B sword, X/Y/Z items, L target, R shield (25% travel). Start opens "
         "items/map; Start + up looks in first person, + down is Minus, + left is L, + right opens "
         "Settings. D-pad up conducts; left/right keep HD's ship controls. Previous bindings are retained.");
    flow::next(flow::button("Restore previous controller bindings"));
    ImGui::BeginDisabled(!m.preset.saved);
    if (ImGui::Button("Restore previous controller bindings")) {
        input_map::restore_pad_preset(m);
        edit_set(m);
    }
    ImGui::EndDisabled();
    heading("Sticks, vibration and gyro");
    // Device tuning (controls_options.h) wraps in a narrow window.
    controls_options::Values o;
    o.deadzone = m.deadzone;
    o.invert_camera_y = m.invert_camera_y;
    o.rumble = rumble::enabled();
    o.rumble_available = input::has_rumble();
#ifdef __ANDROID__
    o.phone_vibration = phone_rumble::choice.load();
#endif
    static bool gyro_open = false;
    const motion::Settings gs = motion::settings();
    const std::string gyro_label =
        std::string("Gyro: ") + (gs.source == motion::kOff ? "off" : motion::source_label(gs.source)) + "...";
    o.gyro_label = gyro_label.c_str();
    o.range[0] = m.left_range;
    o.range[1] = m.right_range;
    o.range_min = input_map::kMinStickRange;
    o.range_max = input_map::kMaxStickRange;
    const unsigned changed = controls_options::draw(o);
    if (changed & (controls_options::kDeadzone | controls_options::kInvert | controls_options::kRangeLeft |
                   controls_options::kRangeRight)) {
        m.deadzone = o.deadzone;
        m.invert_camera_y = o.invert_camera_y;
        m.left_range = o.range[0];
        m.right_range = o.range[1];
        edit_set(m);
    }
    if (changed & controls_options::kRumble) {
        const bool on = o.rumble;
        rumble::set_enabled(on);
        hostui::post([on] { hostui::set("rumble", on ? "1" : "0"); });
    }
#ifdef __ANDROID__
    if (changed & controls_options::kPhone) {
        const int phone = o.phone_vibration;
        phone_rumble::choice = static_cast<phone_rumble::Mode>(phone);
        hostui::post([phone] { hostui::set("phoneRumble", std::to_string(phone)); });
    }
#endif
    if (changed & controls_options::kGyro)
        gyro_open = true;
    gyro_window(gyro_open);
    if (ImGui::Button("Tap amiibo...")) ImGui::OpenPopup("amiibo");
    help("Puts a figure on the GamePad's reader until the game reads it: on the Collection screen, and Wolf Link\n"
         "also on the title and Quest Log screens");
    if (ImGui::BeginPopup("amiibo")) {
        for (int f = 0; f < amiibo::kFigures; f++)
            if (ImGui::Selectable(amiibo::name(f), amiibo::on_reader() == f)) {
                amiibo::tap(f);
                set_open(false);  // back to the game, which reads it
            }
        ImGui::EndPopup();
    }
    if (changed & controls_options::kReset) {
        // the bindings shown: the shared ones (controllers keep their own) or this controller's
        input_map::Mapping d = input_map::Mapping::defaults();
        if (edit_index(input_map::current()) >= 0) {
            d = edit_current();
            d.pad = input_map::Mapping::defaults().pad;
        }
        edit_set(d);
    }
#ifdef __ANDROID__
    // a controller whose motion sensors or rumble Android doesn't hand to apps (no kernel driver)
    for (const auto& c : input::controllers()) {
        const std::string why = controller_details::missing_note(c, true);
        if (!why.empty())
            note("%s", why.c_str());
    }
#endif
    heading("Menus and background input");
    {
        const auto cur = input_map::current();
        bool v;
        if (check("Settings page in the pause menu", cur.settings_pause_page, &v)) {
            input_map::Mapping m = cur;
            m.settings_pause_page = v;
            input_map::set_current(m);
        }
        help("Show the settings page arrow in the pause menu. Esc / hold Select still opens Settings.");
        if (check("L turns the GamePad page", cur.l_turns_page, &v)) {
            input_map::Mapping m = cur;
            m.l_turns_page = v;
            input_map::set_current(m);
        }
        help("L turns the GamePad screen between Items and Map. With Jump anywhere or the moon jump on, the input "
             "they share with L (L1 by default) only jumps in play. On: it jumps and turns the page.");
    }
    if (check("File select Quit button", m.file_select_quit, &v)) {
        m.file_select_quit = v;
        edit_set(m);
    }
    help("Show a Quit button on the file selection screen. Down from Quest Log 3 (or Up from Quest Log 1) selects it\n"
         "like a Quest Log; X or a click works too.");
    if (check("Skip controller selection", m.skip_controller_selection, &v)) {
        m.skip_controller_selection = v;
        edit_set(m);
    }
    help("At the title screen, automatically choose the configured Wii U controller.");
#ifndef __ANDROID__
    // issue #267 (not on Android: the app is in front or paused there). Saved with the controls; the host
    // applies it at once (input_sdl.cpp, gfx/input.mm); beside Skip, or below it in a narrow window
    flow::next(flow::check("Controller input in the background"), 24);
    if (check("Controller input in the background", m.background_controllers, &v)) {
        m.background_controllers = v;
        edit_set(m);
    }
    help("Controllers always work while the TV or the GamePad window is in front. Turn this on to keep them\n"
         "working while another app is in front (streaming, remote play). Keyboard and mouse still need a game window in front.");
#endif
}

// how the game draws its A/B/X/Y prompts (button_prompts.h); read when the game loads its HUD, so a change
// applies at the next start
void tp_prompts_page() {
    heading("In-game button prompts");
    const int prompts = button_prompts::saved();
    if (radio("Original (Wii U)", prompts == button_prompts::kOriginal))
        hostui::post([] { button_prompts::set_saved(button_prompts::kOriginal); });
    flow::next(flow::check("Xbox letters"));
    if (radio("Xbox letters", prompts == button_prompts::kXbox))
        hostui::post([] { button_prompts::set_saved(button_prompts::kXbox); });
    help("The buttons keep their places; Xbox letters labels each with the Xbox letter at that place: "
         "A shows as B, B as A, X as Y and Y as X");
    if (prompts != button_prompts::active()) note("Button prompts: takes effect at the next start.");
}

void controls_prompts_page(input_map::Mapping& m) {
    auto disabled_after = controls_resolved_note;
    m = edit_current();
    heading("In-game button prompts");
    using P = input_map::Mapping::Prompts;
    using N = input_map::Mapping::ShoulderNames;
    const input_map::PromptStyle look = input_map::prompt_style(m, input_map::pad_family());
    ImGui::TextUnformatted("Button prompts");
    ImGui::PushID("prompts"); // "automatic" is also a face-buttons choice
    for (P p : {P::kAuto, P::kOriginal, P::kXbox, P::kPlayStation, P::kGameCube, P::kKeyboard}) {
        flow::next(flow::check(input_map::prompts_label(p)));
        if (radio(input_map::prompts_label(p), m.prompts == p)) {
            m.prompts = p;
            edit_set(m);
        }
    }
    ImGui::PopID();
    help("Keyboard / mouse shows the first bound keyboard or mouse input; M1-M5 are mouse buttons, Wh+/Wh- are wheel "
         "directions, None means unbound. Xbox and PlayStation show the button bound to each Wii U action. GameCube "
         "uses the classic coloured face buttons. By position on Xbox, "
         "roll shows B and sword shows A. Automatic follows the connected pad; Nintendo "
         "keeps the game's look. By label keeps its existing automatic Xbox fallback. "
         "Original keeps the game's look. Custom bindings need four distinct face buttons; "
         "otherwise the original icons are used.");
    if (m.prompts == P::kAuto) disabled_after(std::string("Using ") +
                   (look.face == input_map::FaceStyle::kPlayStation ? "PlayStation"
                    : look.face == input_map::FaceStyle::kXbox      ? "Xbox"
                    : look.face == input_map::FaceStyle::kKeyboard  ? "Keyboard / mouse"
                    : look.face == input_map::FaceStyle::kGameCube  ? "GameCube"
                                                                    : "original"));
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Shoulder names");
    ImGui::PushID("shoulders");
    for (N n : {N::kAuto, N::kNintendo, N::kNumbered, N::kXbox}) {
        flow::next(flow::check(input_map::shoulder_names_label(n)));
        if (radio(input_map::shoulder_names_label(n), m.shoulder_names == n)) {
            m.shoulder_names = n;
            edit_set(m);
        }
    }
    ImGui::PopID();
    help("How prompts name the shoulder buttons and triggers. Automatic follows the button "
         "prompts: LB / RB / LT / RT with the Xbox look, L1 / R1 / L2 / R2 with the PlayStation "
         "shapes, L / R / Z with GameCube prompts, and the game's L / R / ZL / ZR otherwise. A fixed choice applies "
         "with any face "
         "buttons setting.");
    if (m.shoulder_names == N::kAuto) disabled_after(std::string("Using ") +
                   (look.shoulders == input_map::ShoulderStyle::kXbox       ? "LB / RB / LT / RT"
                    : look.shoulders == input_map::ShoulderStyle::kNumbered ? "L1 / R1 / L2 / R2"
                    : look.shoulders == input_map::ShoulderStyle::kGameCube ? "L / R / Z"
                                                                            : "L / R / ZL / ZR"));
    // dimmed where the resolved look ignores them (#584); the saved choice stays as it is
    const bool colours_apply = input_map::face_colours_apply(look), text_apply = input_map::text_colours_apply(look);
    bool colours = m.prompt_colours;
    ImGui::BeginDisabled(!colours_apply);
    if (ImGui::Checkbox("Coloured face buttons", &colours)) {
        m.prompt_colours = colours;
        edit_set(m);
    }
    ImGui::EndDisabled();
    help("Green A, red B, blue X and yellow Y in the Xbox look; blue cross, red circle, pink "
         "square and green triangle with the PlayStation shapes. Off: the game's white buttons, "
         "still placed where the bound buttons sit on the pad.");
    if (!colours_apply) disabled_after(input_map::face_colours_note());
    flow::next(flow::check("Coloured face button text"));
    bool text_colours = m.prompt_text_colours;
    ImGui::BeginDisabled(!text_apply);
    if (ImGui::Checkbox("Coloured face button text", &text_colours)) {
        m.prompt_text_colours = text_colours;
        edit_set(m);
    }
    ImGui::EndDisabled();
    help("Action text follows the mapped button's prompt colour, independently of icon colours. "
         "Off: the game's own text colours (white).");
    if (!text_apply) disabled_after(input_map::text_colours_note());
}



// Pages hold presentation state only; no controls.json migration is needed.
void tab_controls() {
    input_map::Mapping m = edit_current();
    const bool pro = input::pro_controller();
    if (ImGui::BeginTabBar("controls_sections", ImGuiTabBarFlags_FittingPolicyScroll)) {
        if (ImGui::BeginTabItem("Bindings", nullptr, U.select_controls_page == 0 ? ImGuiTabItemFlags_SetSelected : 0)) {
            if (U.controls_page != 0) {
                U.cap_action = -1;
                g_capturing_keys = false;
                U.cap_note.clear();
            }
            U.controls_page = 0;
            ImGui::BeginChild("BindingsPage", ImVec2(0, 0), ImGuiChildFlags_NavFlattened);
            controls_bindings_page(m, pro);
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Controller", nullptr,
                                U.select_controls_page == 1 ? ImGuiTabItemFlags_SetSelected : 0)) {
            if (U.controls_page != 1) {
                U.cap_action = -1;
                g_capturing_keys = false;
                U.cap_note.clear();
            }
            U.controls_page = 1;
            ImGui::BeginChild("ControllerPage", ImVec2(0, 0), ImGuiChildFlags_NavFlattened);
            controls_controller_page(m, pro);
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Prompts", nullptr, U.select_controls_page == 2 ? ImGuiTabItemFlags_SetSelected : 0)) {
            if (U.controls_page != 2) {
                U.cap_action = -1;
                g_capturing_keys = false;
                U.cap_note.clear();
            }
            U.controls_page = 2;
            ImGui::BeginChild("PromptsPage", ImVec2(0, 0), ImGuiChildFlags_NavFlattened);
            tp_prompts_page();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        U.select_controls_page = -1;
        ImGui::EndTabBar();
    }
    // the question when Jump or the moon jump takes a game button, and Controller details
    const bool back = navigation_pressed(input_map::face_input(input_map::kB));
    if (g_displace.active()) {
        input_map::Mapping view = edit_current();
        if (controller_setup::displace_dialog(g_displace, view, back))
            edit_set(view);
        if (back)
            g_pad_b_used = true;
    }
    if (controller_details::dialog(g_details_open, input::controllers(), input_map::current(),
#ifdef __ANDROID__
                                   true,
#else
                                   false,
#endif
                                   back))
        g_pad_b_used = true;
    g_details_open = false;
}

void choose_language(const game_lang::Variant& v) {
    U.language = v.language;
    U.language_region = v.region;
    hostui::post([v] {
        hostui::set("language", std::to_string(v.language));
        hostui::set("language_region", game_lang::region_code(v.region));
    });
}

void tab_about() {
    const char* env = getenv("TPHD_LANGUAGE");
    const bool env_set = env && *env;
    const game_lang::Variant& now = game_lang::current();
    if (U.language < 0) {
        std::string l, r;
        hostui::get("language", l);
        hostui::get("language_region", r);
        const game_lang::Variant& v = l.empty() ? now : game_lang::choose(atoi(l.c_str()), r);
        U.language = v.language;
        U.language_region = v.region;
    }
    heading("Text language (applies on the next start)");
    note("Every language the disc carries. The game is told a console of that language's region.");
    ImGui::BeginDisabled(env_set);
    int k = 0;
    for (const game_lang::Variant& v : game_lang::variants()) {
        if (k++ % 2) ImGui::SameLine(ImGui::GetFontSize() * 16);
        if (radio(v.name, U.language == v.language && U.language_region == v.region)) choose_language(v);
    }
    ImGui::EndDisabled();
    if (env_set)
        note("TPHD_LANGUAGE=%s is set for this start and takes precedence.", env);
    else if (U.language != now.language || U.language_region != now.region)
        warn("Restart the game to apply it: the game reads the console language only when it starts.");
    heading("About");
    ImGui::Text("The Legend of Zelda: Twilight Princess HD - recompiled (%s host, %s renderer)", hostui::name(),
                render::api_name(render::active()));
    if (*build::variant())  // the decomp build (docs/decomp-build.md)
        ImGui::Text("%s (%s), %s build: the game code runs from the decompiled source (experimental)", build::version(),
                    build::commit(), build::variant());
    if (!ext::features().keyboard) {  // a controller only
        note("Settings overlay: hold Select / press Home on a controller. B closes. L / R switch tabs. The game keeps "
             "running and sees no input while this menu is open.");
        note("When the game asks for text (your name), a text window appears over the game: D-pad / left stick choose a "
             "key, A types it, B deletes, X adds a space, Y is Shift, L / R switch between letters, accents and symbols, "
             "Start confirms.");
    } else {
#ifdef __APPLE__
        note("Settings overlay: Esc or F1 (Fn+F1 on most Mac keyboards), Cmd+, or Settings... in the app menu, or hold Select / "
             "press Home on a controller. With a captured mouse, the first Esc frees the mouse. Esc, F1 or B closes. "
#else
        note("Settings overlay: Esc or F1, or hold Select / press Home on a controller. With a captured mouse, the first "
             "Esc frees the mouse. Esc, F1 or B closes. "
#endif
             "L / R switch tabs on a controller. The game keeps running and sees no input while this menu is open.");
        note("When the game asks for text (your name), a text window appears over the game: type on the keyboard "
             "(Enter = OK, Esc = Cancel), click the on-screen keys, or use a controller: D-pad / left stick choose a key, "
             "A types it, B deletes, X adds a space, Y is Shift, L / R switch between letters, accents and symbols, "
             "Start confirms.");
    }
    note("Built with Dear ImGui %s (MIT License, Omar Cornut and contributors).", IMGUI_VERSION);
    note("The world editor's handles use ImGuizmo (MIT License, Cedric Guillemet).");
}

// the presented frame rate, over half a second; true when it was just updated
bool update_fps(double t) {
    if (U.fps_t0 == 0) { U.fps_t0 = t; U.fps_n0 = gx2::flips_presented(); }
    if (t - U.fps_t0 < 0.5) return false;
    uint64_t n = gx2::flips_presented();
    U.fps = (double)(n - U.fps_n0) / (t - U.fps_t0);
    U.fps_t0 = t;
    U.fps_n0 = n;
    return true;
}
// The minimal performance overlay: one small line in the top-left corner, updated twice a second (frame rate, the
// average frame time over the last 120 frames, and the render thread's CPU time per frame once it has samples).
void perf_line() {
    static char text[96] = "";
    if (update_fps(now_s()) || !text[0]) {
        float sum = 0;
        for (float f : U.frame_ms) sum += f;
        const perf::Metric render = perf::snapshot().render;
        if (render.count)
            snprintf(text, sizeof text, "%.0f fps  %.1f ms  R %.1f ms", U.fps, sum / 120.0f, render.average());
        else
            snprintf(text, sizeof text, "%.0f fps  %.1f ms", U.fps, sum / 120.0f);
    }
    ImGui::SetNextWindowPos(ImVec2(6, 6), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.4f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(5, 2));
    const ImGuiWindowFlags fl = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("##perf_line", nullptr, fl)) ImGui::TextUnformatted(text);
    ImGui::End();
    ImGui::PopStyleVar();
}
void perf_window(bool menu_open) {
    const double t = now_s();
    update_fps(t);
    float worst = 0, sum = 0;
    for (float f : U.frame_ms) { worst = std::max(worst, f); sum += f; }
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGuiWindowFlags fl = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                          ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("##perf", nullptr, fl)) {
        ImGui::Text("%.0f fps   Render interval %.1f ms (worst %.1f)", U.fps, sum / 120.0f, worst);
        ImGui::Text("Average %.1f fps   %.1f logic steps/s", g_average.fps, g_average.logic);
#if TPHD_DECOMP
        if (const std::string t60line = g_t60_rate.line(); !t60line.empty()) ImGui::TextUnformatted(t60line.c_str());
#endif
        {
            // slow motion: frame interpolation without Keep game speed below its frame target
            // Shown from the second 2-second window in a row below 29 logic steps/s (the game's rate is
            // 29.97; a single hitch or load does not show it), hidden again from a window at 29.5: a game
            // a few percent slow is noticeable over time, and the gap keeps it from flickering.
            static double t0 = 0; static uint64_t s0 = 0; static double rate = 30;
            static int slowWindows = 0;
            static bool slow = false;
            if (t0 == 0 || t - t0 < 0) { t0 = t; s0 = interp::executed_steps(); }
            else if (t - t0 >= 2.0) {
                rate = (double)(interp::executed_steps() - s0) / (t - t0); t0 = t; s0 = interp::executed_steps();
                slowWindows = rate > 1 && rate < 29.0 ? slowWindows + 1 : 0;
                slow = slow ? rate > 1 && rate < 29.5 : slowWindows >= 2;
            }
            if (slow && interp::mode() == 1 && !interp::paced_interpolation())
                ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "Slow motion: %.1f of 30 logic steps/s. Turn on Keep game speed", rate);
        }
#ifdef __ANDROID__
        ImGui::TextUnformatted(android_telemetry().c_str());
#endif
        ImGui::Separator();
        ImGui::TextUnformatted(performance_device().c_str());
        ImGui::TextUnformatted(perf::summary().c_str());
        ImGui::PlotLines("##ft", U.frame_ms, 120, U.frame_i, nullptr, 0.0f, 50.0f, ImVec2(220, 36));
        ImGui::TextDisabled("%s  %gx  %s", render::api_name(render::active()), hostui::res_scale(), interp::mode_name());
        if (dynres::on()) ImGui::TextDisabled("%s", dynres::status().c_str());
        if (float share = interp::paced_drawn_share(); share >= 0)
            ImGui::TextDisabled("in-between frames drawn: %.0f%%", share * 100.0f);
    }
    ImGui::End();
    (void)menu_open;
}

void tab_audio() {
    float volume = audio::master_volume() * 100.0f;
    ImGui::SetNextItemWidth(260);
    if (ImGui::SliderFloat("Master volume", &volume, 0.0f, 100.0f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp))
        hostui::post([volume] { audio::set_master_volume(volume / 100.0f, false); });  // live while dragging
    if (ImGui::IsItemDeactivatedAfterEdit())
        hostui::post([volume] { audio::set_master_volume(volume / 100.0f); });  // saved once on release
    ImGui::SameLine();
    if (ImGui::Button("Mute##volume")) hostui::post([] { audio::set_master_volume(0.0f); });
    ImGui::SameLine();
    if (ImGui::Button("Default##volume")) hostui::post([] { audio::set_master_volume(1.0f); });
    help("Master volume for the game's sound and mod audio. Applies immediately and is remembered for the next start.");
    if (audio::master_volume_from_env())
        note("TPHD_AUDIO_VOLUME=%s is set for this start and takes precedence; changes here are not saved.",
             getenv("TPHD_AUDIO_VOLUME"));
    bool pad_sounds = audio::gamepad_sounds();
    if (ImGui::Checkbox("GamePad sounds through main speakers", &pad_sounds))
        hostui::post([pad_sounds] { audio::set_gamepad_sounds(pad_sounds); });
    float pad_volume = audio::gamepad_sounds_volume() * 100.0f;
    ImGui::SetNextItemWidth(260);
    if (ImGui::SliderFloat("GamePad sounds volume", &pad_volume, 0.0f, 100.0f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp))
        hostui::post([pad_volume] { audio::set_gamepad_sounds_volume(pad_volume / 100.0f, false); });
    if (ImGui::IsItemDeactivatedAfterEdit())
        hostui::post([pad_volume] { audio::set_gamepad_sounds_volume(pad_volume / 100.0f); });
    help("Play sounds from the GamePad speaker through your main speakers during TV play. Applies immediately and is remembered. Master volume also applies.");
    if (audio::gamepad_sounds_from_env() || audio::gamepad_sounds_volume_from_env())
        note("GamePad audio test overrides are set for this start; overridden preferences are not saved.");
    if (ext::features().speaker_choice) {
        int speakers = audio::requested_surround() ? 1 : 0;
        if (combo("Speakers", &speakers, "Stereo\0Surround 5.1\0"))
            hostui::post([speakers] { audio::set_requested_surround(speakers == 1); });
        note("Restart the game after changing Speakers.");
    }
    if (audio::surround_fallback())
        note("Surround 5.1 unavailable on this output. Using stereo; restart after connecting a 5.1 device.");
    if (audio::output_device_changed())
        note("Output device changed. Audio is muted; restart the game to use the current device.");
    note("Current output: %s", audio::channels() == 6 ? "Surround 5.1" : "Stereo");
    if (const char *ch = audio::speaker_test_channel()) {
        note("Speaker test: %s", ch);
        if (ImGui::Button("Stop speaker test"))
            audio::stop_speaker_test();
    } else if (ImGui::Button("Test speakers"))
        audio::start_speaker_test();
    note("Plays each active channel in turn at a low level. Subwoofer uses an 80 Hz tone.");
}

// The bottom row of the Settings window (every tab): Quit Game, and on Android Close Settings before it.
// Quit Game asks first (quit_dialog.h); Quit then ends the game through the host (hostui::quit).
bool g_test_quit = false;  // TPHD_TEST_OVERLAY=quit: choose Quit Game once the menu is up
void quit_row(bool& open) {
#ifdef __ANDROID__
    bool close = false;
    bool ask = quit::bottom_row(true, &close);
    if (close) open = false;
#else
    (void)open;
    bool ask = quit::bottom_row(false, nullptr);
#endif
    if (ask) LOG("[quit] Settings > Quit Game: asking");
    auto request = g_quit_shortcut.load();
    if (request == QuitShortcut::PendingGame || request == QuitShortcut::PendingSettings) {
        const auto showing = request == QuitShortcut::PendingGame ? QuitShortcut::Game : QuitShortcut::Settings;
        if (g_quit_shortcut.compare_exchange_strong(request, showing)) {
            ask = true;
            LOG("[quit] shortcut: asking");
        }
    }
    if (g_test_quit && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
        g_test_quit = false;
        ask = true;
        LOG("[quit] test: Settings > Quit Game chosen");
    }
    // test runs: TPHD_TEST_QUIT_ANSWER=quit|cancel answers 1.5 s after the question shows (as on macOS)
    static const quitprompt::Answer test = quitprompt::test_answer([](const char* n) -> const char* { return getenv(n); });
    static double asked = -1;
    if (ask) asked = ImGui::GetTime();
    quit::Answer forced = quit::Answer::None;
    if (asked >= 0 && ImGui::GetTime() - asked >= 1.5) {
        if (test == quitprompt::Answer::Quit) forced = quit::Answer::Quit;
        if (test == quitprompt::Answer::Cancel) forced = quit::Answer::Cancel;
    }
    const bool back = navigation_pressed(input_map::face_input(input_map::kB));
    const auto answer = quit::dialog(ask, ss::in_gameplay(), back, forced);
    if (answer == quit::Answer::None) return;
    asked = -1;
    const bool return_to_game = g_quit_shortcut.exchange(QuitShortcut::None) == QuitShortcut::Game;
    if (answer == quit::Answer::Cancel) {
        if (back) g_pad_b_used = true;  // B answered: the menu stays open
        if (return_to_game) open = false;
        LOG("[quit] answer: Cancel; back to %s", return_to_game ? "game" : "Settings");
        return;
    }
    LOG("[quit] answer: Quit");
    // posted: the settings changes posted before (each one saved as it is made) are done first
    hostui::post([] { hostui::quit(); });
}

// The posture mod's bars, Sekiro's way: filling from the middle out, yellow turning red as they fill. Link's sits
// above the bottom edge and flashes white at a deflect; the enemy fought last has its bar near the top, with a red
// mark while a deathblow is open. The Boss health bar mod's bar sits above that.
void posture_bars(const mods::posture::Hud& h, ImVec2 size) {
    ImDrawList* d = ImGui::GetBackgroundDrawList();
    const float x = size.x / 2, w = std::min(size.x * 0.36f, 520.0f);
    auto bar = [&](float y, float w, float fill, float alpha) {
        if (alpha <= 0) return;
        const auto col = [&](int r, int g, int b, float a) { return IM_COL32(r, g, b, (int)(255 * a * alpha)); };
        const float f = std::clamp(fill, 0.0f, 1.0f), half = w / 2 * f;
        d->AddRectFilled({x - w / 2 - 2, y - 7}, {x + w / 2 + 2, y + 7}, col(12, 10, 8, 0.75f), 2);
        if (half > 0)
            d->AddRectFilled({x - half, y - 5}, {x + half, y + 5},
                             col(232 - (int)(3 * f), 197 - (int)(136 * f), 71 - (int)(33 * f), 1), 1);
        d->AddLine({x, y - 9}, {x, y + 9}, col(240, 230, 210, 0.9f), 1.5f);
    };
    bar(size.y * 0.86f, w, h.link, std::max(h.link_alpha, h.deflect));
    if (h.deflect > 0) {  // a deflect: the bar flashes white from the middle out
        const float y = size.y * 0.86f, half = w / 2 * (1.2f - h.deflect * 0.6f);
        d->AddRectFilled({x - half, y - 7}, {x + half, y + 7}, IM_COL32(255, 250, 235, (int)(220 * h.deflect)), 2);
    }
    const float y = size.y * 0.1f;
    bar(y, w * 0.8f, h.foe, h.foe_alpha);
    if (h.boss_alpha > 0) {  // the Boss health bar mod: above, from the left
        const float by = size.y * 0.065f, bw = w * 0.8f;
        d->AddRectFilled({x - bw / 2 - 2, by - 5}, {x + bw / 2 + 2, by + 5}, IM_COL32(12, 10, 8, 190), 2);
        d->AddRectFilled({x - bw / 2, by - 3}, {x - bw / 2 + bw * h.boss, by + 3}, IM_COL32(178, 32, 27, 255), 1);
    }
    if (h.foe_broken) {
        d->AddCircleFilled({x, y - 22}, 10, IM_COL32(205, 22, 18, 255));
        d->AddCircle({x, y - 22}, 11, IM_COL32(40, 0, 0, 220), 0, 2);
    }
}

void settings_window() {
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 ds = io.DisplaySize;
    // the Controls drawing wants room: that tab gets (almost) the whole picture
#ifdef __ANDROID__
    const ImVec2 size(ds.x * 0.98f, ds.y * 0.97f);
#else
    const ImVec2 size = shown_builtin() == kControls ? ImVec2(std::min(1240.0f, ds.x * 0.98f), std::min(720.0f, ds.y * 0.97f))
                                           : ImVec2(std::min(860.0f, ds.x * 0.94f), std::min(620.0f, ds.y * 0.92f));
#endif
    ImVec2 panelSize = size, panelPos(ds.x * 0.5f, ds.y * 0.5f);
    bool placement = shown_builtin() == kDisplay &&
                     (gfx::g_mode == gfx::kDrcPip || gfx::g_mode == gfx::kDrcAuto || gfx::g_mode == gfx::kDrcOff);
#ifdef __ANDROID__
    placement = placement && !gfx::g_has_drc_window;
#endif
    // Moving the panel out of the preview's way: never while dragging (the panel would jump under the
    // pointer), and only to a space that keeps it usable; otherwise it stays centred over the preview.
    static ImVec2 lastPanelSize, lastPanelPos;
    static bool lastPlaced = false;
    if (placement && lastPlaced && ImGui::IsAnyItemActive()) {
        panelSize = lastPanelSize, panelPos = lastPanelPos;
    } else if (placement) {
        const auto b = gfx::pip_box(pip_tv_box(), gfx::g_drc_aspect, gfx::g_pip_size, gfx::pip_position());
        const float gap = 8;
        const gfx::Box spaces[] = {
            {0, 0, std::max(0.0f, b.x - gap), ds.y},
            {b.x + b.w + gap, 0, std::max(0.0f, ds.x - b.x - b.w - gap), ds.y},
            {0, 0, ds.x, std::max(0.0f, b.y - gap)},
            {0, b.y + b.h + gap, ds.x, std::max(0.0f, ds.y - b.y - b.h - gap)}
        };
        auto usable = [&](gfx::Box area) { return std::min(area.w, size.x) * std::min(area.h, size.y); };
        auto best = spaces[0];
        for (auto area : spaces)
            if (usable(area) > usable(best)) best = area;
        const ImVec2 fitted(std::min(size.x, best.w), std::min(size.y, best.h));
        if (fitted.x >= size.x * 0.75f && fitted.y >= size.y * 0.6f) {
            panelSize = fitted;
            panelPos = ImVec2(best.x + best.w / 2, best.y + best.h / 2);
        }
    }
    lastPlaced = placement, lastPanelSize = panelSize, lastPanelPos = panelPos;
    ImGui::SetNextWindowPos(panelPos, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(panelSize, ImGuiCond_Always);
    ImGuiWindowFlags fl = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                          ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking;  // docking: the editor's panels only
    bool open = true;
    if (U.just_opened) {
        ImGui::SetNextWindowFocus();  // keyboard / controller navigation starts in the menu
        U.just_opened = false;
    }
    if (ImGui::Begin("Twilight Princess HD  -  Settings", &open, fl)) {
        const std::vector<ext::ShownTab>& tabs = ext::tabs();  // built-in and added (extensions.h)
        // L / R on a controller switch tabs
        if (U.cap_action < 0 && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
            // in Mods (or an added tab with sub-tabs), L / R move between its areas first
            auto areas = [](int builtin, int direction) {
                if (builtin == kControls) {
                    const int next = U.controls_page + direction;
                    if (next < 0 || next >= 3) return false;
                    U.select_controls_page = next;
                    return true;
                }
                return false;
            };
            for (int direction : {-1, +1})
                if (navigation_pressed(direction < 0 ? input_map::kPadLB : input_map::kPadRB))
                    if (const int t = ext::shoulder(U.tab, direction, areas); t >= 0) U.select_tab = t;
        }
        restart_notice_frame(true);
        if (ImGui::BeginTabBar("tabs", ImGuiTabBarFlags_FittingPolicyShrink)) {
            for (int i = 0; i < int(tabs.size()); i++) {
                if (!tabs[i].visible()) continue;  // a tab only some launches have (the world editor's, with --editor)
                ImGuiTabItemFlags f = U.select_tab == i ? ImGuiTabItemFlags_SetSelected : 0;
                if (ImGui::BeginTabItem(tabs[i].name.c_str(), nullptr, f)) {
                    if (U.tab != i) U.cap_action = -1, g_capturing_keys = false, U.cap_note.clear();
                    U.tab = i;
                    // the page ends one row above the bottom of the window: the bottom row (quit_row)
                    ImGui::BeginChild("page", ImVec2(0, -ImGui::GetFrameHeightWithSpacing()), ImGuiChildFlags_NavFlattened);
                    switch (tabs[i].builtin) {
                    case kSaves: tab_saves(); break;
                    case kGraphics: tab_graphics(); break;
                    case kDisplay: tab_display(); break;
                    case kAudio: tab_audio(); break;
                    case kMods: tab_mods(); break;
                    case kControls: tab_controls(); break;
                    case kShortcuts: tab_shortcuts(); break;
                    case kAbout: tab_about(); break;
                    default: if (tabs[i].draw) tabs[i].draw(); break;  // an added tab
                    }
                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
            }
            U.select_tab = -1;
            ImGui::EndTabBar();
        }
        quit_row(open);
        controller_setup_frame();  // the controller setup and its offer, over any tab
        touch_question_frame();    // the first-start touch controls question (P8)
    }
    ImGui::End();
    // B (not while choosing an input or in a list) or the close button closes the menu
    if (!open) set_open(false, OpenReason::CloseButton);
    if (U.cap_action < 0 && navigation_pressed(input_map::face_input(input_map::kB)) && !g_pad_b_used && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
        set_open(false, OpenReason::B);
    g_pad_b_used = false;
}

}  // namespace

// ---------------------------------------------------------------- API
bool is_open() { return g_open.load(std::memory_order_relaxed); }
static std::atomic<bool> g_shortcut_took{false};  // a platform shortcut took a poll's input (shortcut_took_input)
void activate_shortcut(int action, KeyOrigin origin) {
    using namespace input_map;
    if (action < 0 || action >= kShortcutCount) return;
    if (action == kSettings) { set_open(!is_open(), OpenReason::F1, origin); return; }
    if (action == kQuit) {
        if (g_capturing_keys.load() || g_external_capture.load() || g_dialog_open.load() || text_entry::active()) return;
        auto expected = QuitShortcut::None;
        const auto request = is_open() ? QuitShortcut::PendingSettings : QuitShortcut::PendingGame;
        if (!g_quit_shortcut.compare_exchange_strong(expected, request)) return;
        set_open(true, OpenReason::API, origin);
        if (!is_open()) g_quit_shortcut = QuitShortcut::None;  // no visible window to host the question
        return;
    }
    LOG("[shortcuts] %s", shortcut_info(action).id);
    hostui::post([action] {
        if (action >= kSave1 && action <= kSave5) { ss::request_save(action - kSave1 + 1); return; }
        if (action >= kLoad1 && action <= kLoad5) { ss::request_load(action - kLoad1 + 1); return; }
        switch (action) {
        case kFullscreen: hostui::set_fullscreen(!hostui::fullscreen()); break;
        case kPhoto: screenshot::request(); break;
        case kResolution: {
            const float scales[] = {1, 4.0f / 3, 1.5f, 2};
            float next = scales[0];
            for (float scale : scales) if (scale > hostui::res_scale() + 0.01f) { next = scale; break; }
            hostui::set_res_scale(next); break;
        }
        case kAniso: if (render::feature_available(render::kFeatureAniso)) render::set_aniso(!render::aniso()); break;
        case kInterpolation: interp::toggle_fps(60); break;
        case kFXAA: if (render::feature_available(render::kFeatureFXAA)) render::set_fxaa(!render::fxaa()); break;
        case kPiP:
            if (hostui::drc_mode() != gfx::kDrcPip) { hostui::set_drc_mode(gfx::kDrcPip); hostui::show_drc(true); }
            else hostui::show_drc(!hostui::drc_shown());
            break;
        case kPerformance:  // off -> minimal -> full -> off
            set_perf_mode(perf_mode() == PerfOverlay::Off ? PerfOverlay::Minimal
                          : perf_mode() == PerfOverlay::Minimal ? PerfOverlay::Full : PerfOverlay::Off);
            break;
        case kMute: {
            static float before = 1;
            float v = audio::master_volume(); if (v > 0) before = v;
            audio::set_master_volume(v > 0 ? 0 : before); break;
        }
        case kVolumeDown: audio::set_master_volume(std::max(0.0f, audio::master_volume() - 0.05f)); break;
        case kVolumeUp: audio::set_master_volume(std::min(1.0f, audio::master_volume() + 0.05f)); break;
        default: break;
        }
        hostui::graphics_changed();
    });
}
void offer_controller_setup(const std::string& guid, const std::string& name) {
    {
        std::lock_guard<std::mutex> lk(g_offer_mu);
        for (const auto& o : g_offers)
            if (o.first == guid && o.second == name) return;
        g_offers.emplace_back(guid, name);
    }
    LOG("[input] new controller %s: the controller setup is offered", name.c_str());
    if (!is_open()) {
        g_setup_opened_menu = true;
        set_open(true, OpenReason::API);
    }
}
void external_binding_capture(bool active) {
    if (active) { g_external_capture = true; g_external_capture_finished = false; }
    else if (g_external_capture.load()) {
        g_external_capture_finished = true; // publish before releasing the active capture flag
        g_external_capture = false;
    }
}
// The held-Select Settings shortcut is on: Select is no other shortcut's modifier and no binding capture runs
// (poll_controller_shortcuts opens Settings with it; hold_select_for_settings keeps Select from the game meanwhile).
static bool select_hold_shortcut(const input_map::Mapping& m) {
    for (const auto& b : m.shortcuts) if (b.hold == input_map::kPadOptions && b.button) return false;
    return !g_capturing_keys.load();
}
void poll_controller_shortcuts(const float* values) {
    if (g_no_host && !getenv("TPHD_TEST_PAD")) return;
    PadValues pad;
    std::copy(values, values + input_map::kPadCount, pad.begin());
    static ReleaseGate capture_gate;
    capture_gate.filter(pad.data(), g_capturing_keys.load() || g_external_capture.load() || g_external_capture_finished.exchange(false));
    // the platform's shortcuts (extensions.h) first: the inputs one takes stay from the settings shortcut
    // until released, and from the game (shortcut_took_input)
    if (!ext::shortcuts().empty() && ext::poll_shortcuts(pad, is_open())) g_shortcut_took = true;
    static input_map::ShortcutPoll bindings;
    const auto m = input_map::current();
    const PadValues available = pad;
    const auto pressed = bindings.poll(m, available.data(), pad.data());
    // issue #267: a background controller press never opens Settings (settings_shortcut.h)
    const bool may_open = controller_may_open_settings(input::window_focused(), input::background_controllers());
    auto activate = [&](int a) {
        if (a == input_map::kQuit && !is_open() && !may_open) return;
        if (a == input_map::kSettings) {
            const auto& b = m.shortcuts[a];
            if (!is_open() && !may_open) return;
            set_open(!is_open(), !b.hold && b.button == input_map::kPadHome ? OpenReason::Home : OpenReason::API);
        } else activate_shortcut(a);
    };
    if (!captures()) for (int a : pressed) activate(a);
    else for (int a : pressed) if (a == input_map::kSettings && !g_capturing_keys.load()) activate(a);
    static SettingsShortcut shortcut;
    const auto action = shortcut.poll(now_s(), select_hold_shortcut(m) && pad[input_map::kPadOptions] > 0.5f,
                                     false, is_open()); // Home is an ordinary, remappable Settings binding.

    if (action == SettingsShortcut::Close || (action == SettingsShortcut::Open && may_open))
        set_open(action == SettingsShortcut::Open, shortcut.reason());
}
void hold_select_for_settings(uint64_t device, float* game) {
    static std::mutex mu;
    static std::map<uint64_t, SelectForGame> states;
    if (g_no_host && !getenv("TPHD_TEST_PAD")) return;
    // while a Select hold could open Settings (the conditions of poll_controller_shortcuts)
    const bool active = select_hold_shortcut(input_map::current()) && !is_open() &&
        controller_may_open_settings(input::window_focused(), input::background_controllers());
    std::lock_guard<std::mutex> lk(mu);
    game[input_map::kPadOptions] = states[device].filter(now_s(), game[input_map::kPadOptions], active);
}
bool shortcut_took_input() { return g_shortcut_took.exchange(false); }

void set_open(bool open, OpenReason reason, KeyOrigin origin) {
#ifdef TPHD_SDL_HOST
    if (open && window_target::selected.load() == window_target::Window::None) return;
#endif
    if (g_open.exchange(open) == open) return;
    if (!open) {
        g_dialog_open = false;
        g_quit_shortcut = QuitShortcut::None;
    }
    for (auto& k : g_held_keys) k = false;
    input::release_keys();  // keys held now belong to the menu (opening) or are not stuck in the game (closing)
    if (open) {
        U.just_opened = true;
        U.slots_time = -1;
        g_binding_choice_due = true;  // Controls opens on the controller in use again
    }
    const auto message = open_message(open, reason, origin, render::frame_count());
    LOG("%s", message.c_str());
}
// inputs still held when the overlay closes stay from the game in the hosts' input pumps (release_gate.h)
bool blocks_input() { return captures(); }
// A platform's input layer (extensions.h, the world editor): its mode while the menu is closed, and
// whether its overlay windows were under the pointer at the last frame.
std::atomic<bool> g_layer_mouse{false};
std::atomic<float> g_quit_pointer_x{-1}, g_quit_pointer_y{-1};
int layer_mode() {
    if (!ext::sealed() || is_open()) return 0;
    const auto& layer = ext::input_layer();
    return layer.mode ? layer.mode() : 0;
}
bool layer_takes_pointer() {
    const int m = layer_mode();
    return m == 1 || (m == 2 && g_layer_mouse.load());
}
bool pointer_layer_active() { return layer_mode() != 0; }
bool captures() { return is_open() || text_entry::active(); }
bool dialog_open() { return is_open() && g_dialog_open.load(); }
bool alive() { return now_s() - g_last_frame.load(std::memory_order_relaxed) < 1.0; }
PerfOverlay perf_mode() { return PerfOverlay(g_perf.load(std::memory_order_relaxed)); }
bool perf_shown() { return perf_mode() != PerfOverlay::Off; }
void set_perf_mode(PerfOverlay mode) {
    g_perf = int(mode);
    // settings.ini keeps 1 = full (files from before the minimal mode), 2 = minimal
    const char* saved = mode == PerfOverlay::Full ? "1" : mode == PerfOverlay::Minimal ? "2" : "0";
    hostui::post([saved] { hostui::set("perfOverlay", saved); });
}
void set_perf_shown(bool on) { set_perf_mode(on ? PerfOverlay::Full : PerfOverlay::Off); }

void focus_lost() {
    for (auto& k : g_held_keys) k = false;
    if (captures()) push({Event::Focus});
}

bool key(int code, bool down, bool repeat, int mods, KeyOrigin origin) {
    if (g_no_host_keys) return false;
#ifdef __ANDROID__
    if (!getenv("TPHD_ANDROID_KEYBOARD") && !captures()) return false;
#endif
#ifdef __ANDROID__
    const int action = getenv("TPHD_ANDROID_KEYBOARD") ? input_map::shortcut_for_key(input_map::current(), code, mods) : -1;
#else
    const int action = input_map::shortcut_for_key(input_map::current(), code, mods);
#endif
    const bool escape = code == kVK_Escape;
    // Next, an action of a platform layer (the world editor's placing, handle drag or quest connection):
    // the first Esc cancels it, its release and repeats stay with it; Settings opens on an Esc with nothing
    // to cancel.
    static LayerEscape layer_escape;
    if (escape) {
        static const std::function<bool()> none;
        const bool active = !captures() && layer_mode() != 0;  // layer_mode: only once the registry is sealed
        if (layer_escape.route(down, repeat, active, active ? ext::input_layer().cancel : none)) return true;
    }
    // Inside Settings or the game's text prompt Esc keeps its own meaning (close, cancel) below,
    // also when it is the Settings key.
    const bool settings = action == input_map::kSettings && !(escape && captures());
    if (!g_capturing_keys.load() && action >= 0 && (settings || !captures())) {
        static ToggleGuard settingsGuard;
        const bool activate = settings ? settingsGuard.press(down, repeat, now_s()) : down && !repeat;
        if (activate && settings && escape) set_open(!is_open(), OpenReason::Esc, origin);
        else if (activate) activate_shortcut(action, origin);
        return true;
    }
    if (const int layer = text_entry::active() ? 0 : layer_mode()) {
        // the world editor's overlays: their key handler first (Tab), then Dear ImGui sees the key too;
        // the game keeps it unless a text field of the overlays has the keyboard
        const bool typing = g_wants_text.load();
        const auto& filter = ext::input_layer().key;
        if (filter && filter(code, down, repeat, typing)) return true;
        if (layer == 1 || typing) {
            if (code >= 0 && code < 256 && !repeat) g_held_keys[code] = down;
            push({Event::Key, code, down, 0, 0, mods});
        }
        if (typing) return true;
    }
    if (!is_open()) {
        // the game's text prompt (text_entry.h) has the keyboard while it shows; F1 above still opens the menu
        if (!text_entry::active()) return false;
        text_entry::key(code, down, repeat);
        return true;
    }
    if (code >= 0 && code < 256 && !repeat) g_held_keys[code] = down;
    if (g_capturing_keys.load()) {
        if (down && !repeat) {
            g_capture_mods = mods; g_capture_key = code;
        }
        return true;
    }
    // a dialog or a list in Settings: Esc closes that (popup.h), the menu stays
    if (code == kVK_Escape && g_dialog_open.load()) {
        push({Event::Key, code, down, 0, 0, mods});
        return true;
    }
    if (code == kVK_Escape && down && !repeat) {
        set_open(false, OpenReason::Esc, origin);
        return true;
    }
    push({Event::Key, code, down, 0, 0, mods});
    return true;
}
bool text(const char* utf8) {
    if ((!is_open() && !(layer_mode() && g_wants_text.load())) || g_no_host_keys || !utf8 || !*utf8) return false;
    Event e{Event::Text};
    e.text = utf8;
    push(e);
    return true;
}
void set_clipboard_text(const char* utf8) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_clipboard = utf8 ? utf8 : "";
}
bool wants_text() { return (is_open() || layer_mode() != 0) && g_wants_text.load(); }
void set_stereo_pointer_visible(bool visible) { g_stereo_pointer_visible=visible; }
bool mouse_move(float nx, float ny, bool touch) {
    g_quit_pointer_x = nx; g_quit_pointer_y = ny;
    const int layer = layer_mode();
    if (g_no_host_mouse || (!captures() && stereo::requestedMode==stereo::Off && !layer)) return false;
    push({Event::MousePos, 0, false, nx, ny, 0, touch});
    return captures() || layer_takes_pointer();
}
void test_pointer(float nx, float ny, bool down) {
    g_quit_pointer_x = nx; g_quit_pointer_y = ny;
    push({Event::MousePos, 0, false, nx, ny, 0, false});
    push({Event::MouseButton, 0, down, 0, 0, 0, false});
}
// The capture and navigation order is shared with the game-free SDL UI regression.
void prepare_menu_input(ImGuiIO& io, bool open, bool mouse_used) {
    U.capture_completed = false;
    const bool capturing_at_start = U.cap_action >= 0;
    apply_capture();
    std::copy(std::begin(U.prev), std::end(U.prev), U.nav_prev.begin());
    std::copy(std::begin(U.values), std::end(U.values), U.nav_values.begin());
    const auto quit = g_quit_shortcut.load();
    const bool opening_quit = quit == QuitShortcut::PendingGame || quit == QuitShortcut::PendingSettings;
    // The opening chord must not activate a Settings control before the confirmation is drawn.
    U.capture_navigation_gate.filter(U.nav_values.data(), capturing_at_start || U.capture_completed || opening_quit);
    const int face[4] = {input_map::face_input(input_map::kA), input_map::face_input(input_map::kB),
                          input_map::face_input(input_map::kX), input_map::face_input(input_map::kY)};
    U.gamepad_navigation.feed(io, U.nav_values.data(), U.nav_prev.data(), open && U.cap_action < 0 && !capturing_at_start, mouse_used, face);  // the text prompt reads the controller itself
    popup::controller_nav() = (io.ConfigFlags & ImGuiConfigFlags_NavEnableGamepad) != 0;  // dialogs: a selection, stick scrolling
}
bool pointer_shortcut(int code, bool down) {
    if (g_no_host_mouse || captures()) return false;
    const int action = input_map::shortcut_for_key(input_map::current(), code, 0);
    if (action < 0) return false;
    if (down) activate_shortcut(action);
    return true;
}
bool mouse_button(int button, bool down, bool touch) {
    if (!captures() && layer_takes_pointer() && !g_no_host_mouse) {
        if (button >= 0 && button < 5) push({Event::MouseButton, button, down, 0, 0, 0, touch});
        return true;
    }
    if (!captures() || g_no_host_mouse) return false;
    if (button < 0 || button >= 5) return true;
    if (!touch && g_capturing_keys.load() && down) {
        g_capture_mods = 0; g_capture_key = input_map::kMouse1 + button;
        return true;
    }
    push({Event::MouseButton, button, down, 0, 0, 0, touch});
    return true;
}
bool mouse_wheel(float dx, float dy) {
    if (!captures() && layer_takes_pointer() && !g_no_host_mouse) {
        push({Event::Wheel, 0, false, dx, dy, 0});
        return true;
    }
    if (!captures() || g_no_host_mouse) return false;
    if (g_capturing_keys.load() && dy != 0) {
        g_capture_mods = 0; g_capture_key = dy > 0 ? input_map::kWheelUp : input_map::kWheelDown;
        return true;
    }
    push({Event::Wheel, 0, false, dx, dy, 0});
    return true;
}
void set_android_screen_dpi(float dpi) { g_android_dpi = dpi; }
void set_density(float d) { g_density = d > 0.5f ? d : 1.0f; }

ImDrawData* frame(float pw, float ph, void (*renderer_init)()) {
    static TestSwitch test = parse_test();
    static bool prefs_read = false;
    if (!prefs_read) {
        prefs_read = true;
        std::string v;
        if (hostui::get("perfOverlay", v))
            g_perf = int(v == "1" ? PerfOverlay::Full : v == "2" ? PerfOverlay::Minimal : PerfOverlay::Off);
        // GamePad or Pro Controller: the game's start-up prompt chooses (hle/pad_choice.h), not a saved setting
        // the saved rumble choice (TPHD_RUMBLE wins)
        if (!rumble::env_override() && hostui::get("rumble", v)) rumble::set_enabled(v != "0");
#ifdef __ANDROID__
        if (!phone_rumble::env_override() && hostui::get("phoneRumble", v)) phone_rumble::choice = phone_rumble::parse(v.c_str());
#endif
        // the saved dynamic resolution (TPHD_DYNRES_MIN wins)
        if (!dynres::min_from_env() && hostui::get("dynResMin", v)) dynres::set_min(strtof(v.c_str(), nullptr));
        // the saved gyro settings (TPHD_GYRO overrides the source)
        hostui::post([] { load_gyro(); });
    }
    if (!test.done && render::frame_count() + 1 >= test.at) {
        test.done = true;
        if (test.tab >= 0) U.select_tab = U.tab = test.tab;
        if (test.open) set_open(true);
        if (test.quit) g_test_quit = true;
        if (test.perf) g_perf = int(PerfOverlay::Full);
        if (test.perf_minimal) g_perf = int(PerfOverlay::Minimal);
        LOG("[overlay] test switch: %s", getenv("TPHD_TEST_OVERLAY"));
    }
    // TPHD_TEST_OVERLAY_CLOSE=<TV frame>: the menu closed again (a test that opened it goes on playing)
    static uint64_t test_close = getenv("TPHD_TEST_OVERLAY_CLOSE") ? strtoull(getenv("TPHD_TEST_OVERLAY_CLOSE"), nullptr, 10) : 0;
    if (test_close && render::frame_count() + 1 >= test_close) {
        test_close = 0;
        set_open(false);
        LOG("[overlay] test switch: closed");
    }
#ifdef TPHD_HAS_VULKAN
    // debug: TPHD_TEST_PRESENT_MODE=mailbox@330 picks Graphics > Presentation at TV frame 330, as the
    // radio button does (the swapchains are recreated)
    static const char* tpm = getenv("TPHD_TEST_PRESENT_MODE");
    if (tpm) {
        const char* at = strchr(tpm, '@');
        if (render::frame_count() + 1 >= (at ? strtoull(at + 1, nullptr, 10) : 1)) {
            std::string m(tpm, at ? at - tpm : strlen(tpm));
            int mode = m == "mailbox" ? gfxvk::kPresentMailbox : m == "immediate" ? gfxvk::kPresentImmediate : gfxvk::kPresentFifo;
            LOG("[overlay] test: presentation %s", m.c_str());
            post_changed([mode] { gfxvk::set_present_mode(mode); });
            tpm = nullptr;
        }
    }
#endif
    // debug: TPHD_TEST_PROFILING=1@600 (or 0@N) sets Graphics > Detailed performance profiling at TV
    // frame N, as the checkbox does (saved too)
    static const char* tprof = getenv("TPHD_TEST_PROFILING");
    if (tprof) {
        const char* at = strchr(tprof, '@');
        if (render::frame_count() + 1 >= (at ? strtoull(at + 1, nullptr, 10) : 1)) {
            const bool on = tprof[0] == '1';
            LOG("[overlay] test: detailed performance profiling %s", on ? "on" : "off");
            rprof::set_requested(on);
            hostui::post([on] { hostui::set(rprof::kSettingKey, on ? "1" : "0"); });
            tprof = nullptr;
        }
    }
    // debug: TPHD_TEST_BG_SHADERS=fast@600 (or 0@N) sets Graphics > Shader compile at TV frame N, as the
    // radio buttons do (saved too)
    static const char* tbg = getenv("TPHD_TEST_BG_SHADERS");
    if (tbg) {
        const char* at = strchr(tbg, '@');
        if (render::frame_count() + 1 >= (at ? strtoull(at + 1, nullptr, 10) : 1)) {
            const std::string value(tbg, at ? size_t(at - tbg) : strlen(tbg));
            const auto l = bgshaders::parse_level(value.c_str());
            LOG("[overlay] test: shader compile %s", bgshaders::level_name(l));
            bgshaders::set_level(l);
            hostui::post([l] { hostui::set(bgshaders::kSettingKey, bgshaders::level_value(l)); });
            tbg = nullptr;
        }
    }
    const double t = now_s();
    if (U.last_present > 0) {
        U.frame_ms[U.frame_i] = (float)((t - U.last_present) * 1000.0);
        U.frame_i = (U.frame_i + 1) % 120;
    }
    U.last_present = t;
    g_last_frame = t;
    g_average.sample(t, gx2::flips_presented(), interp::executed_steps(), int(render::active()),
                     interp::mode(), interp::fps(), hostui::res_scale());
#if TPHD_DECOMP
    g_t60_rate.sample(t);
#endif
    read_controller();
    // the game's text prompt shows unless the menu is open over it (the menu has the input then)
    const PerfOverlay perfMode = perf_mode();
    const bool open = is_open(), perf = perfMode != PerfOverlay::Off, text = !open && text_entry::active();
    if (tphd_trace::enabled()) {
        tphd_trace::sink = [](const char* line) { LOG("[overlay-trace] %s",line); };
        tphd_trace::open = open;
        static bool was_open = false;
        if (open && !was_open) { U.gamepad_navigation.reset_trace(); tphd_trace::emit("open frame=%d", U.init ? ImGui::GetFrameCount() : 0); }
        was_open = open;
    }
    perf::set_demand(perf, open && shown_builtin() == kGraphics, perfMode == PerfOverlay::Full);
    // Headless report QA uses the same formatter as the clipboard button; no clipboard mutation.
    // TPHD_TEST_PERF_REPORT=file (at TPHD_TEST_PERF_REPORT_AT presented frames, default 300), or
    // file@frames,file@frames,... for several reports in one run
    struct TestReport { std::string path; uint64_t at; bool written; };
    static std::vector<TestReport> testReports = [] {
        std::vector<TestReport> list;
        const char* e = getenv("TPHD_TEST_PERF_REPORT");
        const char* a = getenv("TPHD_TEST_PERF_REPORT_AT");
        const uint64_t defaultAt = a ? strtoull(a, nullptr, 10) : 300;
        for (std::string rest = e ? e : ""; !rest.empty();) {
            const size_t comma = rest.find(',');
            std::string item = rest.substr(0, comma);
            rest = comma == std::string::npos ? "" : rest.substr(comma + 1);
            const size_t at = item.rfind('@');
            if (at != std::string::npos && at + 1 < item.size() && isdigit((unsigned char)item[at + 1]))
                list.push_back({item.substr(0, at), strtoull(item.c_str() + at + 1, nullptr, 10), false});
            else if (!item.empty()) list.push_back({item, defaultAt, false});
        }
        return list;
    }();
    for (TestReport& r : testReports)
        if (!r.written && gx2::flips_presented() >= r.at)
            if (FILE* f = fopen(r.path.c_str(), "w")) {
                const std::string report = performance_report();
                fwrite(report.data(), 1, report.size(), f); fclose(f);
                r.written = true;
            }
    // save state notices (saved, refused during a cutscene, loaded into another Quest Log) show over the
    // game for a few seconds while the menu is closed (the window title is not visible everywhere)
    std::string toast = open ? std::string() : ss::last_message();
    // the platform's layers over the game (extensions.h): which draw this frame; their notice replaces
    // the save state notice
    const std::vector<ext::FrameLayer>& layers = ext::frame_layers();
    static std::vector<const ext::FrameLayer*> drawn_layers;
    drawn_layers.clear();
    if (!open)
        for (const ext::FrameLayer& layer : layers) {
            std::string line;
            if (layer.wanted(line)) drawn_layers.push_back(&layer);
            if (!line.empty()) toast = std::move(line);
        }
    const bool stereoPointer=stereo::frame.mode!=stereo::Off && g_stereo_pointer_visible.load()
#ifdef TPHD_SDL_HOST
        && window_target::selected.load()==window_target::Window::TV
#endif
        ;
    U.linearized = false;
    const mods::posture::Hud bars = mods::posture::hud();
    const bool quiet = open || mods::photo::active();  // the menu, or photo mode: no bars or timer over the game
    const bool posture = !quiet && (bars.link_alpha > 0 || bars.foe_alpha > 0 || bars.deflect > 0 || bars.boss_alpha > 0);
    const double timer = quiet ? -1 : mods::builtin::timer();
    if (!open) gfx::g_pip_preview=false;
    if (!open && !perf && !text && toast.empty() && !guesthud::active() && !posture && timer < 0 && !stereoPointer && drawn_layers.empty()) {
        if (U.init) {  // forget events and pressed keys while nothing is shown
            std::lock_guard<std::mutex> lk(g_mu);
            g_events.clear();
        }
        return nullptr;
    }
    if (pw < 16 || ph < 16) return nullptr;
    if (!U.init) {
        init_context();
        if (renderer_init) renderer_init();
    }
    ImGuiIO& io = ImGui::GetIO();
    // UI scale: HiDPI backing scale, and larger on large windows (a TV across the room)
#ifdef __ANDROID__
    static const bool loadedUiSize = [] {
        std::string saved;
        if (hostui::get("uiSize", saved)) g_ui_size = std::clamp(atoi(saved.c_str()), 0, 3);
        return true;
    }();
    (void)loadedUiSize;
    // phones get a more compact layout than tablets and handhelds (mobile_ui.h); a UI size the player chose decides
    const mobile_ui::Layout ui = mobile_ui::layout(g_android_dpi, g_density, g_ui_size, float(pw), float(ph));
    mobile_ui::apply_touch_style(ImGui::GetStyle(), ui);
    const float scale = ui.scale;
#else
    const float scale = mobile_ui::desktop_scale(g_density.load(), float(ph));
#endif
    io.DisplaySize = ImVec2(pw / scale, ph / scale);
    io.DisplayFramebufferScale = ImVec2(scale, scale);
    io.MouseDrawCursor=stereoPointer;
    // Refresh a stationary pointer too: resizing/HiDPI can change DisplaySize.
    const ImVec2 pointer=pointer_position(U.mouse_position.x,U.mouse_position.y,io.DisplaySize);
    overlay_trace::mouse_pos(io,pointer.x,pointer.y);
    io.DeltaTime = U.last_time > 0 ? (float)std::clamp(t - U.last_time, 1e-4, 0.25) : 1.0f / 60.0f;
    U.last_time = t;
    std::vector<Event> events;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        events.swap(g_events);
    }
    bool mouse_used = false;
    for (const Event& e : events) {
        if (tphd_trace::enabled() && open && e.kind == Event::Key)
            tphd_trace::emit("event kind=%d code=%d down=%d x=%.6f y=%.6f mods=%d", int(e.kind), e.code, e.down, e.x, e.y, e.mods);
        switch (e.kind) {
        case Event::Key:
            io.AddKeyEvent(ImGuiMod_Shift, e.mods & kShift);
            io.AddKeyEvent(ImGuiMod_Ctrl, e.mods & kCtrl);
            io.AddKeyEvent(ImGuiMod_Alt, e.mods & kAlt);
            io.AddKeyEvent(ImGuiMod_Super, e.mods & kSuper);
            if (ImGuiKey k = imgui_key(e.code); k != ImGuiKey_None) io.AddKeyEvent(k, e.down);
            break;
        case Event::MousePos:
            io.AddMouseSourceEvent(e.touch ? ImGuiMouseSource_TouchScreen : ImGuiMouseSource_Mouse);
            mouse_used |= e.x != U.mouse_position.x || e.y != U.mouse_position.y;
            U.mouse_position = ImVec2(e.x, e.y);
            {
                const ImVec2 p=pointer_position(e.x,e.y,io.DisplaySize);
                overlay_trace::mouse_pos(io,p.x,p.y);
            }
            break;
        case Event::MouseButton: io.AddMouseSourceEvent(e.touch ? ImGuiMouseSource_TouchScreen : ImGuiMouseSource_Mouse); mouse_used = true; overlay_trace::mouse_button(io, e.code, e.down); break;
        case Event::Wheel: mouse_used |= e.x != 0 || e.y != 0; overlay_trace::wheel(io, e.x, e.y); break;
        case Event::Text: io.AddInputCharactersUTF8(e.text.c_str()); break;
        case Event::Focus:
            // Clear ImGui keys/buttons in event order; the overlay stays active on the other window.
            release_focus_inputs(io);
            break;
        default: break;
        }
    }
    prepare_menu_input(io, open, mouse_used);
    merge_japanese_font();
    ImGui::NewFrame();
    touch_question_check(open);
    const int layer = open ? 0 : layer_mode();
    g_wants_text = (open || layer) && io.WantTextInput;
    guesthud::frame();
    if (posture) posture_bars(bars, io.DisplaySize);
    if (timer >= 0) {  // the Timer mod: top middle, h:mm:ss.cc
        const int cs = (int)(timer * 100);
        char s[32];
        snprintf(s, sizeof s, "%d:%02d:%02d.%02d", cs / 360000, cs / 6000 % 60, cs / 100 % 60, cs % 100);
        const float size = ImGui::GetFontSize() * 1.3f;
        const ImVec2 w = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0, s);
        const ImVec2 at(io.DisplaySize.x / 2 - w.x / 2, io.DisplaySize.y * 0.02f);
        ImDrawList* d = ImGui::GetBackgroundDrawList();
        d->AddText(ImGui::GetFont(), size, {at.x + 1, at.y + 1}, IM_COL32(0, 0, 0, 200), s);
        d->AddText(ImGui::GetFont(), size, at, IM_COL32(255, 250, 235, 255), s);
    }
    gfx::g_pip_preview=false;
    if (open) settings_window();
    g_dialog_open = open && ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    pip_live_drag();
    if (text) {
        float pad[input_map::kPadCount];
        std::copy(std::begin(U.values), std::end(U.values), pad);
        if (g_no_host) test_pad(pad);  // TPHD_TEST_PAD drives the on-screen keyboard in test runs
        if (text_entry::draw(pad)) {
            // answered: the button that confirmed stays from the game until released (release_gate.h)
            for (auto& k : g_held_keys) k = false;
        }
    }
    bool covered = false;  // a platform layer drew over the whole picture: no notice
    for (const ext::FrameLayer* layer : drawn_layers) covered |= layer->draw(io.DisplaySize.x, io.DisplaySize.y);
    if (perfMode == PerfOverlay::Full) perf_window(open);
    else if (perfMode == PerfOverlay::Minimal) perf_line();
    if (!toast.empty() && !covered) {
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y - 24), ImGuiCond_Always, ImVec2(0.5f, 1.0f));
        ImGui::SetNextWindowBgAlpha(0.7f);
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(io.DisplaySize.x * 0.8f, FLT_MAX));
        const ImGuiWindowFlags fl = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                    ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
        if (ImGui::Begin("##savestate_notice", nullptr, fl)) {
            ImGui::PushTextWrapPos(io.DisplaySize.x * 0.75f);
            ImGui::TextUnformatted(toast.c_str());
            ImGui::PopTextWrapPos();
        }
        ImGui::End();
    }
    g_layer_mouse = !open && layer && io.WantCaptureMouse;
    // test aid: TPHD_TEST_LOG_HOVER=1 logs the window under the pointer when it changes, and each click
    static const bool log_hover = getenv("TPHD_TEST_LOG_HOVER") != nullptr;
    if (log_hover) {
        static std::string last;
        const ImGuiWindow* hw = ImGui::GetCurrentContext()->HoveredWindow;
        std::string now = hw ? hw->Name : "(none)";
        const ImGuiID hid = ImGui::GetHoveredID();
        if (now != last || io.MouseClicked[0] || io.MouseClicked[1])
            LOG("[overlay] hover: %s id %08x at %.0f %.0f (layer %d, clicked %d/%d, open %d)", now.c_str(), hid, io.MousePos.x,
                io.MousePos.y, layer, io.MouseClicked[0], io.MouseClicked[1], open);
        if (io.MouseClicked[0]) {  // the windows under the pointer's reach, back to front
            std::string order;
            for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
                if (w->Active && (!(w->Flags & ImGuiWindowFlags_ChildWindow) || w->DockNode))
                    order += std::string(w->Name) + (w->DockNode ? " (docked)" : "") + " | ";
            LOG("[overlay] windows back to front: %s", order.c_str());
        }
        last = std::move(now);
    }
    ImGui::Render();
    overlay_trace::state();
    return ImGui::GetDrawData();
}

void linearize_colors(ImDrawData* d,bool fresh_copy) {
    if (!d || (!fresh_copy && U.linearized)) return;
    if (!fresh_copy) U.linearized = true;
    static uint8_t table[256];
    static bool made = false;
    if (!made) {
        for (int i = 0; i < 256; i++) {
            float c = i / 255.0f;
            c = c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
            table[i] = (uint8_t)std::lround(c * 255.0f);
        }
        made = true;
    }
    for (ImDrawList* l : d->CmdLists)
        for (ImDrawVert& v : l->VtxBuffer) {
            uint32_t c = v.col;
            v.col = (c & 0xFF000000u) | (uint32_t)table[(c >> 16) & 0xFF] << 16 | (uint32_t)table[(c >> 8) & 0xFF] << 8 |
                    table[c & 0xFF];
        }
}

}  // namespace overlay
