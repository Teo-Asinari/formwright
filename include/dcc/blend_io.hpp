#pragma once

#include "dcc/preview_io.hpp"
#include "dcc/project.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace dcc {

// .blend import without Blender: the file is read directly, through the
// struct descriptions (SDNA) every .blend carries. Files from Blender 3.6 to
// 5.1 are read, zstd-compressed or not.
//
// What comes across: the active scene's view layer (excluded collections are
// skipped), the collection and parent hierarchy, object transforms, mesh
// geometry with UVs, smooth/flat shading and sharp edges, materials whose
// surface is a Principled BSDF (or Diffuse, Glossy or Emission) with image
// textures packed or beside the file, point, sun and spot lights, cameras and
// the world colour.
//
// What does not: nothing is evaluated. Modifiers, geometry nodes, shape keys,
// constraints and drivers are Blender's own code; the base mesh arrives
// without them and the report names each one skipped. Shader networks beyond
// an image texture (optionally through Separate Color, Normal Map or Bump)
// into a BSDF socket fall back to the socket's own value.
// Where an import has got to: `stage` says what it is doing, `done` of
// `total` objects are read (total is 0 before the object count is known).
// `fraction` is the share of the whole import done, weighted by an estimate
// of each step's cost, and `next` where it will be when the current step
// ends; both are -1 until the objects are counted.
struct BlendImportProgress {
    std::string stage;
    std::size_t done{}, total{};
    double fraction{-1.0}, next{-1.0};
};

struct BlendImportOptions {
    std::uint32_t max_texture_dim{4096};
    // Called from the importing thread as the import moves on.
    std::function<void(const BlendImportProgress &)> progress;
    // Set from elsewhere to stop the import; it then throws
    // BlendImportCancelled.
    const std::atomic<bool> *cancel{};
};

struct BlendImportCancelled : std::runtime_error {
    BlendImportCancelled() : std::runtime_error("Import cancelled") {}
};

struct BlendImportReport {
    int blender_version{}; // 402 for Blender 4.2
    bool compressed{};
    std::size_t objects{}, meshes{}, triangles{}, textures{};
    // Everything the import could not carry over, in scene order.
    std::vector<std::string> warnings;
    // Impasto paint stacks (a Blender add-on's layered materials), rebuilt
    // as formwright paint layers, one per object that uses one.
    std::vector<PaintedTextureSet> painted;
};

[[nodiscard]] PreviewScene import_blend(const std::filesystem::path &path,
                                        const BlendImportOptions &options = {},
                                        BlendImportReport *report = nullptr);

[[nodiscard]] bool is_blend_path(const std::filesystem::path &path);

} // namespace dcc
