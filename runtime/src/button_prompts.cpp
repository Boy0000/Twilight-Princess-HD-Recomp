// Button prompts (button_prompts.h). TP HD keeps the Wii version's 2D layouts (res/LayoutRevo) and gives each of
// their textures an HD replacement in the layout's .pack.gz, found by a path this function builds from the Wii
// resource name (02B889F4): out = "/tex/" (or "/geo/" for models) + the path after "/res/", formatted with
// "/%s/%s.%s" or "/%s/%s/%s.%s" and the extension "gtx" (or "gmx"). It runs once per texture when an archive is
// mounted, so a texture handed out under another name is the one the game draws wherever it uses it.
//
// The HD prompts (HUD diamond and action button, menus' Confirm/Back, message Next, map, item ring) are the
// tr_{a,b,x,y}_btn_* icons.
// With the Xbox style each is handed out as the icon of the letter of the controller button bound to it (PromptStyle::buttons), so with the default bindings the button at a position shows that position's Xbox letter.
// The PlayStation style redraws the icons instead (mods/prompt_textures.h).
// tt_zelda_button_a_text and _b_text can't be swapped: the game stops on a
// null pointer reading the other's data (they differ), and no HD prompt seen uses them. Checked on the title
// screen, Ordon Spring and Village, the item ring, map and Collection (docs/button-prompts.md).
//
// Research aid: TPHD_TEX_TRACE=1 logs each distinct HD path built (archive -> HD path).
#include "button_prompts.h"

#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_set>

#include "runtime.h"

namespace button_prompts {
namespace {
// A, B, X, Y of one look; the names in a row have the same length, so the HD path is rewritten in place
const char* const kIcons[][4] = {
    {"tr_a_btn_00.bti.gtx", "tr_b_btn_00.bti.gtx", "tr_x_btn_00.bti.gtx", "tr_y_btn_00.bti.gtx"},
    {"tr_a_btn_01.bti.gtx", "tr_b_btn_03.bti.gtx", "tr_x_btn_01.bti.gtx", "tr_y_btn_01.bti.gtx"},
};
const char* const kTexts[2] = {"tt_zelda_button_x_text.bti.gtx", "tt_zelda_button_y_text.bti.gtx"};
using input_map::FaceStyle;
using input_map::Mapping;
using input_map::PromptStyle;
using input_map::ShoulderStyle;

Mapping with_overrides(Mapping m) {
    if (const char* e = getenv("TPHD_BUTTON_PROMPTS")) {
        const std::string v = e;
        m.prompts = v == "xbox"                          ? Mapping::Prompts::kXbox
                    : v == "playstation" || v == "ps"    ? Mapping::Prompts::kPlayStation
                    : v == "auto"                        ? Mapping::Prompts::kAuto
                                                         : Mapping::Prompts::kOriginal;
    }
    if (const char* e = getenv("TPHD_BUTTON_PROMPT_COLOURS")) m.prompt_colours = strcmp(e, "0") != 0;
    return m;
}
const char* face_name(FaceStyle f) {
    return f == FaceStyle::kXbox ? "Xbox" : f == FaceStyle::kPlayStation ? "PlayStation" : "original";
}

const char* guest_str(uint32_t ea) { return ea ? (const char*)mem::ptr(ea) : ""; }
void swap_name(uint32_t out, const std::array<int, 4>& buttons) {
    char* path = (char*)mem::ptr(out);
    char* slash = strrchr(path, '/');
    char* name = slash ? slash + 1 : path;
    for (const auto& look : kIcons)
        for (int face = 0; face < 4; face++)
            if (!strcmp(name, look[face])) {
                memcpy(name, look[buttons[face]], strlen(look[face]));
                return;
            }
    for (int i = 0; i < 2; i++)
        if (!strcmp(name, kTexts[i]) && buttons[2] == 3 && buttons[3] == 2) memcpy(name, kTexts[1 - i], strlen(kTexts[i]));
}
}  // namespace

PromptStyle drawable(PromptStyle s) {
    if (s.face != FaceStyle::kXbox && s.face != FaceStyle::kPlayStation) {
        s.face = FaceStyle::kOriginal;
        s.buttons = {0, 1, 2, 3};
    }
    if (s.shoulders != ShoulderStyle::kNumbered) s.shoulders = ShoulderStyle::kOriginal;
    s.colours = s.colours && s.face == FaceStyle::kPlayStation;
    s.text_colours = s.positions = false;
    s.spots = {0, 1, 2, 3};
    return s;
}
PromptStyle saved() {
    return drawable(input_map::prompt_style(with_overrides(input_map::active_view(input_map::current())), input_map::pad_family()));
}
PromptStyle session() {
    static const PromptStyle style = [] {
        const PromptStyle s = saved();
        LOG("[prompts] button prompts: %s%s, shoulders %s, buttons %d%d%d%d", face_name(s.face),
            s.colours ? " in colour" : "", s.shoulders == ShoulderStyle::kNumbered ? "L1/R1/L2/R2" : "the game's",
            s.buttons[0], s.buttons[1], s.buttons[2], s.buttons[3]);
        return s;
    }();
    return style;
}
}  // namespace button_prompts

extern "C" void f_02B889F4_orig(Cpu* c);
extern "C" void hook_02B889F4(Cpu* c) {  // (char* out, const char* archive_path, entry names...): the HD path
    using namespace button_prompts;
    static const bool trace = getenv("TPHD_TEX_TRACE") != nullptr;
    const uint32_t out = c->r[3];
    const std::string src = trace ? guest_str(c->r[4]) : std::string();
    f_02B889F4_orig(c);
    static const input_map::PromptStyle style = session();
    if (style.face == input_map::FaceStyle::kXbox) swap_name(out, style.buttons);
    if (!trace) return;
    static std::mutex mu;
    static std::unordered_set<std::string> seen;
    std::lock_guard<std::mutex> lk(mu);
    if (seen.insert(guest_str(out)).second) LOG("[prompts] %s -> %s", src.c_str(), guest_str(out));
}
