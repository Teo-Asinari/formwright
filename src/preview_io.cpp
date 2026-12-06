#include "dcc/preview_io.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_set>

namespace dcc {
namespace {

class SceneHash {
  public:
    void bytes(const void *data, std::size_t size) noexcept {
        const auto *values = static_cast<const std::uint8_t *>(data);
        std::size_t i = 0;
        // Texture pixels run to gigabytes, and one byte a step took seconds on
        // every open. Whole words, mixed as they go, are several times faster;
        // nothing stores these hashes, so they may change between versions.
        if (size >= 64) {
            std::array<std::uint64_t, 4> lane{value_,
                                              value_ ^ 0x9E3779B97F4A7C15ULL,
                                              value_ ^ 0xC2B2AE3D27D4EB4FULL,
                                              value_ ^ 0x165667B19E3779F9ULL};
            for (; i + 32 <= size; i += 32)
                for (std::size_t k = 0; k < 4; ++k) {
                    std::uint64_t word{};
                    std::memcpy(&word, values + i + k * 8, 8);
                    lane[k] = (lane[k] ^ word) * 0x9E3779B97F4A7C15ULL;
                    lane[k] ^= lane[k] >> 29;
                }
            for (const auto l : lane)
                value_ = (value_ ^ l) * 1099511628211ULL;
        }
        for (; i < size; ++i) {
            value_ ^= values[i];
            value_ *= 1099511628211ULL;
        }
    }
    template <class T> void value(const T &value) noexcept {
        bytes(&value, sizeof(value));
    }
    void real(float value) noexcept {
        this->value(std::bit_cast<std::uint32_t>(value));
    }
    void text(const std::string &value) noexcept {
        bytes(value.data(), value.size());
        this->value(static_cast<std::uint64_t>(value.size()));
    }
    [[nodiscard]] std::uint64_t get() const noexcept { return value_; }

  private:
    std::uint64_t value_{1469598103934665603ULL};
};

void hash_vec3(SceneHash &hash, const Vec3 &value) noexcept {
    hash.real(value.x);
    hash.real(value.y);
    hash.real(value.z);
}

constexpr std::array<char, 8> kMagicV1{'A', 'N', 'D', 'C', 'C', 'M', '0', '1'};
constexpr std::array<char, 8> kMagicV2{'A', 'N', 'D', 'C', 'C', 'M', '0', '2'};
constexpr std::array<char, 8> kMagicV3{'A', 'N', 'D', 'C', 'C', 'M', '0', '3'};
constexpr std::array<char, 8> kMagicV4{'A', 'N', 'D', 'C', 'C', 'M', '0', '4'};
constexpr std::array<char, 8> kMagicV5{'A', 'N', 'D', 'C', 'C', 'M', '0', '5'};
constexpr std::array<char, 8> kMagicV6{'A', 'N', 'D', 'C', 'C', 'M', '0', '6'};
constexpr std::array<char, 8> kMagicV7{'A', 'N', 'D', 'C', 'C', 'M', '0', '7'};
constexpr std::array<char, 8> kMagicV8{'A', 'N', 'D', 'C', 'C', 'M', '0', '8'};
constexpr std::array<char, 8> kMagicV9{'A', 'N', 'D', 'C', 'C', 'M', '0', '9'};
constexpr std::array<char, 8> kMagicV10{'A', 'N', 'D', 'C',
                                        'C', 'M', '1', '0'};
constexpr std::array<char, 8> kMagicV11{'A', 'N', 'D', 'C',
                                        'C', 'M', '1', '1'};
constexpr std::array<char, 8> kMagicV12{'A', 'N', 'D', 'C',
                                        'C', 'M', '1', '2'};
constexpr std::array<char, 8> kMagicV13{'A', 'N', 'D', 'C',
                                        'C', 'M', '1', '3'};
// Face set ids the sculpt can hold (dcc::kSurfaceFaceSetMax).
constexpr std::uint32_t kMaxFaceSet = 0x3FFFFFFFU;
constexpr std::uint32_t kMaxVertices = 20'000'000;
constexpr std::uint32_t kMaxIndices = 120'000'000;
constexpr std::uint32_t kMaxDraws = 100'000;
constexpr std::uint32_t kMaxTextures = 1024;
constexpr std::uint32_t kMaxLights = 32;
constexpr std::uint32_t kMaxObjects = 100'000;
constexpr std::uint32_t kMaxNameBytes = 1024;
constexpr std::uint32_t kMaxTextureDim = 4096;
constexpr std::uint64_t kMaxTextureBytes = 512ULL * 1024ULL * 1024ULL;

struct DrawRaw {
    std::uint32_t first_index, index_count;
    float base_color[3];
    float roughness, metallic;
    std::int32_t albedo_texture;
};
// V5 keeps DrawRaw byte-identical and appends the five channels it could not
// express, so a V5 reader and a V4 reader agree on everything V4 could say.
struct DrawChannelsRaw {
    std::int32_t texture[kPreviewChannelCount - 1];
};
struct LightRaw {
    std::uint8_t type;
    std::uint8_t pad[3];
    float color[3];
    float intensity;
    float position[3];
    float direction[3];
    float inner_cos, outer_cos;
};
static_assert(sizeof(PreviewVertex) == 32);
static_assert(sizeof(DrawRaw) == 32);
static_assert(sizeof(DrawChannelsRaw) == 20);
static_assert(sizeof(LightRaw) == 52);
static_assert(std::endian::native == std::endian::little);

struct Reader {
    std::ifstream &in;
    void read(void *data, std::size_t size) {
        if (!in.read(static_cast<char *>(data),
                     static_cast<std::streamsize>(size)))
            throw std::runtime_error("Truncated or unreadable preview file");
    }
    template <class T> T pod() {
        T value{};
        read(&value, sizeof(value));
        return value;
    }
};

void require_finite(float x, const char *what) {
    if (!std::isfinite(x))
        throw std::runtime_error(std::string("Nonfinite ") + what);
}

Vec3 vec3(const float v[3]) { return {v[0], v[1], v[2]}; }

bool valid_wrap(std::uint16_t mode) {
    return mode == 33071U || mode == 33648U || mode == 10497U;
}
bool valid_filter(std::uint16_t mode, bool minifying) {
    if (mode == 0U || mode == 9728U || mode == 9729U)
        return true;
    return minifying && mode >= 9984U && mode <= 9987U;
}
} // namespace

void validate_bsdf_inputs(const BsdfInputs &b) {
    const auto colour = [](Vec3 c) {
        return std::isfinite(c.x) && std::isfinite(c.y) &&
               std::isfinite(c.z) && c.x >= 0.F && c.y >= 0.F && c.z >= 0.F;
    };
    const auto weight = [](float w) { return w >= 0.F && w <= 1.F; };
    if (!colour(b.emission_color) || !colour(b.sheen_tint) ||
        !colour(b.specular_tint) || !std::isfinite(b.emission_strength) ||
        b.emission_strength < 0.F || !weight(b.alpha) ||
        !weight(b.alpha_cutoff) || !weight(b.transmission) ||
        !(b.ior >= 1.F) || !std::isfinite(b.ior) || !weight(b.coat) ||
        !weight(b.coat_roughness) || !weight(b.sheen) ||
        !weight(b.sheen_roughness) || !std::isfinite(b.specular_level) ||
        b.specular_level < 0.F ||
        static_cast<std::uint8_t>(b.alpha_mode) >
            static_cast<std::uint8_t>(AlphaMode::blend) ||
        static_cast<std::uint8_t>(b.emission_sampling) >
            static_cast<std::uint8_t>(EmissionSampling::both))
        throw std::runtime_error("Invalid material BSDF inputs");
}

void validate_volume_inputs(const VolumeInputs &v) {
    const auto colour = [](Vec3 c) {
        return std::isfinite(c.x) && std::isfinite(c.y) &&
               std::isfinite(c.z) && c.x >= 0.F && c.y >= 0.F && c.z >= 0.F;
    };
    if (!std::isfinite(v.density) || v.density < 0.F || !colour(v.color) ||
        !colour(v.absorption_color) || !colour(v.emission_color) ||
        !std::isfinite(v.emission_strength) || v.emission_strength < 0.F ||
        !(v.anisotropy >= -1.F && v.anisotropy <= 1.F))
        throw std::runtime_error("Invalid material volume inputs");
}

VolumeInputs volume_from_coefficients(Vec3 scatter, Vec3 absorb, Vec3 emission,
                                      float anisotropy) {
    VolumeInputs v;
    const auto pos = [](float x) {
        return std::isfinite(x) ? std::max(x, 0.F) : 0.F;
    };
    scatter = {pos(scatter.x), pos(scatter.y), pos(scatter.z)};
    absorb = {pos(absorb.x), pos(absorb.y), pos(absorb.z)};
    const float d = std::max(
        {scatter.x + absorb.x, scatter.y + absorb.y, scatter.z + absorb.z});
    if (d > 0.F) {
        v.density = d;
        const auto channel = [d](float s, float a, float &colour,
                                 float &tint) {
            colour = std::clamp(s / d, 0.F, 1.F);
            const float rest = d - s;
            const float kept =
                rest > 1e-9F ? 1.F - std::min(a / rest, 1.F) : 0.F;
            tint = kept * kept;
        };
        channel(scatter.x, absorb.x, v.color.x, v.absorption_color.x);
        channel(scatter.y, absorb.y, v.color.y, v.absorption_color.y);
        channel(scatter.z, absorb.z, v.color.z, v.absorption_color.z);
        v.anisotropy = std::isfinite(anisotropy)
                           ? std::clamp(anisotropy, -1.F, 1.F)
                           : 0.F;
    }
    emission = {pos(emission.x), pos(emission.y), pos(emission.z)};
    const float peak = std::max({emission.x, emission.y, emission.z});
    if (peak > 0.F) {
        v.emission_strength = peak;
        v.emission_color = {emission.x / peak, emission.y / peak,
                            emission.z / peak};
    }
    return v;
}

void validate_round_trip_data(const PreviewScene &scene) {
    for (const auto &object : scene.objects) {
        const auto &m = object.rest;
        for (const auto value : m)
            if (!std::isfinite(value))
                throw std::runtime_error("Preview rest matrix is not finite");
        if (m[3] != 0.F || m[7] != 0.F || m[11] != 0.F || m[15] != 1.F)
            throw std::runtime_error("Preview rest matrix is not affine");
    }
    if (!(scene.unit_scale > 0.F) || !std::isfinite(scene.unit_scale) ||
        !std::isfinite(scene.unit_origin.x) ||
        !std::isfinite(scene.unit_origin.y) ||
        !std::isfinite(scene.unit_origin.z))
        throw std::runtime_error("Preview units are invalid");
    for (const auto &camera : scene.cameras)
        if (!(camera.orthographic_aspect > 0.F) ||
            !std::isfinite(camera.orthographic_aspect))
            throw std::runtime_error("Preview orthographic aspect is invalid");
    for (const auto &texture : scene.textures) {
        const auto &sampler = texture.sampler;
        if (!valid_wrap(sampler.wrap_s) || !valid_wrap(sampler.wrap_t) ||
            !valid_filter(sampler.mag_filter, false) ||
            !valid_filter(sampler.min_filter, true))
            throw std::runtime_error("Preview texture sampler is invalid");
    }
}

void compact_preview_reliefs(PreviewScene &scene) {
    std::vector<std::uint8_t> used(scene.reliefs.size() + 1, 0);
    for (auto &vm : scene.vertex_materials) {
        auto &layer = vm[kVertexReliefByte];
        if (layer > scene.reliefs.size() ||
            (layer != 0 && !scene.reliefs[layer - 1U].field))
            layer = 0;
        used[layer] = 1;
    }
    std::vector<std::uint8_t> remap(scene.reliefs.size() + 1, 0);
    std::vector<PreviewRelief> kept;
    for (std::size_t i = 0; i < scene.reliefs.size(); ++i)
        if (used[i + 1] != 0) {
            kept.push_back(std::move(scene.reliefs[i]));
            remap[i + 1] = static_cast<std::uint8_t>(kept.size());
        }
    for (auto &vm : scene.vertex_materials)
        vm[kVertexReliefByte] = remap[vm[kVertexReliefByte]];
    scene.reliefs = std::move(kept);
}

void compact_preview_geometry(PreviewScene &scene) {
    constexpr auto missing = std::numeric_limits<std::uint32_t>::max();
    std::vector<bool> active(scene.draws.size(), scene.objects.empty());
    for (const auto &object : scene.objects) {
        const auto first = static_cast<std::size_t>(object.first_draw);
        if (first > scene.draws.size() ||
            object.draw_count > scene.draws.size() - first)
            throw std::runtime_error(
                "Cannot compact invalid object draw range");
        for (std::size_t d = first; d < first + object.draw_count; ++d)
            active[d] = true;
    }
    std::size_t count = 0;
    for (std::size_t d = 0; d < scene.draws.size(); ++d) {
        if (!active[d])
            continue;
        const auto &draw = scene.draws[d];
        const auto first = static_cast<std::size_t>(draw.first_index);
        if (first > scene.indices.size() ||
            draw.index_count > scene.indices.size() - first ||
            draw.index_count % 3 != 0)
            throw std::runtime_error(
                "Cannot compact invalid draw index range");
        if (draw.index_count > missing - count)
            throw std::runtime_error("Compacted preview has too many indices");
        count += draw.index_count;
    }
    std::vector<std::uint32_t> remap(scene.vertices.size(), missing);
    std::vector<PreviewVertex> vertices;
    std::vector<PreviewVertexMaterial> vertex_materials;
    const bool painted = has_vertex_materials(scene);
    std::vector<std::uint32_t> indices;
    std::vector<PreviewDraw> draws;
    std::vector<std::uint32_t> draw_prefix(scene.draws.size() + 1);
    vertices.reserve(std::min(scene.vertices.size(), count));
    indices.reserve(count);
    draws.reserve(scene.draws.size());
    for (std::size_t d = 0; d < scene.draws.size(); ++d) {
        draw_prefix[d] = static_cast<std::uint32_t>(draws.size());
        if (!active[d])
            continue;
        auto draw = scene.draws[d];
        const auto first = static_cast<std::size_t>(draw.first_index);
        draw.first_index = static_cast<std::uint32_t>(indices.size());
        for (std::size_t i = first; i < first + draw.index_count; ++i) {
            const auto raw = scene.indices[i];
            if (raw >= scene.vertices.size())
                throw std::runtime_error(
                    "Cannot compact invalid vertex index");
            auto &mapped = remap[raw];
            if (mapped == missing) {
                if (vertices.size() >= missing)
                    throw std::runtime_error(
                        "Compacted preview has too many vertices");
                mapped = static_cast<std::uint32_t>(vertices.size());
                vertices.push_back(scene.vertices[raw]);
                if (painted)
                    vertex_materials.push_back(scene.vertex_materials[raw]);
            }
            indices.push_back(mapped);
        }
        draws.push_back(std::move(draw));
    }
    draw_prefix.back() = static_cast<std::uint32_t>(draws.size());
    // All throwing work is finished. History stays in the live scene; saving
    // calls this on its private snapshot, and loading has no history yet.
    for (auto &object : scene.objects)
        object.first_draw = draw_prefix[object.first_draw];
    scene.vertices.swap(vertices);
    scene.vertex_materials.swap(vertex_materials);
    scene.indices.swap(indices);
    scene.draws.swap(draws);
}

namespace {

void validate_geometry(const PreviewScene &scene) {
    const auto nverts = scene.vertices.size();
    if (nverts == 0 || scene.indices.empty() || scene.indices.size() % 3 != 0)
        throw std::runtime_error("Preview has no triangles");
    if (nverts > kMaxVertices || scene.indices.size() > kMaxIndices)
        throw std::runtime_error(
            "Invalid preview counts (limit: 20M vertices / 40M triangles)");
    for (const auto &v : scene.vertices) {
        for (const auto x : {v.position.x, v.position.y, v.position.z,
                             v.normal.x, v.normal.y, v.normal.z, v.u, v.v})
            require_finite(x, "preview vertex");
    }
    for (const auto i : scene.indices)
        if (i >= nverts)
            throw std::runtime_error("Preview index out of range");
    if (scene.draws.empty())
        throw std::runtime_error("Preview has no draws");
    if (scene.draws.size() > kMaxDraws)
        throw std::runtime_error("Too many preview draws");
    if (scene.textures.size() > kMaxTextures)
        throw std::runtime_error("Too many preview textures");
    if (scene.lights.size() > kMaxLights)
        throw std::runtime_error("Too many preview lights");
    std::uint64_t tex_bytes = 0;
    for (const auto &tex : scene.textures) {
        if (!tex.width || !tex.height || tex.width > kMaxTextureDim ||
            tex.height > kMaxTextureDim)
            throw std::runtime_error("Invalid preview texture size");
        const auto expected =
            static_cast<std::uint64_t>(tex.width) * tex.height * 4ULL;
        if (tex.rgba.size() != expected)
            throw std::runtime_error("Preview texture payload size mismatch");
        tex_bytes += expected;
        if (tex_bytes > kMaxTextureBytes)
            throw std::runtime_error("Preview textures exceed 512MiB");
    }
    for (const auto &draw : scene.draws) {
        if (draw.index_count == 0 || draw.index_count % 3 != 0)
            throw std::runtime_error("Preview draw is not triangulated");
        if (static_cast<std::uint64_t>(draw.first_index) + draw.index_count >
            scene.indices.size())
            throw std::runtime_error("Preview draw exceeds index buffer");
        for (const auto slot : draw.textures)
            if (slot < -1 ||
                slot >= static_cast<std::int32_t>(scene.textures.size()))
                throw std::runtime_error(
                    "Preview draw texture index out of range");
        for (const auto x : {draw.base_color.x, draw.base_color.y,
                             draw.base_color.z, draw.roughness, draw.metallic})
            require_finite(x, "preview material");
        const std::size_t triangles = draw.index_count / 3;
        if ((!draw.face_sets.empty() && draw.face_sets.size() != triangles) ||
            (!draw.hidden.empty() && draw.hidden.size() != triangles))
            throw std::runtime_error(
                "Preview draw regions do not match its triangles");
        for (const auto set : draw.face_sets)
            if (set > kMaxFaceSet)
                throw std::runtime_error("Preview face set out of range");
        for (const auto flag : draw.hidden)
            if (flag > 1U)
                throw std::runtime_error("Preview hidden flag out of range");
    }
    for (const auto &light : scene.lights) {
        if (static_cast<std::uint8_t>(light.type) > 3 ||
            static_cast<std::uint8_t>(light.shape) > 3)
            throw std::runtime_error("Unknown preview light type");
        if (!(light.radius >= 0.F) || !(light.angle >= 0.F) ||
            !(light.size > 0.F) || !(light.size_y > 0.F))
            throw std::runtime_error("Preview light size is invalid");
        for (const float x : {light.axis.x, light.axis.y, light.axis.z})
            require_finite(x, "preview light");
        for (const auto x :
             {light.color.x, light.color.y, light.color.z, light.intensity,
              light.position.x, light.position.y, light.position.z,
              light.direction.x, light.direction.y, light.direction.z,
              light.inner_cos, light.outer_cos})
            require_finite(x, "preview light");
    }
    for (const auto &camera : scene.cameras) {
        for (const auto x :
             {camera.vertical_fov, camera.orthographic_scale, camera.near_clip,
              camera.far_clip, camera.position.x, camera.position.y,
              camera.position.z, camera.direction.x, camera.direction.y,
              camera.direction.z, camera.up.x, camera.up.y, camera.up.z,
              camera.display_size, camera.fstop, camera.focus_distance,
              camera.aperture_rotation, camera.aperture_ratio})
            require_finite(x, "preview camera");
        if (camera.aperture_blades > 64U || !(camera.aperture_ratio > 0.F) ||
            camera.focus_object < -1 ||
            camera.focus_object >=
                static_cast<std::int64_t>(scene.objects.size()))
            throw std::runtime_error("Invalid preview camera lens");
        if (!(camera.vertical_fov > 0.F) ||
            !(camera.orthographic_scale > 0.F) ||
            !(camera.display_size > 0.F) || !(camera.near_clip > 0.F) ||
            !(camera.far_clip > camera.near_clip) || !(camera.fstop > 0.F) ||
            !(camera.focus_distance > 0.F))
            throw std::runtime_error("Invalid preview camera");
    }
    require_finite(scene.ambient.x, "preview ambient");
    require_finite(scene.ambient.y, "preview ambient");
    require_finite(scene.ambient.z, "preview ambient");
    if (scene.objects.size() > kMaxObjects)
        throw std::runtime_error("Too many preview objects");
    const auto nobj = scene.objects.size();
    std::unordered_set<std::uint64_t> object_ids;
    for (std::size_t i = 0; i < nobj; ++i) {
        const auto &object = scene.objects[i];
        if (object.name.empty() || object.name.size() > kMaxNameBytes)
            throw std::runtime_error("Invalid preview object name");
        if (object.parent < -1 ||
            object.parent >= static_cast<std::int32_t>(nobj) ||
            object.parent == static_cast<std::int32_t>(i))
            throw std::runtime_error("Preview object parent out of range");
        if (static_cast<std::uint8_t>(object.kind) > 1)
            throw std::runtime_error("Unknown preview object kind");
        if (object.persistent_id != 0 &&
            !object_ids.insert(object.persistent_id).second)
            throw std::runtime_error("Duplicate preview object ID");
        if (object.kind == PreviewNodeKind::collection) {
            if (object.draw_count != 0)
                throw std::runtime_error(
                    "Preview collection must not own draws");
        } else if (object.draw_count > 0) {
            if (static_cast<std::uint64_t>(object.first_draw) +
                    object.draw_count >
                scene.draws.size())
                throw std::runtime_error(
                    "Preview object draw range out of bounds");
        }
        std::size_t hops = 0;
        for (auto p = object.parent; p >= 0;
             p = scene.objects[static_cast<std::size_t>(p)].parent) {
            if (++hops > nobj)
                throw std::runtime_error("Preview object parent cycle");
        }
    }
}

void ensure_objects(PreviewScene &scene) {
    if (!scene.objects.empty())
        return;
    scene.objects.push_back(
        {"Preview", 0, static_cast<std::uint32_t>(scene.draws.size())});
}

PreviewScene from_v1_mesh(Mesh mesh) {
    PreviewScene scene;
    scene.vertices.resize(mesh.vertices.size());
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        scene.vertices[i].position = mesh.vertices[i].position;
        scene.vertices[i].normal = mesh.vertices[i].normal;
    }
    scene.indices = std::move(mesh.indices);
    scene.draws.push_back(
        PreviewDraw{0,
                    static_cast<std::uint32_t>(scene.indices.size()),
                    {0.72F, 0.72F, 0.72F},
                    kStartingRoughness,
                    0.F,
                    {-1, -1, -1, -1, -1, -1}});
    // Keep the default key visibly outside the model and aim it back at the
    // origin. A directional light's position does not affect illumination, but
    // it does place its viewport gizmo; leaving that at zero put the light
    // icon inside the starting cube.
    scene.lights.push_back(PreviewLight{PreviewLightType::directional,
                                        {1.F, 1.F, 1.F},
                                        2.2F,
                                        {3.F, 4.F, 3.F},
                                        {-0.514496F, -0.685994F, -0.514496F},
                                        1.F,
                                        0.F});
    scene.objects.push_back({std::move(mesh.name), 0, 1});
    return scene;
}

Mesh to_mesh(const PreviewScene &scene) {
    Mesh mesh{MeshId{1}, "Blender preview"};
    mesh.vertices.resize(scene.vertices.size());
    for (std::size_t i = 0; i < scene.vertices.size(); ++i) {
        mesh.vertices[i].position = scene.vertices[i].position;
        mesh.vertices[i].normal = scene.vertices[i].normal;
    }
    mesh.indices = scene.indices;
    return mesh;
}

std::array<double, 6> bounds(const PreviewScene &scene) {
    std::array<double, 3> low{}, high{};
    low.fill(std::numeric_limits<double>::infinity());
    high.fill(-std::numeric_limits<double>::infinity());
    for (const auto &v : scene.vertices) {
        const std::array<double, 3> p{v.position.x, v.position.y,
                                      v.position.z};
        for (std::size_t i = 0; i < 3; ++i) {
            low[i] = std::min(low[i], p[i]);
            high[i] = std::max(high[i], p[i]);
        }
    }
    return {low[0], low[1], low[2], high[0], high[1], high[2]};
}

} // namespace

void repair_unbound_channel_slots(PreviewScene &scene) {
    for (auto &draw : scene.draws) {
        bool zero_filled = true;
        for (std::size_t channel = 1; channel < draw.textures.size();
             ++channel)
            if (draw.textures[channel] != 0)
                zero_filled = false;
        if (!zero_filled)
            continue;
        for (std::size_t channel = 1; channel < draw.textures.size();
             ++channel)
            draw.textures[channel] = -1;
    }
}

PreviewMaterial material_from_draw(const PreviewDraw &draw, std::string name) {
    PreviewMaterial m;
    m.name = std::move(name);
    m.base_color = draw.base_color;
    m.roughness = draw.roughness;
    m.metallic = draw.metallic;
    m.textures = draw.textures;
    m.subsurface = draw.subsurface;
    m.subsurface_radius = draw.subsurface_radius;
    m.bsdf = draw.bsdf;
    m.volume = draw.volume;
    return m;
}

namespace {
void copy_values(const PreviewMaterial &m, PreviewDraw &draw) {
    draw.base_color = m.base_color;
    draw.roughness = m.roughness;
    draw.metallic = m.metallic;
    draw.subsurface = m.subsurface;
    draw.subsurface_radius = m.subsurface_radius;
    draw.bsdf = m.bsdf;
    draw.volume = m.volume;
}
} // namespace

void assign_material(PreviewScene &scene, std::size_t draw,
                     std::int32_t material) {
    if (draw >= scene.draws.size() || material < -1 ||
        material >= static_cast<std::int32_t>(scene.materials.size()))
        throw std::out_of_range("no such draw or material");
    auto &d = scene.draws[draw];
    d.material = material;
    if (material < 0)
        return;
    const auto &m = scene.materials[static_cast<std::size_t>(material)];
    copy_values(m, d);
    d.textures = m.textures;
}

void apply_material(PreviewScene &scene, std::size_t material) {
    if (material >= scene.materials.size())
        throw std::out_of_range("no such material");
    for (auto &d : scene.draws)
        if (d.material == static_cast<std::int32_t>(material))
            copy_values(scene.materials[material], d);
}

std::size_t material_users(const PreviewScene &scene, std::int32_t material) {
    return static_cast<std::size_t>(
        std::count_if(scene.draws.begin(), scene.draws.end(),
                      [&](const auto &d) { return d.material == material; }));
}

std::string unique_material_name(const PreviewScene &scene,
                                 std::string_view base) {
    const auto taken = [&](const std::string &name) {
        return std::any_of(scene.materials.begin(), scene.materials.end(),
                           [&](const auto &m) { return m.name == name; });
    };
    // Blender numbers from the stem: "Glass.001" duplicates to "Glass.002".
    std::string stem(base.empty() ? std::string_view("Material") : base);
    if (const auto dot = stem.rfind('.');
        dot != std::string::npos && dot + 4 == stem.size() &&
        std::all_of(stem.begin() + static_cast<std::ptrdiff_t>(dot) + 1,
                    stem.end(), [](char c) { return c >= '0' && c <= '9'; }))
        stem.resize(dot);
    if (!taken(stem))
        return stem;
    for (int n = 1;; ++n) {
        char suffix[16];
        std::snprintf(suffix, sizeof suffix, ".%03d", n);
        if (const auto name = stem + suffix; !taken(name))
            return name;
    }
}

std::int32_t make_draw_material(PreviewScene &scene, std::size_t draw,
                                std::string_view base) {
    if (draw >= scene.draws.size())
        throw std::out_of_range("no such draw");
    scene.materials.push_back(material_from_draw(
        scene.draws[draw], unique_material_name(scene, base)));
    const auto index = static_cast<std::int32_t>(scene.materials.size() - 1);
    scene.draws[draw].material = index;
    return index;
}

PreviewScene load_preview_scene(const std::filesystem::path &path) {
    std::ifstream input(path, std::ios::binary);
    Reader r{input};
    const auto magic = r.pod<std::array<char, 8>>();
    if (magic == kMagicV1) {
        const auto vertices = r.pod<std::uint32_t>();
        const auto indices = r.pod<std::uint32_t>();
        if (!vertices || !indices || indices % 3 || vertices > kMaxVertices ||
            indices > kMaxIndices)
            throw std::runtime_error("Invalid preview counts (limit: 20M "
                                     "vertices / 40M triangles)");
        const auto expected =
            16ULL + static_cast<std::uint64_t>(vertices) * sizeof(Vertex) +
            static_cast<std::uint64_t>(indices) * sizeof(std::uint32_t);
        if (std::filesystem::file_size(path) != expected)
            throw std::runtime_error(
                "Preview payload size does not match header");
        Mesh mesh{MeshId{1}, "Blender preview"};
        mesh.vertices.resize(vertices);
        mesh.indices.resize(indices);
        r.read(mesh.vertices.data(), mesh.vertices.size() * sizeof(Vertex));
        r.read(mesh.indices.data(),
               mesh.indices.size() * sizeof(std::uint32_t));
        auto scene = from_v1_mesh(std::move(mesh));
        repair_unbound_channel_slots(scene);
        validate_geometry(scene);
        return scene;
    }
    if (magic != kMagicV2 && magic != kMagicV3 && magic != kMagicV4 &&
        magic != kMagicV5 && magic != kMagicV6 && magic != kMagicV7 &&
        magic != kMagicV8 && magic != kMagicV9 && magic != kMagicV10 &&
        magic != kMagicV11 && magic != kMagicV12 && magic != kMagicV13)
        throw std::runtime_error(
            "Expected .andmesh preview; export the .blend with "
            "scripts/export_blender_preview.py first");
    const auto flags = r.pod<std::uint32_t>();
    if (flags != 0)
        throw std::runtime_error("Unsupported preview flags");
    const auto vertex_count = r.pod<std::uint32_t>();
    const auto index_count = r.pod<std::uint32_t>();
    const auto draw_count = r.pod<std::uint32_t>();
    const auto texture_count = r.pod<std::uint32_t>();
    const auto light_count = r.pod<std::uint32_t>();
    PreviewScene scene;
    scene.ambient = {r.pod<float>(), r.pod<float>(), r.pod<float>()};
    if (!vertex_count || !index_count || index_count % 3 ||
        vertex_count > kMaxVertices || index_count > kMaxIndices)
        throw std::runtime_error(
            "Invalid preview counts (limit: 20M vertices / 40M triangles)");
    scene.vertices.resize(vertex_count);
    scene.indices.resize(index_count);
    r.read(scene.vertices.data(),
           scene.vertices.size() * sizeof(PreviewVertex));
    r.read(scene.indices.data(), scene.indices.size() * sizeof(std::uint32_t));
    scene.draws.resize(draw_count);
    for (auto &draw : scene.draws) {
        const auto raw = r.pod<DrawRaw>();
        draw.first_index = raw.first_index;
        draw.index_count = raw.index_count;
        draw.base_color = vec3(raw.base_color);
        draw.roughness = raw.roughness;
        draw.metallic = raw.metallic;
        draw.textures[0] = raw.albedo_texture;
    }
    scene.textures.resize(texture_count);
    for (auto &tex : scene.textures) {
        tex.width = r.pod<std::uint32_t>();
        tex.height = r.pod<std::uint32_t>();
        const auto bytes = r.pod<std::uint32_t>();
        tex.rgba.resize(bytes);
        if (bytes)
            r.read(tex.rgba.data(), tex.rgba.size());
    }
    scene.lights.resize(light_count);
    for (auto &light : scene.lights) {
        const auto raw = r.pod<LightRaw>();
        light.type = static_cast<PreviewLightType>(raw.type);
        light.color = vec3(raw.color);
        light.intensity = raw.intensity;
        light.position = vec3(raw.position);
        light.direction = vec3(raw.direction);
        light.inner_cos = raw.inner_cos;
        light.outer_cos = raw.outer_cos;
    }
    if (magic == kMagicV3 || magic == kMagicV4 || magic == kMagicV5 ||
        magic == kMagicV6 || magic == kMagicV7 || magic == kMagicV8 ||
        magic == kMagicV9 || magic == kMagicV10 ||
        (magic == kMagicV11 || (magic == kMagicV12 || magic == kMagicV13))) {
        const auto object_count = r.pod<std::uint32_t>();
        if (object_count > kMaxObjects)
            throw std::runtime_error("Too many preview objects");
        scene.objects.resize(object_count);
        for (auto &object : scene.objects) {
            const auto name_bytes = r.pod<std::uint32_t>();
            if (name_bytes == 0 || name_bytes > kMaxNameBytes)
                throw std::runtime_error("Invalid preview object name");
            object.name.resize(name_bytes);
            r.read(object.name.data(), name_bytes);
            object.first_draw = r.pod<std::uint32_t>();
            object.draw_count = r.pod<std::uint32_t>();
            if (magic == kMagicV4 || magic == kMagicV5 || magic == kMagicV6 ||
                magic == kMagicV7 || magic == kMagicV8 || magic == kMagicV9 ||
                magic == kMagicV10 ||
                (magic == kMagicV11 ||
                 (magic == kMagicV12 || magic == kMagicV13))) {
                object.parent = r.pod<std::int32_t>();
                object.kind =
                    static_cast<PreviewNodeKind>(r.pod<std::uint8_t>());
                object.type =
                    static_cast<PreviewObjectType>(r.pod<std::uint8_t>());
                const auto vis = r.pod<std::uint8_t>();
                object.hide_viewport = (vis & 1u) != 0;
                object.hide_render = (vis & 2u) != 0;
                r.pod<std::uint8_t>();
            }
        }
    }
    // V5 tail: the five channel slots DrawRaw has no room for. Written for
    // every draw so the block's size follows from ndraw alone.
    if (magic == kMagicV5 || magic == kMagicV6 || magic == kMagicV7 ||
        magic == kMagicV8 || magic == kMagicV9 || magic == kMagicV10 ||
        (magic == kMagicV11 || (magic == kMagicV12 || magic == kMagicV13)))
        for (auto &draw : scene.draws) {
            const auto extra = r.pod<DrawChannelsRaw>();
            for (std::size_t c = 1; c < kPreviewChannelCount; ++c)
                draw.textures[c] = extra.texture[c - 1];
        }
    if (magic == kMagicV6 || magic == kMagicV7 || magic == kMagicV8 ||
        magic == kMagicV9 || magic == kMagicV10 ||
        (magic == kMagicV11 || (magic == kMagicV12 || magic == kMagicV13))) {
        const auto seam_count = r.pod<std::uint32_t>();
        if (seam_count > kMaxIndices)
            throw std::runtime_error("Too many preview seams");
        scene.seams.resize(seam_count);
        for (auto &seam : scene.seams) {
            seam.p0 = {r.pod<float>(), r.pod<float>(), r.pod<float>()};
            seam.p1 = {r.pod<float>(), r.pod<float>(), r.pod<float>()};
        }
    }
    if (magic == kMagicV7 || magic == kMagicV8 || magic == kMagicV9 ||
        magic == kMagicV10 ||
        (magic == kMagicV11 || (magic == kMagicV12 || magic == kMagicV13))) {
        const auto camera_count = r.pod<std::uint32_t>();
        if (camera_count > kMaxObjects)
            throw std::runtime_error("Too many preview cameras");
        scene.cameras.resize(camera_count);
        for (auto &camera : scene.cameras) {
            camera.orthographic = r.pod<std::uint8_t>() != 0;
            r.pod<std::uint8_t>();
            r.pod<std::uint8_t>();
            r.pod<std::uint8_t>();
            camera.vertical_fov = r.pod<float>();
            camera.orthographic_scale = r.pod<float>();
            camera.near_clip = r.pod<float>();
            camera.far_clip = r.pod<float>();
            if (magic == kMagicV9 || magic == kMagicV10 ||
                (magic == kMagicV11 ||
                 (magic == kMagicV12 || magic == kMagicV13))) {
                camera.position = {r.pod<float>(), r.pod<float>(),
                                   r.pod<float>()};
                camera.direction = {r.pod<float>(), r.pod<float>(),
                                    r.pod<float>()};
                camera.up = {r.pod<float>(), r.pod<float>(), r.pod<float>()};
            }
        }
    }
    if (magic == kMagicV8 || magic == kMagicV9 || magic == kMagicV10 ||
        (magic == kMagicV11 || (magic == kMagicV12 || magic == kMagicV13)))
        for (auto &object : scene.objects)
            object.persistent_id = r.pod<std::uint64_t>();
    if (magic == kMagicV10 ||
        (magic == kMagicV11 || (magic == kMagicV12 || magic == kMagicV13)))
        for (auto &object : scene.objects)
            object.sibling_order = r.pod<std::int32_t>();
    if ((magic == kMagicV11 || (magic == kMagicV12 || magic == kMagicV13)))
        for (auto &camera : scene.cameras)
            camera.display_size = r.pod<float>();
    if ((magic == kMagicV12 || magic == kMagicV13)) {
        for (auto &object : scene.objects)
            for (auto &value : object.rest)
                value = r.pod<float>();
        scene.unit_scale = r.pod<float>();
        scene.unit_origin = {r.pod<float>(), r.pod<float>(), r.pod<float>()};
        for (auto &camera : scene.cameras)
            camera.orthographic_aspect = r.pod<float>();
        for (auto &texture : scene.textures) {
            texture.sampler.wrap_s = r.pod<std::uint16_t>();
            texture.sampler.wrap_t = r.pod<std::uint16_t>();
            texture.sampler.mag_filter = r.pod<std::uint16_t>();
            texture.sampler.min_filter = r.pod<std::uint16_t>();
        }
        validate_round_trip_data(scene);
    }
    if (magic == kMagicV13)
        for (auto &draw : scene.draws) {
            // Each list is its length, then its entries: 0 or one per
            // triangle, which validate_geometry checks.
            const auto sets = r.pod<std::uint32_t>();
            if (sets > kMaxIndices / 3)
                throw std::runtime_error("Too many preview face sets");
            draw.face_sets.resize(sets);
            if (sets)
                r.read(draw.face_sets.data(),
                       draw.face_sets.size() * sizeof(std::uint32_t));
            const auto hidden = r.pod<std::uint32_t>();
            if (hidden > kMaxIndices / 3)
                throw std::runtime_error("Too many preview hidden flags");
            draw.hidden.resize(hidden);
            if (hidden)
                r.read(draw.hidden.data(), draw.hidden.size());
        }
    ensure_objects(scene);
    validate_geometry(scene);
    repair_unbound_channel_slots(scene);
    return scene;
}

void save_preview_scene(const std::filesystem::path &path,
                        const PreviewScene &scene) {
    auto written = scene;
    ensure_objects(written);
    validate_geometry(written);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
        throw std::runtime_error("Cannot write preview file");
    auto write = [&](const void *data, std::size_t size) {
        if (!out.write(static_cast<const char *>(data),
                       static_cast<std::streamsize>(size)))
            throw std::runtime_error("Failed writing preview file");
    };
    write(kMagicV13.data(), kMagicV13.size());
    const std::uint32_t flags = 0;
    const auto nverts = static_cast<std::uint32_t>(written.vertices.size());
    const auto nidx = static_cast<std::uint32_t>(written.indices.size());
    const auto ndraw = static_cast<std::uint32_t>(written.draws.size());
    const auto ntex = static_cast<std::uint32_t>(written.textures.size());
    const auto nlight = static_cast<std::uint32_t>(written.lights.size());
    write(&flags, sizeof(flags));
    write(&nverts, sizeof(nverts));
    write(&nidx, sizeof(nidx));
    write(&ndraw, sizeof(ndraw));
    write(&ntex, sizeof(ntex));
    write(&nlight, sizeof(nlight));
    write(&written.ambient.x, sizeof(float));
    write(&written.ambient.y, sizeof(float));
    write(&written.ambient.z, sizeof(float));
    write(written.vertices.data(),
          written.vertices.size() * sizeof(PreviewVertex));
    write(written.indices.data(),
          written.indices.size() * sizeof(std::uint32_t));
    for (const auto &draw : written.draws) {
        DrawRaw raw{draw.first_index,
                    draw.index_count,
                    {draw.base_color.x, draw.base_color.y, draw.base_color.z},
                    draw.roughness,
                    draw.metallic,
                    draw.textures[0]};
        write(&raw, sizeof(raw));
    }
    for (const auto &tex : scene.textures) {
        write(&tex.width, sizeof(tex.width));
        write(&tex.height, sizeof(tex.height));
        const auto bytes = static_cast<std::uint32_t>(tex.rgba.size());
        write(&bytes, sizeof(bytes));
        if (bytes)
            write(tex.rgba.data(), tex.rgba.size());
    }
    for (const auto &light : scene.lights) {
        LightRaw raw{};
        raw.type = static_cast<std::uint8_t>(light.type);
        raw.color[0] = light.color.x;
        raw.color[1] = light.color.y;
        raw.color[2] = light.color.z;
        raw.intensity = light.intensity;
        raw.position[0] = light.position.x;
        raw.position[1] = light.position.y;
        raw.position[2] = light.position.z;
        raw.direction[0] = light.direction.x;
        raw.direction[1] = light.direction.y;
        raw.direction[2] = light.direction.z;
        raw.inner_cos = light.inner_cos;
        raw.outer_cos = light.outer_cos;
        write(&raw, sizeof(raw));
    }
    const auto nobj = static_cast<std::uint32_t>(written.objects.size());
    write(&nobj, sizeof(nobj));
    for (const auto &object : written.objects) {
        const auto name_bytes = static_cast<std::uint32_t>(object.name.size());
        write(&name_bytes, sizeof(name_bytes));
        write(object.name.data(), object.name.size());
        write(&object.first_draw, sizeof(object.first_draw));
        write(&object.draw_count, sizeof(object.draw_count));
        write(&object.parent, sizeof(object.parent));
        const auto kind = static_cast<std::uint8_t>(object.kind);
        const auto type = static_cast<std::uint8_t>(object.type);
        const std::uint8_t vis = static_cast<std::uint8_t>(
            (object.hide_viewport ? 1u : 0u) | (object.hide_render ? 2u : 0u));
        const std::uint8_t pad{};
        write(&kind, sizeof(kind));
        write(&type, sizeof(type));
        write(&vis, sizeof(vis));
        write(&pad, sizeof(pad));
    }
    for (const auto &draw : written.draws) {
        DrawChannelsRaw extra{};
        for (std::size_t c = 1; c < kPreviewChannelCount; ++c)
            extra.texture[c - 1] = draw.textures[c];
        write(&extra, sizeof(extra));
    }
    const auto nseams = static_cast<std::uint32_t>(written.seams.size());
    write(&nseams, sizeof(nseams));
    for (const auto &seam : written.seams) {
        write(&seam.p0.x, sizeof(float));
        write(&seam.p0.y, sizeof(float));
        write(&seam.p0.z, sizeof(float));
        write(&seam.p1.x, sizeof(float));
        write(&seam.p1.y, sizeof(float));
        write(&seam.p1.z, sizeof(float));
    }
    const auto ncameras = static_cast<std::uint32_t>(written.cameras.size());
    write(&ncameras, sizeof(ncameras));
    for (const auto &camera : written.cameras) {
        const std::uint8_t orthographic = camera.orthographic ? 1U : 0U;
        const std::uint8_t pad[3]{};
        write(&orthographic, sizeof(orthographic));
        write(pad, sizeof(pad));
        write(&camera.vertical_fov, sizeof(float));
        write(&camera.orthographic_scale, sizeof(float));
        write(&camera.near_clip, sizeof(float));
        write(&camera.far_clip, sizeof(float));
        write(&camera.position.x, sizeof(float));
        write(&camera.position.y, sizeof(float));
        write(&camera.position.z, sizeof(float));
        write(&camera.direction.x, sizeof(float));
        write(&camera.direction.y, sizeof(float));
        write(&camera.direction.z, sizeof(float));
        write(&camera.up.x, sizeof(float));
        write(&camera.up.y, sizeof(float));
        write(&camera.up.z, sizeof(float));
    }
    for (const auto &object : written.objects)
        write(&object.persistent_id, sizeof(object.persistent_id));
    for (const auto &object : written.objects)
        write(&object.sibling_order, sizeof(object.sibling_order));
    for (const auto &camera : written.cameras)
        write(&camera.display_size, sizeof(float));
    for (const auto &object : written.objects)
        write(object.rest.data(), object.rest.size() * sizeof(float));
    write(&written.unit_scale, sizeof(float));
    write(&written.unit_origin.x, sizeof(float));
    write(&written.unit_origin.y, sizeof(float));
    write(&written.unit_origin.z, sizeof(float));
    for (const auto &camera : written.cameras)
        write(&camera.orthographic_aspect, sizeof(float));
    for (const auto &texture : written.textures) {
        write(&texture.sampler.wrap_s, sizeof(std::uint16_t));
        write(&texture.sampler.wrap_t, sizeof(std::uint16_t));
        write(&texture.sampler.mag_filter, sizeof(std::uint16_t));
        write(&texture.sampler.min_filter, sizeof(std::uint16_t));
    }
    for (const auto &draw : written.draws) {
        const auto sets = static_cast<std::uint32_t>(draw.face_sets.size());
        write(&sets, sizeof(sets));
        write(draw.face_sets.data(), sets * sizeof(std::uint32_t));
        const auto hidden = static_cast<std::uint32_t>(draw.hidden.size());
        write(&hidden, sizeof(hidden));
        write(draw.hidden.data(), hidden);
    }
}

Mesh load_preview(const std::filesystem::path &path) {
    return to_mesh(load_preview_scene(path));
}

void frame_preview(Mesh &mesh) {
    PreviewScene scene = from_v1_mesh(mesh);
    frame_preview_scene(scene);
    mesh = to_mesh(scene);
}

void frame_preview_scene(PreviewScene &scene) {
    if (scene.vertices.empty())
        throw std::runtime_error("Cannot frame empty geometry");
    const auto b = bounds(scene);
    std::array<double, 3> center{(b[0] + b[3]) * .5, (b[1] + b[4]) * .5,
                                 (b[2] + b[5]) * .5};
    double radius2 = 0;
    for (std::size_t i = 0; i < 3; ++i)
        radius2 += (b[i + 3] - center[i]) * (b[i + 3] - center[i]);
    const double radius = std::sqrt(radius2);
    if (!(radius > 0) || !std::isfinite(radius))
        throw std::runtime_error("Preview has invalid bounds");
    auto xform = [&](Vec3 p) {
        return Vec3{static_cast<float>((p.x - center[0]) / radius),
                    static_cast<float>((p.y - center[1]) / radius),
                    static_cast<float>((p.z - center[2]) / radius)};
    };
    for (auto &v : scene.vertices)
        v.position = xform(v.position);
    for (auto &seam : scene.seams) {
        seam.p0 = xform(seam.p0);
        seam.p1 = xform(seam.p1);
    }
    for (auto &light : scene.lights) {
        light.position = xform(light.position);
        if (light.type != PreviewLightType::directional)
            light.intensity = static_cast<float>(
                static_cast<double>(light.intensity) / (radius * radius));
        light.radius = static_cast<float>(light.radius / radius);
        light.size = static_cast<float>(light.size / radius);
        light.size_y = static_cast<float>(light.size_y / radius);
    }
    for (auto &camera : scene.cameras) {
        camera.position = xform(camera.position);
        camera.display_size = static_cast<float>(
            static_cast<double>(camera.display_size) / radius);
        camera.focus_distance = static_cast<float>(
            static_cast<double>(camera.focus_distance) / radius);
        if (camera.orthographic)
            camera.orthographic_scale = static_cast<float>(
                static_cast<double>(camera.orthographic_scale) / radius);
    }
    // Rest matrices live in scene units, so the framing applies to them too:
    // rest' = F * rest, with F the uniform scale-and-shift above.
    for (auto &object : scene.objects) {
        auto &m = object.rest;
        for (std::size_t column = 0; column < 4; ++column) {
            const auto base = column * 4;
            const double w = m[base + 3];
            for (std::size_t row = 0; row < 3; ++row)
                m[base + row] = static_cast<float>(
                    (static_cast<double>(m[base + row]) - center[row] * w) /
                    radius);
        }
    }
    // Compose with any earlier framing: file = old * unit_scale + unit_origin
    // and old = new * radius + center.
    const double previous = scene.unit_scale;
    scene.unit_origin = {
        static_cast<float>(center[0] * previous + scene.unit_origin.x),
        static_cast<float>(center[1] * previous + scene.unit_origin.y),
        static_cast<float>(center[2] * previous + scene.unit_origin.z)};
    scene.unit_scale = static_cast<float>(radius * previous);
}

PreviewScene make_cube_preview() {
    const auto cube = make_cube_mesh(MeshId{1});
    auto scene = from_v1_mesh(cube);
    // make_cube_mesh emits each face as four corner vertices in a-b-c-d
    // winding. Without UVs the default scene cannot be texture painted at all,
    // and a shared unit square would make every face show the same texels, so
    // the six faces get their own cell of a 3x2 atlas with a margin against
    // bleeding.
    constexpr float corner[4][2]{
        {0.F, 0.F}, {1.F, 0.F}, {1.F, 1.F}, {0.F, 1.F}};
    constexpr float inset = 0.03F;
    for (std::size_t i = 0; i < scene.vertices.size(); ++i) {
        const std::size_t face = i / 4;
        const auto column = static_cast<float>(face % 3);
        const auto row = static_cast<float>(face / 3);
        const float s = inset + corner[i % 4][0] * (1.F - 2.F * inset);
        const float t = inset + corner[i % 4][1] * (1.F - 2.F * inset);
        scene.vertices[i].u = (column + s) / 3.F;
        scene.vertices[i].v = (row + t) / 2.F;
    }
    return scene;
}

namespace {

void hash_geometry(SceneHash &hash, const PreviewScene &scene) noexcept {
    hash.value(static_cast<std::uint64_t>(scene.vertices.size()));
    for (const auto &vertex : scene.vertices) {
        hash_vec3(hash, vertex.position);
        hash_vec3(hash, vertex.normal);
        hash.real(vertex.u);
        hash.real(vertex.v);
    }
    hash.value(static_cast<std::uint64_t>(scene.indices.size()));
    for (const auto index : scene.indices)
        hash.value(index);
}

std::uint64_t hash_after_geometry(SceneHash &hash,
                                  const PreviewScene &scene) noexcept;

} // namespace

std::uint64_t preview_scene_hash(const PreviewScene &scene) noexcept {
    SceneHash hash;
    hash_geometry(hash, scene);
    return hash_after_geometry(hash, scene);
}

std::uint64_t preview_geometry_hash(const PreviewScene &scene) noexcept {
    SceneHash hash;
    hash_geometry(hash, scene);
    return hash.get();
}

std::uint64_t preview_scene_hash(const PreviewScene &scene,
                                 std::uint64_t geometry) noexcept {
    SceneHash hash;
    hash.value(geometry);
    return hash_after_geometry(hash, scene);
}

namespace {

std::uint64_t hash_after_geometry(SceneHash &hash,
                                  const PreviewScene &scene) noexcept {
    hash.value(static_cast<std::uint64_t>(scene.draws.size()));
    for (const auto &draw : scene.draws) {
        hash.value(draw.first_index);
        hash.value(draw.index_count);
        hash_vec3(hash, draw.base_color);
        hash.real(draw.roughness);
        hash.real(draw.metallic);
        hash.real(draw.subsurface);
        hash.real(draw.subsurface_radius.x);
        hash.real(draw.subsurface_radius.y);
        hash.real(draw.subsurface_radius.z);
        for (const auto texture : draw.textures)
            hash.value(texture);
        // Only when changed, so a scene without them hashes as before.
        if (draw.bsdf != BsdfInputs{}) {
            const auto &b = draw.bsdf;
            hash_vec3(hash, b.emission_color);
            hash_vec3(hash, b.sheen_tint);
            hash_vec3(hash, b.specular_tint);
            hash.value(static_cast<std::uint64_t>(b.alpha_mode));
            if (b.emission_sampling != EmissionSampling::automatic)
                hash.value(static_cast<std::uint64_t>(b.emission_sampling) +
                           16U);
            for (const float x :
                 {b.emission_strength, b.alpha, b.alpha_cutoff, b.transmission,
                  b.ior, b.coat, b.coat_roughness, b.sheen, b.sheen_roughness,
                  b.specular_level})
                hash.real(x);
        }
        // Only when set, so a scene without volumes hashes as before.
        if (draw.volume != VolumeInputs{}) {
            const auto &v = draw.volume;
            hash_vec3(hash, v.color);
            hash_vec3(hash, v.absorption_color);
            hash_vec3(hash, v.emission_color);
            for (const float x :
                 {v.density, v.anisotropy, v.emission_strength})
                hash.real(x);
            hash.value(v.surface ? 1U : 0U);
        }
        // Only when present, so a scene without them hashes as before.
        if (!draw.face_sets.empty() || !draw.hidden.empty()) {
            hash.value(static_cast<std::uint64_t>(draw.face_sets.size()));
            for (const auto set : draw.face_sets)
                hash.value(set);
            hash.value(static_cast<std::uint64_t>(draw.hidden.size()));
            for (const auto flag : draw.hidden)
                hash.value(flag);
        }
    }
    hash.value(static_cast<std::uint64_t>(scene.textures.size()));
    for (const auto &texture : scene.textures) {
        hash.value(texture.width);
        hash.value(texture.height);
        hash.value(static_cast<std::uint64_t>(texture.rgba.size()));
        if (!texture.rgba.empty())
            hash.bytes(texture.rgba.data(), texture.rgba.size());
    }
    hash.value(static_cast<std::uint64_t>(scene.lights.size()));
    for (const auto &light : scene.lights) {
        hash.value(light.type);
        hash_vec3(hash, light.color);
        hash.real(light.intensity);
        hash_vec3(hash, light.position);
        hash_vec3(hash, light.direction);
        hash.real(light.inner_cos);
        hash.real(light.outer_cos);
        // Sizes only where a light has them, so a scene of point lights
        // hashes as it did before lights had sizes.
        if (light.radius != 0.F || light.angle != 0.F ||
            light.type == PreviewLightType::area) {
            hash.real(light.radius);
            hash.real(light.angle);
            hash.value(light.shape);
            hash.real(light.size);
            hash.real(light.size_y);
            hash_vec3(hash, light.axis);
        }
    }
    hash.value(static_cast<std::uint64_t>(scene.cameras.size()));
    for (const auto &camera : scene.cameras) {
        hash.value(camera.orthographic);
        hash.real(camera.vertical_fov);
        hash.real(camera.orthographic_scale);
        hash.real(camera.near_clip);
        hash.real(camera.far_clip);
        hash_vec3(hash, camera.position);
        hash_vec3(hash, camera.direction);
        hash_vec3(hash, camera.up);
        hash.real(camera.display_size);
        hash.value(camera.dof);
        hash.real(camera.fstop);
        hash.real(camera.focus_distance);
        // Only when set, so a round, unfocused lens hashes as before.
        if (camera.aperture_blades != 0 || camera.aperture_rotation != 0.F ||
            camera.aperture_ratio != 1.F || camera.focus_object != -1) {
            hash.value(camera.aperture_blades);
            hash.real(camera.aperture_rotation);
            hash.real(camera.aperture_ratio);
            hash.value(camera.focus_object);
        }
    }
    // Only when present, so a scene without them hashes as before.
    if (!scene.materials.empty()) {
        hash.value(static_cast<std::uint64_t>(scene.materials.size()));
        for (const auto &m : scene.materials) {
            hash.text(m.name);
            for (const auto texture : m.textures)
                hash.value(texture);
        }
        for (const auto &draw : scene.draws)
            hash.value(draw.material);
    }
    hash.value(static_cast<std::uint64_t>(scene.objects.size()));
    for (const auto &object : scene.objects) {
        hash.text(object.name);
        hash.value(object.first_draw);
        hash.value(object.draw_count);
        hash.value(object.parent);
        hash.value(object.kind);
        hash.value(object.type);
        hash.value(object.hide_viewport);
        hash.value(object.hide_render);
        hash.value(object.exclude);
        hash.value(object.holdout);
        // Only when set, so scenes without catchers hash as before.
        if (object.shadow_catcher)
            hash.value(std::uint64_t{0x5CA7C4E2});
        if (object.flat_shading)
            hash.value(std::uint64_t{0xF1A75EAD});
        hash.value(object.indirect_only);
        hash.value(object.ray_visibility);
        hash.value(object.instance_of);
        for (const auto link : object.collections)
            hash.value(link);
        hash.value(object.persistent_id);
        hash.value(object.sibling_order);
    }
    hash.value(static_cast<std::uint64_t>(scene.seams.size()));
    for (const auto &seam : scene.seams) {
        hash_vec3(hash, seam.p0);
        hash_vec3(hash, seam.p1);
    }
    hash.value(scene.ambient.x);
    hash.value(scene.ambient.y);
    hash.value(scene.ambient.z);
    return hash.get();
}

} // namespace

bool preview_object_hidden(std::span<const PreviewObject> objects, int object,
                           bool render_visibility,
                           std::span<const char> deleted) noexcept {
    // Hidden when it says so or every route holding it is hidden. A malformed
    // cycle cannot make an otherwise hidden subtree visible.
    const auto route = [&](const auto &self, int at,
                           std::size_t depth) noexcept -> bool {
        if (at < 0)
            return false;
        const auto index = static_cast<std::size_t>(at);
        if (index >= objects.size())
            return true;
        if (depth > objects.size())
            return true;
        const auto &node = objects[index];
        if ((index < deleted.size() && deleted[index] != 0) || node.exclude ||
            (render_visibility ? node.hide_render : node.hide_viewport))
            return true;
        if (!self(self, node.parent, depth + 1))
            return false;
        if (node.parent < 0)
            return false;
        for (const auto link : node.collections)
            if (!self(self, link, depth + 1))
                return false;
        return true;
    };
    return route(route, object, 0);
}

std::uint64_t preview_visibility_hash(const PreviewScene &scene,
                                      std::span<const char> deleted) noexcept {
    SceneHash hash;
    hash.value(scene.objects.size());
    for (std::size_t i = 0; i < scene.objects.size(); ++i) {
        const auto &object = scene.objects[i];
        hash.value(object.parent);
        hash.value(object.hide_viewport);
        hash.value(object.hide_render);
        hash.value(object.exclude);
        hash.value(object.holdout);
        // Only when set, so scenes without catchers hash as before.
        if (object.shadow_catcher)
            hash.value(std::uint64_t{0x5CA7C4E2});
        if (object.flat_shading)
            hash.value(std::uint64_t{0xF1A75EAD});
        hash.value(object.indirect_only);
        hash.value(object.ray_visibility);
        hash.value(object.instance_of);
        for (const auto link : object.collections)
            hash.value(link);
        hash.value(i < deleted.size() && deleted[i] != 0);
    }
    return hash.get();
}

std::uint64_t preview_texture_hash(const PreviewTexture &texture) noexcept {
    SceneHash hash;
    hash.value(texture.width);
    hash.value(texture.height);
    hash.value(static_cast<std::uint64_t>(texture.rgba.size()));
    if (!texture.rgba.empty())
        hash.bytes(texture.rgba.data(), texture.rgba.size());
    return hash.get();
}

std::uint64_t
combine_texture_hashes(std::span<const std::uint64_t> hashes) noexcept {
    SceneHash hash;
    hash.value(static_cast<std::uint64_t>(hashes.size()));
    for (const auto h : hashes)
        hash.value(h);
    return hash.get();
}

std::uint64_t preview_texture_hash(const PreviewScene &scene) noexcept {
    std::vector<std::uint64_t> hashes;
    hashes.reserve(scene.textures.size());
    for (const auto &texture : scene.textures)
        hashes.push_back(preview_texture_hash(texture));
    return combine_texture_hashes(hashes);
}

namespace {
void sort_siblings(const PreviewScene &scene, std::vector<int> &siblings) {
    std::stable_sort(siblings.begin(), siblings.end(), [&](int a, int b) {
        const auto oa =
            scene.objects[static_cast<std::size_t>(a)].sibling_order;
        const auto ob =
            scene.objects[static_cast<std::size_t>(b)].sibling_order;
        if (oa != ob)
            return oa < ob;
        return a < b;
    });
}

void renumber_siblings(PreviewScene &scene, const std::vector<int> &siblings) {
    for (int i = 0; i < static_cast<int>(siblings.size()); ++i)
        scene
            .objects[static_cast<std::size_t>(
                siblings[static_cast<std::size_t>(i)])]
            .sibling_order = i;
}

[[nodiscard]] bool is_descendant(const PreviewScene &scene, int ancestor,
                                 int node) {
    int guard = 0;
    for (int walk = node; walk >= 0 && guard < 64;
         walk = scene.objects[static_cast<std::size_t>(walk)].parent, ++guard)
        if (walk == ancestor)
            return true;
    return false;
}

std::vector<int> siblings_of(const PreviewScene &scene, int parent) {
    std::vector<int> siblings;
    for (int i = 0; i < static_cast<int>(scene.objects.size()); ++i) {
        const auto object_parent =
            scene.objects[static_cast<std::size_t>(i)].parent;
        if (parent < 0 ? object_parent < 0 : object_parent == parent)
            siblings.push_back(i);
    }
    sort_siblings(scene, siblings);
    return siblings;
}
} // namespace

PreviewOutliner preview_outliner(const PreviewScene &scene) {
    PreviewOutliner tree;
    tree.children.assign(scene.objects.size(), {});
    for (int i = 0; i < static_cast<int>(scene.objects.size()); ++i) {
        const auto parent = scene.objects[static_cast<std::size_t>(i)].parent;
        if (parent < 0)
            tree.roots.push_back(i);
        else if (parent < static_cast<int>(scene.objects.size()))
            tree.children[static_cast<std::size_t>(parent)].push_back(i);
    }
    sort_siblings(scene, tree.roots);
    for (auto &kids : tree.children)
        sort_siblings(scene, kids);
    return tree;
}

bool preview_reparent(PreviewScene &scene, int object, int parent) {
    if (object < 0 || object >= static_cast<int>(scene.objects.size()))
        return false;
    if (parent >= static_cast<int>(scene.objects.size()))
        return false;
    if (object == parent)
        return false;
    if (parent >= 0 && is_descendant(scene, object, parent))
        return false;
    const auto dest = siblings_of(scene, parent);
    std::int32_t next = 0;
    for (int sibling : dest)
        if (sibling != object)
            next =
                std::max(next, scene.objects[static_cast<std::size_t>(sibling)]
                                       .sibling_order +
                                   1);
    auto &node = scene.objects[static_cast<std::size_t>(object)];
    node.parent = parent;
    node.sibling_order = next;
    return true;
}

bool preview_move_sibling(PreviewScene &scene, int object, int delta) {
    if (object < 0 || object >= static_cast<int>(scene.objects.size()) ||
        delta == 0)
        return false;
    const auto parent = scene.objects[static_cast<std::size_t>(object)].parent;
    auto siblings = siblings_of(scene, parent);
    const auto found = std::find(siblings.begin(), siblings.end(), object);
    if (found == siblings.end())
        return false;
    const auto index = static_cast<int>(found - siblings.begin());
    const auto next = index + delta;
    if (next < 0 || next >= static_cast<int>(siblings.size()))
        return false;
    std::swap(siblings[static_cast<std::size_t>(index)],
              siblings[static_cast<std::size_t>(next)]);
    renumber_siblings(scene, siblings);
    return true;
}

bool preview_place(PreviewScene &scene, int object, int parent, int before) {
    if (!preview_reparent(scene, object, parent))
        return false;
    auto siblings = siblings_of(scene, parent);
    std::erase(siblings, object);
    const auto at = std::find(siblings.begin(), siblings.end(), before);
    siblings.insert(at, object);
    renumber_siblings(scene, siblings);
    return true;
}

} // namespace dcc
