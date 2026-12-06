#pragma once

#include "dcc/evaluation_graph.hpp"

#include <cstdint>
#include <vector>

namespace dcc {

// Small, deterministic CPU render used by automation and evaluation clients.
// It deliberately has no GPU or window-system dependencies. The image is an
// orthographic, front-facing preview of the published scene; it is a stable
// correctness artifact, not a replacement for the interactive renderer.
struct HeadlessRenderOptions {
    std::uint32_t width{128};
    std::uint32_t height{128};
};

struct HeadlessRenderResult {
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint64_t revision{};
    std::uint64_t content_hash{};
    std::uint64_t image_hash{};
    std::uint32_t covered_pixels{};
    std::uint32_t object_count{};
    std::uint32_t triangle_count{};
    // RGBA8 pixels, row-major, top to bottom. Keeping the pixels in the result
    // lets callers write PNG/PPM without making the core depend on an encoder.
    std::vector<std::uint8_t> rgba;
};

[[nodiscard]] HeadlessRenderResult
render_snapshot(const SceneSnapshot &, const HeadlessRenderOptions & = {});
[[nodiscard]] HeadlessRenderResult
render_evaluation(const EvaluationGraph &, const HeadlessRenderOptions & = {});

} // namespace dcc
