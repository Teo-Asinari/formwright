#pragma once

#include "dcc/gltf_io.hpp"
#include "dcc/preview_io.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace dcc {

// One entry point for every openable format, so the viewport does not carry
// extension knowledge and the dispatch itself stays testable headlessly.
//   .gltf/.glb  -> import_gltf, full PBR channels
//   .blend      -> import_blend, read without Blender (dcc/blend_io.hpp)
//   .obj        -> import_obj_preview: vt, usemtl and the .mtl's PBR maps.
//                  Not import_obj_file, whose Transaction carries dcc::Vertex
//                  and so has nowhere to put a UV.
//   anything else -> the ANDCCM display snapshot
// Always framed, so an imported file arrives in view rather than off-camera.
[[nodiscard]] PreviewScene load_scene_file(const std::filesystem::path &path,
                                           GltfImportReport *report = nullptr);

struct SceneFormat {
    std::string label;                   // "glTF 2.0"
    std::vector<std::string> extensions; // {"gltf", "glb"}, no dot
};

// Drives the open dialog's filter list and the drag-and-drop accept test.
[[nodiscard]] const std::vector<SceneFormat> &scene_formats();
[[nodiscard]] bool is_loadable_scene_path(const std::filesystem::path &path);

} // namespace dcc
