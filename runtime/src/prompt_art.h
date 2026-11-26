// TP HD's button icons redrawn for a prompt look (input_map::PromptStyle).
// Each face icon's letter is painted out and the PlayStation shape of the controller button bound to that Wii U button is drawn in its place; with numbered shoulder names the L/R/ZL/ZR plates read L1/R1/L2/R2.
// Standard library only, so prompt_art_test covers it; mods/prompt_textures.cpp finds the textures in the game's packs
#pragma once
#include <cstdint>
#include <string_view>
#include <vector>

#include "input_map.h"

namespace prompt_art {
// RGBA, 0xRRGGBBAA, top-down, straight alpha
struct Image {
    int w = 0, h = 0;
    std::vector<uint32_t> px;
    uint32_t& at(int x, int y) { return px[(size_t)y * w + x]; }
    uint32_t at(int x, int y) const { return px[(size_t)y * w + x]; }
};

// kIcon: a button with its letter, dark on a light or grey cap.
// kLetter: the letter alone as coverage, drawn on a separate cap.
// kShoulder: a shoulder plate with its name
enum class Kind { kIcon, kLetter, kShoulder };
struct Target {
    const char* file;
    Kind kind;
    int input;  // kIcon, kLetter: the Wii U face 0..3 (A, B, X, Y); kShoulder: 0..3 (L, R, ZL, ZR)
};
const Target* find(std::string_view file);

bool styled(const Target& t, const input_map::PromptStyle& style);
// Redraws `img` for the look; false when it is left as it is (a look that keeps it, or no letter found)
bool restyle(const Target& t, const input_map::PromptStyle& style, Image& img);
}  // namespace prompt_art
