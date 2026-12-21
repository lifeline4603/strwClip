#pragma once

#include <cstdint>
#include <vector>

bool decodeAac(const std::vector<std::vector<uint8_t>>& frames, const std::vector<uint8_t>& asc, int channels,
               std::vector<int16_t>& pcm);
