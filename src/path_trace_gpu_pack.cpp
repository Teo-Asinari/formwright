// Flattening a TraceScene into the word tables the GPU tracer reads.

#include "path_trace_internal.hpp"

#include "dcc/detail_maps.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>

namespace dcc::trace {
namespace {

constexpr std::uint32_t kNoMap = 0xFFFFFFFFU;

std::uint32_t bits(float value) { return std::bit_cast<std::uint32_t>(value); }

void push(std::vector<std::uint32_t> &out, Vec3 v, std::uint32_t w) {
    out.insert(out.end(), {bits(v.x), bits(v.y), bits(v.z), w});
}

// Each interior node carries both children's boxes, so visiting it is one
// read of four texels and two box tests, and a leaf child's triangles are
// tested from its parent without visiting it. A child's link is its node
// index when interior, its first triangle when a leaf (count > 0). Leaf
// entries are never visited and stay zero. A root that is itself a leaf
// fills both of entry 0's slots.
void pack_nodes(const Bvh &bvh, GpuScenePack &pack) {
    pack.nodes.assign(bvh.nodes.size() * 16, 0);
    const auto child = [&](std::size_t at, std::size_t slot, const BvhNode &c,
                           std::uint32_t index) {
        auto *w = &pack.nodes[at * 16 + slot * 8];
        const std::uint32_t link = c.count > 0 ? c.first : index;
        for (int k = 0; k < 3; ++k) {
            w[k] = bits((&c.lo.x)[k]);
            w[4 + k] = bits((&c.hi.x)[k]);
        }
        w[3] = link;
        w[7] = c.count;
    };
    if (bvh.nodes.empty())
        return;
    if (bvh.nodes.front().count > 0) {
        // Both slots: a slab test hits an inverted box as readily as a real
        // one, so there is no empty box to fill the second with. Its hits
        // repeat the first's and change nothing.
        child(0, 0, bvh.nodes.front(), 0);
        child(0, 1, bvh.nodes.front(), 0);
        return;
    }
    for (std::size_t i = 0; i < bvh.nodes.size(); ++i) {
        const auto &n = bvh.nodes[i];
        if (n.count > 0)
            continue;
        child(i, 0, bvh.nodes[n.first], n.first);
        child(i, 1, bvh.nodes[n.first + 1], n.first + 1);
    }
}

void pack_triangles(const TraceScene &scene, GpuScenePack &pack) {
    const auto &tris = scene.bvh.triangles;
    pack.triangles.reserve(tris.size() * 12);
    pack.shading.reserve(tris.size() * 20);
    for (std::size_t i = 0; i < tris.size(); ++i) {
        push(pack.triangles, tris[i].v0, 0);
        push(pack.triangles, tris[i].e1, 0);
        push(pack.triangles, tris[i].e2, 0);
        const auto &s = scene.shading[i];
        push(pack.shading, s.normal[0], s.material);
        push(pack.shading, s.normal[1], s.object);
        push(pack.shading, s.normal[2], scene.materials[s.material].index);
        pack.shading.insert(pack.shading.end(),
                            {bits(s.uv[0]), bits(s.uv[1]), bits(s.uv[2]),
                             bits(s.uv[3]), bits(s.uv[4]), bits(s.uv[5]),
                             s.visibility, bits(s.light_pmf)});
    }
    if (scene.paint.empty())
        return;
    pack.paint.reserve(4 + tris.size() + scene.paint.size() * kGpuPaintWords);
    pack.paint.push_back(static_cast<std::uint32_t>(tris.size()));
    pack.paint.push_back(0); // the detail maps' first word, set below
    pack.paint.push_back(0); // the relief table's first word, set below
    pack.paint.push_back(0); // and the relief tiles' first word
    for (std::size_t i = 0; i < tris.size(); ++i)
        pack.paint.push_back(scene.shading[i].paint == kNoPaint
                                 ? kNoMap
                                 : scene.shading[i].paint);
    bool detail = false;
    for (const auto &tri : scene.paint) {
        for (const auto &corner : tri.corners) {
            detail = detail || corner[kVertexDetailByte] != 0;
            for (std::size_t w = 0; w < corner.size() / 4; ++w) {
                std::uint32_t word = 0;
                std::memcpy(&word, corner.data() + w * 4, 4);
                pack.paint.push_back(word);
            }
        }
        for (const auto &set : {tri.local, tri.local_normal, tri.to_world})
            for (const auto &v : set)
                pack.paint.insert(pack.paint.end(),
                                  {bits(v.x), bits(v.y), bits(v.z)});
    }
    // Custom relief, after the corners: its table, then its tiles.
    if (!scene.relief.empty()) {
        const auto &relief = scene.relief.pack();
        pack.paint[2] = static_cast<std::uint32_t>(pack.paint.size());
        pack.paint.insert(pack.paint.end(), relief.table.begin(),
                          relief.table.end());
        pack.paint[3] = static_cast<std::uint32_t>(pack.paint.size());
        pack.paint.insert(pack.paint.end(), relief.tiles.begin(),
                          relief.tiles.end());
    }
    if (!detail)
        return;
    // The detail patterns, four height bytes a word, one after another.
    pack.paint[1] = static_cast<std::uint32_t>(pack.paint.size());
    for (std::uint8_t p = 1; p <= kDetailPatterns; ++p) {
        const auto h = detail_heights(p);
        for (std::size_t i = 0; i < h.size(); i += 4)
            pack.paint.push_back(static_cast<std::uint32_t>(h[i]) |
                                 static_cast<std::uint32_t>(h[i + 1]) << 8U |
                                 static_cast<std::uint32_t>(h[i + 2]) << 16U |
                                 static_cast<std::uint32_t>(h[i + 3]) << 24U);
    }
}

std::uint32_t map_word(std::int32_t map) {
    return map < 0 ? kNoMap : static_cast<std::uint32_t>(map);
}

void pack_materials(const TraceScene &scene, GpuScenePack &pack) {
    for (const auto &m : scene.materials) {
        push(pack.materials, m.base_color, bits(m.roughness));
        pack.materials.insert(pack.materials.end(),
                              {bits(m.metallic), bits(m.subsurface_radius.x),
                               bits(m.subsurface_radius.y),
                               bits(m.subsurface_radius.z)});
        for (std::size_t c = 0; c < 7; ++c)
            pack.materials.push_back(
                c < kTraceChannelCount ? map_word(m.maps[c]) : 0);
        pack.materials.push_back(bits(m.subsurface));
        const auto &b = m.bsdf;
        push(pack.materials, b.emission_color, bits(b.emission_strength));
        pack.materials.insert(
            pack.materials.end(),
            {bits(b.alpha), static_cast<std::uint32_t>(b.alpha_mode),
             bits(b.alpha_cutoff), bits(b.transmission), //
             bits(b.ior), bits(b.coat), bits(b.coat_roughness),
             bits(b.sheen), //
             bits(b.sheen_roughness), bits(b.sheen_tint.x),
             bits(b.sheen_tint.y), bits(b.sheen_tint.z), //
             bits(b.specular_level), bits(b.specular_tint.x),
             bits(b.specular_tint.y), bits(b.specular_tint.z)});
        push(pack.materials, m.sigma_s,
             (m.has_volume ? 1U : 0U) | (m.surface ? 2U : 0U));
        push(pack.materials, m.sigma_t, bits(m.anisotropy));
        push(pack.materials, m.volume_emission, 0);
        pack.materials.insert(pack.materials.end(),
                              {map_word(m.maps[kTraceEmissionStrength]),
                               map_word(m.maps[kTraceSubsurfaceRadius]),
                               map_word(m.maps[kTraceSubsurfaceScale]), 0U});
    }
}

// A texture at half size, each texel the mean of the 2x2 it replaces. The
// maps are sRGB, and averaging the stored values darkens fine contrast a
// little, which a texture cut down to fit the GPU can afford.
Texture halve(const Texture &t) {
    Texture out;
    out.width = std::max(t.width / 2, 1U);
    out.height = std::max(t.height / 2, 1U);
    out.rgba.resize(std::size_t{out.width} * out.height * 4);
    for (std::uint32_t y = 0; y < out.height; ++y)
        for (std::uint32_t x = 0; x < out.width; ++x) {
            const std::uint32_t x0 = std::min(x * 2, t.width - 1);
            const std::uint32_t x1 = std::min(x * 2 + 1, t.width - 1);
            const std::uint32_t y0 = std::min(y * 2, t.height - 1);
            const std::uint32_t y1 = std::min(y * 2 + 1, t.height - 1);
            for (std::size_t c = 0; c < 4; ++c) {
                const auto at = [&](std::uint32_t tx, std::uint32_t ty) {
                    return static_cast<std::uint32_t>(
                        t.rgba[(std::size_t{ty} * t.width + tx) * 4 + c]);
                };
                out.rgba[(std::size_t{y} * out.width + x) * 4 + c] =
                    static_cast<std::uint8_t>((at(x0, y0) + at(x1, y0) +
                                               at(x0, y1) + at(x1, y1) + 2) /
                                              4);
            }
        }
    return out;
}

// Textures past `max_texels` in all are halved, largest first, until they
// fit: a GPU's buffer textures have a size limit (2^27 texels is common) that
// a scene of 4K paint stacks passes.
void pack_textures(const TraceScene &scene, std::size_t max_texels,
                   GpuScenePack &pack) {
    const auto size = [](const Texture &t) {
        return std::size_t{t.width} * t.height;
    };
    std::vector<Texture> smaller(scene.textures.size());
    std::vector<const Texture *> use(scene.textures.size());
    std::size_t total = 0;
    for (std::size_t i = 0; i < use.size(); ++i) {
        use[i] = &scene.textures[i];
        total += size(*use[i]);
    }
    while (total > max_texels) {
        std::size_t largest = 0;
        for (std::size_t i = 1; i < use.size(); ++i)
            if (size(*use[i]) > size(*use[largest]))
                largest = i;
        if (use.empty() || size(*use[largest]) <= 1)
            break;
        total -= size(*use[largest]);
        smaller[largest] = halve(*use[largest]);
        use[largest] = &smaller[largest];
        total += size(*use[largest]);
        pack.textures_reduced = true;
    }
    pack.texels.reserve(total * 4);
    std::uint32_t offset = 0;
    for (const auto *t : use) {
        pack.texture_table.insert(pack.texture_table.end(),
                                  {offset, t->width, t->height, 0});
        pack.texels.insert(pack.texels.end(), t->rgba.begin(), t->rgba.end());
        offset += t->width * t->height;
    }
}

void pack_lights(const TraceScene &scene, GpuScenePack &pack) {
    for (const auto &l : scene.lights) {
        pack.lights.insert(pack.lights.end(),
                           {static_cast<std::uint32_t>(l.type),
                            bits(l.inner_cos), bits(l.outer_cos),
                            l.ellipse ? 1U : 0U});
        push(pack.lights, l.radiance, bits(l.radius));
        push(pack.lights, l.position, bits(l.cos_angle));
        push(pack.lights, l.direction, bits(l.area));
        const auto i = static_cast<std::size_t>(&l - scene.lights.data());
        push(pack.lights, l.half_u,
             i < scene.light_tree.light_leaf.size()
                 ? scene.light_tree.light_leaf[i]
                 : kNoLeaf);
        push(pack.lights, l.half_v, 0);
        push(pack.lights, l.emitted, 0);
    }
    pack.light_count = static_cast<std::uint32_t>(scene.lights.size());
    // The emissive distribution after the lights: cdf, triangle, its leaf.
    const auto &tree = scene.light_tree;
    for (std::size_t k = 0; k < scene.emitter_cdf.size(); ++k) {
        const bool entry = k < scene.emitters.size();
        pack.lights.insert(
            pack.lights.end(),
            {bits(scene.emitter_cdf[k]), entry ? scene.emitters[k] : 0U,
             entry && k < tree.emitter_leaf.size() ? tree.emitter_leaf[k]
                                                   : kNoLeaf,
             entry ? scene.emitter_sides[k] : 0U});
    }
    pack.emitter_count = static_cast<std::uint32_t>(scene.emitters.size());
    // Then the light tree, four texels a node: lo energy, hi child, axis
    // theta_o, theta_e parent kind index (kind 0 interior, 1 a scene light,
    // 2 an emitter; index the light or the emitters entry).
    pack.tree_base = static_cast<std::uint32_t>(pack.lights.size() / 4);
    for (const auto &n : tree.nodes) {
        push(pack.lights, n.lo, bits(n.energy));
        push(pack.lights, n.hi, n.child);
        push(pack.lights, n.cone.axis, bits(n.cone.theta_o));
        const LightTreeEntry e =
            n.leaf ? tree.entries[n.child] : LightTreeEntry{};
        pack.lights.insert(pack.lights.end(),
                           {bits(n.cone.theta_e), n.parent,
                            n.leaf ? (e.triangle ? 2U : 1U) : 0U, e.index});
    }
    pack.tree_nodes = static_cast<std::uint32_t>(tree.nodes.size());
}

void pack_environment(const EnvironmentSampler &env,
                      const EnvironmentSampler &background,
                      GpuScenePack &pack) {
    pack.env_width = env.width;
    pack.env_height = env.height;
    pack.env_total = env.total;
    const auto texels = env.rgb.size() / 3;
    pack.environment.reserve(texels * 4);
    for (std::size_t i = 0; i < texels; ++i)
        pack.environment.insert(pack.environment.end(),
                                {bits(env.rgb[i * 3]),
                                 bits(env.rgb[i * 3 + 1]),
                                 bits(env.rgb[i * 3 + 2]), 0});
    // The background after, the same size: camera rays read it there.
    pack.env_background = background.width == env.width &&
                          background.height == env.height &&
                          background.rgb.size() == env.rgb.size();
    if (pack.env_background)
        for (std::size_t i = 0; i < texels; ++i)
            pack.environment.insert(pack.environment.end(),
                                    {bits(background.rgb[i * 3]),
                                     bits(background.rgb[i * 3 + 1]),
                                     bits(background.rgb[i * 3 + 2]), 0});
    for (const float v : env.marginal_cdf)
        pack.marginal_cdf.push_back(bits(v));
    for (const float v : env.row_cdf)
        pack.row_cdf.push_back(bits(v));
}

} // namespace

GpuScenePack pack_gpu_scene(const TraceScene &scene, std::size_t max_texels) {
    GpuScenePack pack;
    pack_nodes(scene.bvh, pack);
    pack_triangles(scene, pack);
    pack_materials(scene, pack);
    pack_textures(scene, max_texels, pack);
    pack_lights(scene, pack);
    pack_environment(scene.environment, scene.background, pack);
    pack.epsilon = scene.epsilon;
    pack.has_alpha = scene.has_alpha;
    pack.has_volume = scene.has_volume;
    return pack;
}

} // namespace dcc::trace
