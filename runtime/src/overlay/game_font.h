#pragma once
#include <cstdint>
#include <memory>
#include <unordered_set>

namespace game_font {
using Glyphs = std::unordered_set<uint32_t>;  // code points
// the characters the game's name font has; null: every character is offered (TP HD reads no name font)
std::shared_ptr<const Glyphs> name_glyphs(int language);
}  // namespace game_font
