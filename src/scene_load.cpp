#include "dcc/scene_load.hpp"

#include "dcc/blend_io.hpp"
#include "dcc/core.hpp"
#include "dcc/obj_io.hpp"
#include "dcc/project.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace dcc {
namespace {

std::string lower_extension(const std::filesystem::path &path) {
    auto ext = path.extension().string();
    if (!ext.empty() && ext.front() == '.')
        ext.erase(ext.begin());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return ext;
}

} // namespace

const std::vector<SceneFormat> &scene_formats() {
    static const std::vector<SceneFormat> formats{
        {"glTF 2.0", {"gltf", "glb"}},
        {"Wavefront OBJ", {"obj"}},
        {"Blender", {"blend"}},
        {"Formwright project", {"andcc"}},
        {"Formwright display snapshot", {"andmesh", "andccm"}},
    };
    return formats;
}

bool is_loadable_scene_path(const std::filesystem::path &path) {
    const auto ext = lower_extension(path);
    for (const auto &format : scene_formats())
        if (std::find(format.extensions.begin(), format.extensions.end(),
                      ext) != format.extensions.end())
            return true;
    return false;
}

PreviewScene load_scene_file(const std::filesystem::path &path,
                             GltfImportReport *report) {
    const auto ext = lower_extension(path);
    if (ext == "gltf" || ext == "glb")
        return import_gltf(path, {}, report);
    if (ext == "blend") {
        BlendImportReport blend_report;
        auto scene = import_blend(path, {}, &blend_report);
        if (report) {
            report->meshes += blend_report.meshes;
            report->textures += blend_report.textures;
            report->warnings.insert(report->warnings.end(),
                                    blend_report.warnings.begin(),
                                    blend_report.warnings.end());
        }
        frame_preview_scene(scene);
        return scene;
    }
    if (ext == "andcc") {
        auto loaded = load_project(path);
        if (loaded.project.preview_scene)
            return *loaded.project.preview_scene;
        // Projects written before format 6 have only the transactional scene.
        // Rebuild the best editable preview that representation can express.
        PreviewScene scene;
        for (const auto &[id, object] : loaded.project.scene.objects()) {
            static_cast<void>(id);
            PreviewObject node;
            node.name = object.name;
            node.first_draw = static_cast<std::uint32_t>(scene.draws.size());
            if (object.mesh) {
                const auto found =
                    loaded.project.scene.meshes().find(*object.mesh);
                if (found != loaded.project.scene.meshes().end()) {
                    const auto base =
                        static_cast<std::uint32_t>(scene.vertices.size());
                    const auto first =
                        static_cast<std::uint32_t>(scene.indices.size());
                    for (const auto &vertex : found->second.vertices)
                        scene.vertices.push_back(
                            {vertex.position, vertex.normal, 0.F, 0.F});
                    for (const auto index : found->second.indices)
                        scene.indices.push_back(base + index);
                    scene.draws.push_back(
                        {first, static_cast<std::uint32_t>(
                                    found->second.indices.size())});
                    node.draw_count = 1;
                }
            }
            node.type = node.draw_count ? PreviewObjectType::mesh
                                        : PreviewObjectType::empty;
            scene.objects.push_back(std::move(node));
        }
        if (scene.vertices.empty())
            throw std::runtime_error(
                "Project contains no displayable scene snapshot");
        return scene;
    }
    if (ext == "obj") {
        // Not import_obj_file: that returns a Transaction over dcc::Vertex,
        // which is position and normal only, so an OBJ opened through it
        // arrives with every UV at zero and nothing to paint onto.
        // import_obj_preview reads the same file into the display
        // representation, where vt and the .mtl fit.
        ObjImportReport obj_report;
        auto scene = import_obj_preview(path, {}, &obj_report);
        if (scene.vertices.empty())
            throw std::runtime_error("OBJ contains no geometry: " +
                                     path.string());
        if (report) {
            // A missing .mtl or texture is non-fatal, so the losses ride out
            // on the same channel the glTF reader uses rather than going
            // unmentioned.
            report->meshes += obj_report.objects;
            report->primitives += obj_report.draws;
            report->textures += obj_report.textures;
            report->texture_bytes += obj_report.texture_bytes;
            report->warnings.insert(report->warnings.end(),
                                    obj_report.warnings.begin(),
                                    obj_report.warnings.end());
        }
        frame_preview_scene(scene);
        return scene;
    }
    auto scene = load_preview_scene(path);
    frame_preview_scene(scene);
    return scene;
}

} // namespace dcc
