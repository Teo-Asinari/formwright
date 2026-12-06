#include "dcc/outliner_ops.hpp"
// Building an immutable TraceScene from the display snapshot: visibility,
// object matrices, per-draw materials and maps, lights, and the environment.

#include "path_trace_internal.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <unordered_map>

namespace dcc {
namespace {

using namespace trace;
using Matrix = std::array<float, 16>;

constexpr Matrix kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

Vec3 transform_point(const Matrix &m, Vec3 p) {
    return {m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12],
            m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
            m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]};
}

Vec3 transform_vector(const Matrix &m, Vec3 v) {
    return {m[0] * v.x + m[4] * v.y + m[8] * v.z,
            m[1] * v.x + m[5] * v.y + m[9] * v.z,
            m[2] * v.x + m[6] * v.y + m[10] * v.z};
}

// Normals move by the cofactor matrix, which is the inverse transpose up to
// the determinant; its sign keeps mirrored objects facing outward.
struct NormalMatrix {
    Vec3 c0, c1, c2;
    float sign{1.F};
    [[nodiscard]] Vec3 apply(Vec3 n) const {
        return normalize((c0 * n.x + c1 * n.y + c2 * n.z) * sign);
    }
};

NormalMatrix normal_matrix(const Matrix &m) {
    const Vec3 x{m[0], m[1], m[2]}, y{m[4], m[5], m[6]}, z{m[8], m[9], m[10]};
    NormalMatrix n{cross(y, z), cross(z, x), cross(x, y)};
    n.sign = dot(x, cross(y, z)) < 0.F ? -1.F : 1.F;
    return n;
}

float srgb_to_linear(float c) { return std::pow(std::max(c, 0.F), 2.2F); }

void validate(const TraceSceneInput &input) {
    if (input.scene == nullptr)
        throw std::invalid_argument("trace scene input has no scene");
    const auto objects = input.scene->objects.size();
    if (!input.object_models.empty() && input.object_models.size() != objects)
        throw std::invalid_argument("trace object matrices do not match");
    if (!input.object_hidden.empty() && input.object_hidden.size() != objects)
        throw std::invalid_argument("trace object visibility does not match");
    for (const auto &o : input.overrides)
        if (o.draw >= input.scene->draws.size())
            throw std::invalid_argument("trace map override draw is invalid");
    const auto &env = input.environment;
    if (env.rgb.size() != static_cast<std::size_t>(env.width) * env.height * 3)
        throw std::invalid_argument("trace environment size is invalid");
    const auto &bg = input.background;
    if (!bg.rgb.empty() && (bg.width != env.width || bg.height != env.height ||
                            bg.rgb.size() != env.rgb.size()))
        throw std::invalid_argument(
            "trace background is not the environment's size");
}

// Hidden if the object says so, or every route holding it is hidden.
std::vector<std::uint8_t> hidden_objects(const TraceSceneInput &input) {
    const auto &objects = input.scene->objects;
    std::vector<std::uint8_t> hidden(objects.size(), 0);
    const auto route = [&](const auto &self, int at,
                           std::size_t depth) -> bool {
        if (at < 0)
            return false;
        const auto node = static_cast<std::size_t>(at);
        if (node >= objects.size() || depth > objects.size())
            return true;
        const bool flagged =
            !input.object_hidden.empty() && input.object_hidden[node] != 0;
        if (flagged || objects[node].hide_render || objects[node].exclude)
            return true;
        if (!self(self, objects[node].parent, depth + 1))
            return false;
        if (objects[node].parent < 0)
            return false;
        for (const auto link : objects[node].collections)
            if (!self(self, link, depth + 1))
                return false;
        return true;
    };
    for (std::size_t i = 0; i < objects.size(); ++i)
        hidden[i] = route(route, static_cast<int>(i), 0) ? 1 : 0;
    return hidden;
}

// Holdout and Indirect Only reach everything under the row that has them.
std::uint32_t camera_visibility(const std::vector<PreviewObject> &objects,
                                std::size_t object) {
    std::uint32_t out = 0;
    int walk = static_cast<int>(object);
    for (std::size_t guard = 0; walk >= 0 && guard <= objects.size();
         ++guard) {
        const auto node = static_cast<std::size_t>(walk);
        if (node >= objects.size())
            break;
        out |= ((~objects[node].ray_visibility) & kRayAll) << kTraceRayShift;
        if (objects[node].holdout)
            out |= kTraceHoldout;
        if (objects[node].indirect_only)
            out |= kTraceCameraHidden;
        if (node == object && objects[node].shadow_catcher)
            out |= kTraceShadowCatcher;
        walk = objects[node].parent;
    }
    return out;
}

const Matrix &model_of(const TraceSceneInput &input, std::size_t object) {
    return input.object_models.empty() ? kIdentity
                                       : input.object_models[object];
}

class TextureTable {
  public:
    explicit TextureTable(TraceScene &scene) : scene_(scene) {}
    std::int32_t add(const PreviewTexture *texture) {
        if (texture == nullptr || texture->width == 0 || texture->height == 0)
            return -1;
        const auto expected =
            static_cast<std::size_t>(texture->width) * texture->height * 4;
        if (texture->rgba.size() != expected)
            return -1;
        const auto found = index_.find(texture);
        if (found != index_.end())
            return found->second;
        const auto id = static_cast<std::int32_t>(scene_.textures.size());
        scene_.textures.push_back(
            {texture->width, texture->height, texture->rgba});
        index_.emplace(texture, id);
        return id;
    }

  private:
    TraceScene &scene_;
    std::unordered_map<const PreviewTexture *, std::int32_t> index_;
};

// Cycles' Principled Volume (svm_node_principled_volume): scattering
// density * color, absorption from what the color does not scatter, tinted
// by the absorption color, and emission per unit length.
void make_volume(const VolumeInputs &v, trace::Material &m) {
    m.surface = v.surface;
    m.has_volume = v.present();
    if (!m.has_volume)
        return;
    const auto one = [](float c) { return std::max(1.F - c, 0.F); };
    const Vec3 c = max3(v.color, Vec3{});
    const Vec3 absorption{
        one(c.x) * one(std::sqrt(std::max(v.absorption_color.x, 0.F))),
        one(c.y) * one(std::sqrt(std::max(v.absorption_color.y, 0.F))),
        one(c.z) * one(std::sqrt(std::max(v.absorption_color.z, 0.F)))};
    m.sigma_s = c * v.density;
    m.sigma_t = (c + absorption) * v.density;
    m.volume_emission = v.emission_color * v.emission_strength;
    m.anisotropy = std::clamp(v.anisotropy, -0.99F, 0.99F);
}

void add_materials(const TraceSceneInput &input, TraceScene &scene) {
    const auto &preview = *input.scene;
    TextureTable table(scene);
    scene.materials.reserve(preview.draws.size());
    for (const auto &draw : preview.draws) {
        trace::Material m;
        m.base_color = {srgb_to_linear(draw.base_color.x),
                        srgb_to_linear(draw.base_color.y),
                        srgb_to_linear(draw.base_color.z)};
        m.roughness = draw.roughness;
        m.metallic = draw.metallic;
        m.subsurface = draw.subsurface;
        m.subsurface_radius = draw.subsurface_radius;
        m.bsdf = draw.bsdf;
        m.index = draw.material >= 0
                      ? static_cast<std::uint32_t>(draw.material) + 1
                      : 0;
        scene.has_alpha =
            scene.has_alpha || draw.bsdf.alpha_mode != AlphaMode::opaque;
        make_volume(draw.volume, m);
        scene.has_volume = scene.has_volume || m.has_volume || !m.surface;
        for (std::size_t c = 0; c < kPreviewChannelCount; ++c) {
            const auto slot = draw.textures[c];
            if (slot >= 0 &&
                static_cast<std::size_t>(slot) < preview.textures.size())
                m.maps[c] = table.add(
                    &preview.textures[static_cast<std::size_t>(slot)]);
        }
        scene.materials.push_back(m);
    }
    for (const auto &o : input.overrides)
        for (std::size_t c = 0; c < kTraceChannelCount; ++c)
            if (o.maps[c] != nullptr)
                scene.materials[o.draw].maps[c] = table.add(o.maps[c]);
}

struct DrawContext {
    const Matrix *model{};
    NormalMatrix normals;
    std::uint32_t material{};
    std::uint32_t object{};
    std::uint32_t visibility{};
    bool flat{};
};

void add_draw_triangles(const PreviewScene &preview, const PreviewDraw &draw,
                        const DrawContext &ctx,
                        std::vector<TriangleGeometry> &geometry,
                        std::vector<TriangleShading> &shading,
                        std::vector<TrianglePaint> &paint) {
    const bool painted = has_vertex_materials(preview);
    const auto end =
        static_cast<std::size_t>(draw.first_index) + draw.index_count;
    if (end > preview.indices.size() || draw.index_count % 3 != 0)
        throw std::invalid_argument("trace draw index range is invalid");
    for (std::size_t i = draw.first_index; i < end; i += 3) {
        TriangleShading s;
        s.material = ctx.material;
        s.object = ctx.object;
        s.visibility = ctx.visibility;
        std::array<Vec3, 3> p{};
        for (std::size_t k = 0; k < 3; ++k) {
            const auto vi = preview.indices[i + k];
            if (vi >= preview.vertices.size())
                throw std::invalid_argument("trace vertex index is invalid");
            const auto &v = preview.vertices[vi];
            p[k] = transform_point(*ctx.model, v.position);
            s.normal[k] = ctx.normals.apply(v.normal);
            s.uv[k * 2] = v.u;
            s.uv[k * 2 + 1] = v.v;
        }
        // Shade Flat: all three corners take the face normal, turned to the
        // side the mesh's own normals face so the surface keeps its outside.
        if (ctx.flat) {
            auto face = cross(p[1] - p[0], p[2] - p[0]);
            if (dot(face, face) > 1e-30F) {
                face = normalize(face);
                if (dot(face, s.normal[0] + s.normal[1] + s.normal[2]) < 0.F)
                    face = face * -1.F;
                s.normal = {face, face, face};
            }
        }
        // Voxel paint the mesh carries, for triangles with any.
        if (painted) {
            TrianglePaint corners{};
            bool any = false;
            for (std::size_t k = 0; k < 3; ++k) {
                const auto vi = preview.indices[i + k];
                corners.corners[k] = preview.vertex_materials[vi];
                corners.local[k] = preview.vertices[vi].position;
                corners.local_normal[k] = preview.vertices[vi].normal;
                any = any || corners.corners[k][kVertexPaintWeight] != 0 ||
                      corners.corners[k][kVertexReliefByte] != 0;
            }
            if (any) {
                corners.to_world = {ctx.normals.c0 * ctx.normals.sign,
                                    ctx.normals.c1 * ctx.normals.sign,
                                    ctx.normals.c2 * ctx.normals.sign};
                s.paint = static_cast<std::uint32_t>(paint.size());
                paint.push_back(corners);
            }
        }
        geometry.push_back({p[0], p[1] - p[0], p[2] - p[0]});
        shading.push_back(s);
    }
}

void add_geometry(const TraceSceneInput &input,
                  const std::vector<std::uint8_t> &hidden, TraceScene &scene) {
    const auto &preview = *input.scene;
    std::vector<TriangleGeometry> geometry;
    std::vector<TriangleShading> shading;
    std::vector<TrianglePaint> paint;
    for (std::size_t oi = 0; oi < preview.objects.size(); ++oi) {
        const auto &object = preview.objects[oi];
        if (hidden[oi] != 0 || object.type != PreviewObjectType::mesh)
            continue;
        DrawContext ctx{&model_of(input, oi),
                        {},
                        0,
                        static_cast<std::uint32_t>(oi) + 1,
                        camera_visibility(preview.objects, oi),
                        object.flat_shading};
        ctx.normals = normal_matrix(*ctx.model);
        const auto last =
            static_cast<std::size_t>(object.first_draw) + object.draw_count;
        if (last > preview.draws.size())
            throw std::invalid_argument("trace object draw range is invalid");
        for (auto di = object.first_draw; di < last; ++di) {
            ctx.material = di;
            add_draw_triangles(preview, preview.draws[di], ctx, geometry,
                               shading, paint);
        }
    }
    // Collection instances: the same triangles, at the Empty's matrix.
    std::vector<std::array<float, 16>> models(preview.objects.size());
    for (std::size_t oi = 0; oi < models.size(); ++oi)
        models[oi] = model_of(input, oi);
    std::vector<std::uint8_t> gone(hidden.size(), 0);
    if (!input.object_hidden.empty())
        std::copy_n(input.object_hidden.begin(),
                    std::min(gone.size(), input.object_hidden.size()),
                    gone.begin());
    // A hidden Empty shows nothing; its source's own hiding does not count.
    for (std::size_t oi = 0; oi < gone.size(); ++oi)
        if (preview.objects[oi].instance_of >= 0 && hidden[oi] != 0)
            gone[oi] = 1;
    for (const auto &instance : outliner_instances(preview, models, gone)) {
        const auto oi = static_cast<std::size_t>(instance.mesh);
        const auto &object = preview.objects[oi];
        DrawContext ctx{
            &instance.model,
            {},
            0,
            static_cast<std::uint32_t>(oi) + 1,
            camera_visibility(preview.objects, oi) |
                (((~instance.ray_visibility) & kRayAll) << kTraceRayShift),
            object.flat_shading};
        ctx.normals = normal_matrix(*ctx.model);
        const auto last =
            static_cast<std::size_t>(object.first_draw) + object.draw_count;
        if (last > preview.draws.size())
            throw std::invalid_argument("trace object draw range is invalid");
        for (auto di = object.first_draw; di < last; ++di) {
            ctx.material = di;
            add_draw_triangles(preview, preview.draws[di], ctx, geometry,
                               shading, paint);
        }
    }
    scene.bvh = build_bvh(std::move(geometry), shading);
    scene.shading = std::move(shading);
    scene.paint = std::move(paint);
    // The relief layers painted corners name, packed once for every
    // renderer that reads the scene.
    if (!scene.paint.empty() && !preview.reliefs.empty()) {
        std::vector<const SurfaceRelief *> layers;
        layers.reserve(preview.reliefs.size());
        for (const auto &relief : preview.reliefs)
            layers.push_back(relief.field.get());
        scene.relief = ReliefSampler(pack_reliefs(layers));
    }
    for (const auto &s : scene.shading)
        scene.hidden_ray_flags |= s.visibility;
}

Light make_light(const PreviewLight &source, const Matrix &model) {
    Light light;
    light.type = source.type;
    light.radiance = source.color * source.intensity;
    light.position = transform_point(model, source.position);
    light.direction = normalize(transform_vector(model, source.direction));
    light.inner_cos = source.inner_cos;
    light.outer_cos = source.outer_cos;
    // Each emits the light's power in all, as Blender's do: a point or
    // spot's sphere I / (pi r^2) with I the power over 4 pi, a panel's
    // P / (pi A), and a sun's disc its irradiance over pi sin^2.
    switch (source.type) {
    case PreviewLightType::directional:
        if (source.angle > 0.F) {
            const float half = std::min(source.angle * 0.5F, 1.5F);
            light.cos_angle = std::cos(half);
            const float sin_half = std::sin(half);
            light.emitted =
                light.radiance * (1.F / (kPi * sin_half * sin_half));
        }
        break;
    case PreviewLightType::point:
    case PreviewLightType::spot:
        if (source.radius > 0.F) {
            light.radius = source.radius;
            light.emitted =
                light.radiance *
                (1.F / (4.F * kPi * kPi * source.radius * source.radius));
        }
        break;
    case PreviewLightType::area: {
        // The panel is sized in the light object's space. An axis along the
        // direction says nothing, and any across it will do.
        const Vec3 facing = normalize(source.direction);
        Vec3 local = source.axis - facing * dot(source.axis, facing);
        if (dot(local, local) < 1e-12F)
            local = Frame(facing).t;
        local = normalize(local);
        const Vec3 axis = transform_vector(model, local);
        const Vec3 across = transform_vector(model, cross(facing, local));
        light.half_u =
            normalize(axis) * (area_light_width(source) * 0.5F * length(axis));
        light.half_v = normalize(across) *
                       (area_light_height(source) * 0.5F * length(across));
        light.ellipse = source.shape == AreaShape::disk ||
                        source.shape == AreaShape::ellipse;
        light.area = 4.F * length(light.half_u) * length(light.half_v) *
                     (light.ellipse ? kPi * 0.25F : 1.F);
        light.emitted =
            light.radiance * (1.F / (kPi * std::max(light.area, 1e-12F)));
        break;
    }
    }
    return light;
}

// Lights map to light objects in scene order, as in the viewport. Legacy
// snapshots may carry lights with no object; those always shine.
void add_lights(const TraceSceneInput &input,
                const std::vector<std::uint8_t> &hidden, TraceScene &scene) {
    const auto &preview = *input.scene;
    std::size_t next = 0;
    for (std::size_t oi = 0;
         oi < preview.objects.size() && next < preview.lights.size(); ++oi) {
        if (preview.objects[oi].type != PreviewObjectType::light)
            continue;
        const auto &source = preview.lights[next++];
        if (hidden[oi] == 0)
            scene.lights.push_back(make_light(source, model_of(input, oi)));
    }
    // A collection instance's lights shine from the Empty's matrix.
    if (std::ranges::any_of(preview.objects, [](const PreviewObject &object) {
            return object.instance_of >= 0;
        })) {
        std::vector<std::array<float, 16>> models(preview.objects.size());
        std::vector<std::uint8_t> gone(hidden.size(), 0);
        for (std::size_t oi = 0; oi < models.size(); ++oi) {
            models[oi] = model_of(input, oi);
            gone[oi] =
                (oi < input.object_hidden.size() &&
                 input.object_hidden[oi] != 0) ||
                (preview.objects[oi].instance_of >= 0 && hidden[oi] != 0);
        }
        for (const auto &instance :
             outliner_instances(preview, models, gone)) {
            const auto light = preview_component_index(
                preview.objects, instance.mesh, PreviewObjectType::light);
            if (light >= 0 &&
                static_cast<std::size_t>(light) < preview.lights.size())
                scene.lights.push_back(
                    make_light(preview.lights[static_cast<std::size_t>(light)],
                               instance.model));
        }
    }
    for (; next < preview.lights.size(); ++next)
        scene.lights.push_back(make_light(preview.lights[next], kIdentity));
}

// With a shadow catcher in the scene, every other triangle hides from the
// rays that measure what lights a catcher without the other objects.
void mark_catchers(TraceScene &scene) {
    scene.has_catcher = std::any_of(
        scene.shading.begin(), scene.shading.end(), [](const auto &s) {
            return (s.visibility & kTraceShadowCatcher) != 0;
        });
    if (!scene.has_catcher)
        return;
    constexpr std::uint32_t hide = kRayCatcherShadow << kTraceRayShift;
    for (auto &s : scene.shading)
        if ((s.visibility & kTraceShadowCatcher) == 0)
            s.visibility |= hide;
    scene.hidden_ray_flags |= hide;
}

// A texture's mean linear colour, from at most about 65k of its texels: what
// an emissive map stands for when emitters are weighted by power.
Vec3 mean_linear(const Texture &t) {
    const std::size_t texels = std::size_t{t.width} * t.height;
    if (texels == 0)
        return {};
    const std::size_t stride = std::max<std::size_t>(texels / 65536, 1);
    Vec3 sum{};
    std::size_t n = 0;
    for (std::size_t i = 0; i < texels; i += stride, ++n)
        sum += Vec3{srgb_to_linear(t.rgba[i * 4] / 255.F),
                    srgb_to_linear(t.rgba[i * 4 + 1] / 255.F),
                    srgb_to_linear(t.rgba[i * 4 + 2] / 255.F)};
    return sum * (1.F / static_cast<float>(n));
}

// A painted strength map's mean strength: premultiplied, so an unpainted
// texel is the material's own `fallback`.
float mean_strength(const Texture &t, float fallback) {
    const std::size_t texels = std::size_t{t.width} * t.height;
    if (texels == 0)
        return fallback;
    const std::size_t stride = std::max<std::size_t>(texels / 65536, 1);
    float sum = 0.F;
    std::size_t n = 0;
    for (std::size_t i = 0; i < texels; i += stride, ++n)
        sum +=
            static_cast<float>(t.rgba[i * 4]) / 255.F *
                kTraceEmissionStrengthRange +
            fallback * (1.F - static_cast<float>(t.rgba[i * 4 + 3]) / 255.F);
    return sum / static_cast<float>(n);
}

// The emissive triangles next-event estimation draws from, weighted by power
// as Cycles weights its mesh lights. Left out, and so found only by the rays
// that meet them: triangles of an alpha material (a ray may pass through
// them) and of objects hidden from diffuse, glossy or transmission rays
// (which of those the next bounce is, the light sample cannot know).
// The faces light sampling aims at for Emission Sampling `mode`. Auto
// samples both when Cycles' estimate of the emission (its colour times
// strength, an emission map counting as 1) is brighter than 0.5, as
// Shader::estimate_emission decides, and neither otherwise.
std::uint8_t sampled_faces(const trace::Material &m) {
    switch (m.bsdf.emission_sampling) {
    case EmissionSampling::none:
        return 0;
    case EmissionSampling::front:
        return kEmitFront;
    case EmissionSampling::back:
        return kEmitBack;
    case EmissionSampling::both:
        return kEmitFront | kEmitBack;
    case EmissionSampling::automatic:
        break;
    }
    // A painted strength map reaches at most its range, or the material's
    // own strength where it is unpainted.
    const float estimate =
        (m.maps[5] >= 0 ? 1.F : max_component(m.bsdf.emission_color)) *
        (m.maps[kTraceEmissionStrength] >= 0
             ? std::max(kTraceEmissionStrengthRange, m.bsdf.emission_strength)
             : m.bsdf.emission_strength);
    return estimate > 0.5F ? kEmitFront | kEmitBack : 0;
}

void add_emitters(TraceScene &scene) {
    std::vector<float> material_power(scene.materials.size());
    std::vector<std::uint8_t> material_faces(scene.materials.size());
    for (std::size_t i = 0; i < scene.materials.size(); ++i) {
        const auto &m = scene.materials[i];
        if (m.bsdf.alpha_mode != AlphaMode::opaque || !m.surface)
            continue;
        material_faces[i] = sampled_faces(m);
        if (material_faces[i] == 0)
            continue;
        const Vec3 colour =
            m.maps[5] >= 0
                ? mean_linear(
                      scene.textures[static_cast<std::size_t>(m.maps[5])])
                : m.bsdf.emission_color;
        const float strength =
            m.maps[kTraceEmissionStrength] >= 0
                ? mean_strength(scene.textures[static_cast<std::size_t>(
                                    m.maps[kTraceEmissionStrength])],
                                m.bsdf.emission_strength)
                : m.bsdf.emission_strength;
        material_power[i] = std::max(luminance(colour) * strength, 0.F);
    }
    constexpr std::uint32_t kScattered =
        (kRayDiffuse | kRayGlossy | kRayTransmission) << kTraceRayShift;
    std::vector<float> weights;
    for (std::uint32_t i = 0; i < scene.shading.size(); ++i) {
        const auto &s = scene.shading[i];
        const float power = material_power[s.material];
        if (!(power > 0.F) ||
            (s.visibility & scene.hidden_ray_flags & kScattered) != 0)
            continue;
        const auto &g = scene.bvh.triangles[i];
        const float area = 0.5F * length(cross(g.e1, g.e2));
        if (!(area > 0.F) || !std::isfinite(power * area))
            continue;
        const std::uint8_t faces = material_faces[s.material];
        scene.emitters.push_back(i);
        scene.emitter_sides.push_back(faces);
        weights.push_back(power * area * (faces == 3 ? 2.F : 1.F));
    }
    double total = 0.0;
    for (const float w : weights)
        total += w;
    if (!(total > 0.0)) {
        scene.emitters.clear();
        scene.emitter_sides.clear();
        scene.light_tree = build_light_tree(scene, {});
        return;
    }
    scene.emitter_cdf.reserve(weights.size() + 1);
    scene.emitter_cdf.push_back(0.F);
    double running = 0.0;
    for (std::size_t k = 0; k < weights.size(); ++k) {
        running += weights[k];
        scene.emitter_cdf.push_back(static_cast<float>(running / total));
        scene.shading[scene.emitters[k]].light_pmf =
            static_cast<float>(weights[k] / total);
    }
    scene.emitter_cdf.back() = 1.F;
    scene.light_tree = build_light_tree(scene, weights);
}

void fit_bounds(TraceScene &scene) {
    Vec3 lo{1e30F, 1e30F, 1e30F}, hi{-1e30F, -1e30F, -1e30F};
    for (const auto &t : scene.bvh.triangles) {
        for (const Vec3 p : {t.v0, t.v0 + t.e1, t.v0 + t.e2}) {
            lo = min3(lo, p);
            hi = max3(hi, p);
        }
    }
    if (scene.bvh.triangles.empty())
        lo = hi = Vec3{};
    scene.lo = lo;
    scene.hi = hi;
    const float extent =
        max_component(hi - lo) + max_component(max3(-lo, hi)) * 0.01F;
    scene.epsilon = std::max(extent * 2e-5F, 1e-6F);
}

} // namespace

std::shared_ptr<const TraceScene>
build_trace_scene(const TraceSceneInput &input) {
    validate(input);
    auto scene = std::make_shared<TraceScene>();
    scene->crypto_objects.emplace_back();
    scene->crypto_materials.emplace_back();
    for (const auto &object : input.scene->objects)
        scene->crypto_objects.push_back(
            object.name.empty()
                ? "Object " + std::to_string(scene->crypto_objects.size())
                : object.name);
    for (const auto &material : input.scene->materials)
        scene->crypto_materials.push_back(
            material.name.empty()
                ? "Material " + std::to_string(scene->crypto_materials.size())
                : material.name);
    const auto hidden = hidden_objects(input);
    add_materials(input, *scene);
    add_geometry(input, hidden, *scene);
    add_lights(input, hidden, *scene);
    mark_catchers(*scene);
    add_emitters(*scene);
    scene->environment =
        build_environment_sampler(input.environment, input.ambient);
    if (!input.background.rgb.empty())
        scene->background =
            build_environment_sampler(input.background, input.ambient);
    fit_bounds(*scene);
    return scene;
}

TraceSceneStats trace_scene_stats(const TraceScene &scene) {
    return {static_cast<std::uint32_t>(scene.bvh.triangles.size()),
            static_cast<std::uint32_t>(scene.lights.size()),
            static_cast<std::uint32_t>(scene.textures.size()), scene.lo,
            scene.hi};
}

TraceCamera trace_camera_from_preview(const PreviewCamera &camera,
                                      const std::array<float, 16> *model,
                                      float unit_meters) {
    const Matrix &m = model != nullptr ? *model : kIdentity;
    TraceCamera out;
    out.position = transform_point(m, camera.position);
    out.forward = normalize(transform_vector(m, camera.direction));
    out.up = normalize(transform_vector(m, camera.up));
    out.vertical_fov = camera.vertical_fov;
    out.orthographic = camera.orthographic;
    out.orthographic_half_height = camera.orthographic_scale * 0.5F;
    if (camera.dof) {
        out.fstop = camera.fstop;
        out.focus_distance = camera.focus_distance;
        out.unit_meters = unit_meters;
        out.blades = camera.aperture_blades >= 3 ? camera.aperture_blades : 0;
        out.blade_rotation = camera.aperture_rotation;
        out.aperture_ratio = camera.aperture_ratio;
    }
    return out;
}

void focus_trace_camera(TraceCamera &camera, Vec3 target) {
    const float along =
        std::abs(dot(target - camera.position, normalize(camera.forward)));
    if (along > 1e-4F && std::isfinite(along))
        camera.focus_distance = along;
}

Vec3 preview_object_origin(const PreviewScene &scene, std::size_t object,
                           const std::array<float, 16> *model) {
    const auto &o = scene.objects.at(object);
    Vec3 at{o.rest[12], o.rest[13], o.rest[14]};
    // Made in the app, its geometry is baked and it pivots about its
    // bounds' centre, as the viewport moves it.
    if (o.rest == kIdentity) {
        Vec3 lo{1e30F, 1e30F, 1e30F}, hi{-1e30F, -1e30F, -1e30F};
        for (auto d = o.first_draw;
             d < o.first_draw + o.draw_count && d < scene.draws.size(); ++d) {
            const auto &draw = scene.draws[d];
            for (auto i = draw.first_index;
                 i < draw.first_index + draw.index_count &&
                 i < scene.indices.size();
                 ++i) {
                const auto v = scene.indices[i];
                if (v >= scene.vertices.size())
                    continue;
                lo = min3(lo, scene.vertices[v].position);
                hi = max3(hi, scene.vertices[v].position);
            }
        }
        if (lo.x <= hi.x)
            at = (lo + hi) * 0.5F;
    }
    return model != nullptr ? transform_point(*model, at) : at;
}

float trace_aperture_radius(const TraceCamera &camera, float aspect) {
    if (!(camera.fstop > 0.F) || !(camera.unit_meters > 0.F) ||
        !(aspect > 0.F))
        return 0.F;
    float metres = 1.F;
    if (!camera.orthographic) {
        // The frame's half extents at unit distance; the 18 mm half sensor
        // spans the longer one.
        const float half_h =
            std::tan(std::clamp(camera.vertical_fov, 1e-3F, 3.1F) * 0.5F);
        const float half = std::max(half_h, half_h * aspect);
        metres = 0.018F / half;
    }
    return metres / (2.F * camera.fstop) / camera.unit_meters;
}

TraceCamera frame_trace_camera(const TraceScene &scene, float aspect) {
    const Vec3 center = (scene.lo + scene.hi) * 0.5F;
    const float radius = std::max(length(scene.hi - scene.lo) * 0.5F, 1e-3F);
    TraceCamera camera;
    camera.vertical_fov = 0.7F;
    const float half = camera.vertical_fov * 0.5F;
    const float fit =
        std::min(half, std::atan(std::tan(half) * std::max(aspect, 0.1F)));
    const float distance = radius / std::sin(fit) * 1.05F;
    const Vec3 view = normalize(Vec3{0.55F, 0.45F, 0.7F});
    camera.position = center + view * distance;
    camera.forward = -view;
    camera.up = {0.F, 1.F, 0.F};
    return camera;
}

} // namespace dcc
