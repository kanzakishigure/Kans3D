#pragma once
#include <cstdint>
#include <vector>
#include <nlohmann/json.hpp>
namespace Kans
{
    // Display-referred RGBA8. Alpha is ignored. RGB differences are absolute.
    nlohmann::json MeasureFrame(const uint8_t*        rgba,
                                size_t                count,
                                const uint8_t*        reference  = nullptr,
                                std::vector<uint8_t>* difference = nullptr);
} // namespace Kans
