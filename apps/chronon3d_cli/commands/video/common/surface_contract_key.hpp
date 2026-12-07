#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace chronon3d::cli {

/// Identity of the persistent FullGraph surface pool. It must change whenever
/// the backend that owns those surfaces is replaced: a pool built by a
/// torn-down Vulkan/CUDA session can carry stale interop state even when the
/// canvas and codec still match (ticket 21). Keeping the build in one function
/// makes that rule testable instead of an inline string concatenation.
[[nodiscard]] inline std::string make_surface_contract_key(
    int width, int height, std::string_view pixel_format,
    std::string_view codec, std::string_view hardware_encoder,
    std::uint64_t backend_generation) {
    std::string key;
    key.reserve(64);
    key += std::to_string(width);
    key += 'x';
    key += std::to_string(height);
    key += '|';
    key += pixel_format;
    key += '|';
    key += codec;
    key += '|';
    key += hardware_encoder;
    key += "|gen=";
    key += std::to_string(backend_generation);
    return key;
}

} // namespace chronon3d::cli
