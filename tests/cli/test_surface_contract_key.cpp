#include <doctest/doctest.h>

#include "commands/video/common/surface_contract_key.hpp"

#include <string>

TEST_CASE("surface contract key is stable for one backend generation") {
    const auto key = chronon3d::cli::make_surface_contract_key(
        1920, 1080, "yuv420p", "h264_nvenc", "nvenc", 7);
    CHECK(key == "1920x1080|yuv420p|h264_nvenc|nvenc|gen=7");
}

TEST_CASE("surface contract key changes when the backend generation changes") {
    const auto first = chronon3d::cli::make_surface_contract_key(
        1920, 1080, "yuv420p", "h264_nvenc", "nvenc", 7);
    const auto rebuilt = chronon3d::cli::make_surface_contract_key(
        1920, 1080, "yuv420p", "h264_nvenc", "nvenc", 8);
    CHECK(first != rebuilt);
}

TEST_CASE("surface contract key still separates canvas, format and codec") {
    const auto base = chronon3d::cli::make_surface_contract_key(
        1920, 1080, "yuv420p", "h264_nvenc", "nvenc", 1);
    CHECK(base != chronon3d::cli::make_surface_contract_key(
                       1280, 720, "yuv420p", "h264_nvenc", "nvenc", 1));
    CHECK(base != chronon3d::cli::make_surface_contract_key(
                       1920, 1080, "p010le", "h264_nvenc", "nvenc", 1));
    CHECK(base != chronon3d::cli::make_surface_contract_key(
                       1920, 1080, "yuv420p", "hevc_nvenc", "nvenc", 1));
}
