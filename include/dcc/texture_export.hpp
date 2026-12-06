#pragma once

// Export presets: which files a painted texture set becomes, and which
// channel of which map lands in each of their R, G, B and A -- the channel
// packing engines expect (glTF's occlusion-roughness-metallic, Unreal's ORM,
// Unity's mask map) and the normal map convention (OpenGL Y+ or DirectX Y-).

#include "dcc/material_graph.hpp"
#include "dcc/project.hpp"

#include <array>
#include <atomic>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace dcc {

// Where one output channel comes from. The painted maps are flattened as the
// viewport shows them; ambient occlusion is the bake, which the caller
// supplies (a missing one reads as unoccluded).
enum class ExportSource : std::uint8_t {
    zero,
    one,
    base_color,
    roughness,
    smoothness, // 1 - roughness
    metallic,
    normal_opengl,
    normal_directx, // green flipped
    height,
    emissive,
    subsurface,
    ambient_occlusion,
    // The painted subchannels, as stored: strength over 10, scale in units.
    emission_strength,
    subsurface_radius,
    subsurface_scale,
};

struct ExportPick {
    ExportSource source{ExportSource::zero};
    // Which component of a colour source (0 red .. 2 blue); gray sources
    // ignore it.
    std::uint8_t component{};
};

struct ExportTarget {
    // `<stem>_<object>_<suffix>.png`
    std::string suffix;
    std::array<ExportPick, 4> rgba{};
    // Written only when a source it reads was painted (or is the bake).
    bool skip_unpainted{true};
    // A 16-bit PNG, from the 16-bit texels where a channel has them.
    bool wide{};
};

struct ExportPreset {
    std::string name;
    std::vector<ExportTarget> targets;
};

// Separate maps (the old export), glTF, Unreal, Unity.
[[nodiscard]] std::span<const ExportPreset> export_presets();

// Flattens `set`, packs every target of `preset` and writes it under
// `directory` (rows flipped to a PNG's top-down order, as
// export_painted_textures does). `ambient_occlusion` may be null, or any
// size (it is resampled; row 0 is v = 0). Returns what was written.
// The maps are encoded in parallel; `progress`, when given, counts 0..1 as
// the work goes, for a caller running this on a worker.
std::vector<ExportedTexture>
export_painted_preset(const std::filesystem::path &directory,
                      const std::string &stem, const PaintedTextureSet &set,
                      const ExportPreset &preset,
                      const GraphImage *ambient_occlusion = nullptr,
                      std::atomic<float> *progress = nullptr);

} // namespace dcc
