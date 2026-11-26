// The game's button icons redrawn for the session's prompt look (prompt_art.h), served as content replacements.
// Each pack holding them is written once into the mod cache with those textures redrawn, and the game reads it in place of its own.
// main2DR's archive is mounted at boot, so the look is fixed for the session: main.cpp calls enable before the mod manager starts
#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "../input_map.h"

namespace mods::prompt_textures {
void enable(const input_map::PromptStyle& style);
bool enabled();
// Takes a decompressed pack and returns how many icons were redrawn
size_t restyle_pack(std::vector<uint8_t>& pack, const input_map::PromptStyle& style);
// Packs already in `files` (a content mod's) are left alone
void packs(const std::filesystem::path& game, const std::filesystem::path& cache, std::map<std::string, std::string>& files);
}  // namespace mods::prompt_textures
