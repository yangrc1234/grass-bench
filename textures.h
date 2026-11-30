#pragma once
#include <cstdint>
#include <vector>

struct TextureLevel {
    unsigned pitch;
    std::vector<uint8_t> data;
};
// Input assets are square power-of-two R8 masks or RGBA8 linear colors.
std::vector<TextureLevel> makeLevels(const std::vector<uint8_t>& source, int size, bool mask, bool compress);
