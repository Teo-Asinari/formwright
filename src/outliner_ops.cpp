#include "dcc/outliner_ops.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <limits>

namespace dcc {

std::string outliner_unique_name(const std::string &wanted,
                                 std::span<const std::string> taken) {
    const auto used = [&taken](const std::string &name) {
        return std::ranges::find(taken, name) != taken.end();
    };
    if (!used(wanted))
        return wanted;
    // ".001" on the end is a number to count on from, not part of the name.
    std::string stem = wanted;
    const auto dot = wanted.rfind('.');
    if (dot != std::string::npos && dot > 0 && wanted.size() - dot == 4 &&
        std::all_of(wanted.begin() + static_cast<std::ptrdiff_t>(dot) + 1,
                    wanted.end(), [](char c) { return c >= '0' && c <= '9'; }))
        stem = wanted.substr(0, dot);
    for (int n = 1;; ++n) {
        char suffix[16];
        std::snprintf(suffix, sizeof suffix, ".%03d", n);
        auto candidate = stem + suffix;
        if (!used(candidate))
            return candidate;
    }
}

std::vector<int> outliner_subtree(const PreviewScene &scene, int object) {
    std::vector<int> out;
    if (object < 0 || object >= static_cast<int>(scene.objects.size()))
        return out;
    const auto tree = preview_outliner(scene);
    std::vector<int> stack{object};
    while (!stack.empty() && out.size() <= scene.objects.size()) {
        const int at = stack.back();
        stack.pop_back();
        out.push_back(at);
        const auto &children = tree.children[static_cast<std::size_t>(at)];
        stack.insert(stack.end(), children.rbegin(), children.rend());
    }
    return out;
}

std::set<int> outliner_hierarchy(const PreviewScene &scene,
                                 const std::set<int> &selected) {
    std::set<int> out;
    for (const int object : selected) {
        const auto subtree = outliner_subtree(scene, object);
        out.insert(subtree.begin(), subtree.end());
    }
    return out;
}

std::vector<int> outliner_transform_targets(const PreviewScene &scene,
                                            const std::set<int> &selected,
                                            std::span<const char> deleted) {
    const auto count = static_cast<int>(scene.objects.size());
    const auto gone = [&](int i) {
        return i < 0 || i >= count ||
               (static_cast<std::size_t>(i) < deleted.size() &&
                deleted[static_cast<std::size_t>(i)]);
    };
    std::set<int> picked;
    std::vector<int> pending;
    for (int i : selected) {
        if (gone(i))
            continue;
        picked.insert(i);
        if (scene.objects[static_cast<std::size_t>(i)].kind ==
            PreviewNodeKind::collection)
            pending.push_back(i);
    }
    // Build membership once: expanding a large collection must not scan the
    // whole scene again for each descendant.
    std::vector<std::vector<int>> members(scene.objects.size());
    for (int i = 0; i < count; ++i) {
        if (gone(i))
            continue;
        const auto &node = scene.objects[static_cast<std::size_t>(i)];
        if (!gone(node.parent))
            members[static_cast<std::size_t>(node.parent)].push_back(i);
        for (const int holder : node.collections)
            if (!gone(holder) &&
                scene.objects[static_cast<std::size_t>(holder)].kind ==
                    PreviewNodeKind::collection)
                members[static_cast<std::size_t>(holder)].push_back(i);
    }
    std::set<int> expanded;
    while (!pending.empty()) {
        const int parent = pending.back();
        pending.pop_back();
        if (!expanded.insert(parent).second)
            continue;
        for (const int i : members[static_cast<std::size_t>(parent)]) {
            picked.insert(i);
            pending.push_back(i);
        }
    }
    const auto movable = [&](int i) {
        return !gone(i) &&
               scene.objects[static_cast<std::size_t>(i)].kind !=
                   PreviewNodeKind::collection &&
               !scene.objects[static_cast<std::size_t>(i)].hide_select;
    };
    std::vector<int> roots;
    for (int i : picked) {
        if (!movable(i))
            continue;
        bool carried = false;
        int parent = scene.objects[static_cast<std::size_t>(i)].parent;
        for (int guard = 0; parent >= 0 && parent < count && guard < count;
             ++guard) {
            if (parent != i && picked.contains(parent) && movable(parent)) {
                carried = true;
                break;
            }
            parent = scene.objects[static_cast<std::size_t>(parent)].parent;
        }
        if (!carried)
            roots.push_back(i);
    }
    return roots;
}

void outliner_isolate(PreviewScene &scene, int object, bool render,
                      std::span<const char> deleted) {
    const auto count = static_cast<int>(scene.objects.size());
    if (object < 0 || object >= count)
        return;
    const auto subtree = outliner_subtree(scene, object);
    std::vector<char> keep(scene.objects.size(), 0);
    for (const int kept : subtree)
        keep[static_cast<std::size_t>(kept)] = 1;
    int guard = 0;
    for (int up = scene.objects[static_cast<std::size_t>(object)].parent;
         up >= 0 && up < count && guard < count;
         up = scene.objects[static_cast<std::size_t>(up)].parent, ++guard)
        keep[static_cast<std::size_t>(up)] = 1;
    const auto flag = [render](PreviewObject &node) -> bool & {
        return render ? node.hide_render : node.hide_viewport;
    };
    const auto gone = [&deleted](std::size_t i) {
        return i < deleted.size() && deleted[i] != 0;
    };
    bool isolated = true;
    for (std::size_t i = 0; i < scene.objects.size(); ++i)
        if (!gone(i) && flag(scene.objects[i]) != (keep[i] == 0))
            isolated = false;
    for (std::size_t i = 0; i < scene.objects.size(); ++i)
        if (!gone(i))
            flag(scene.objects[i]) = !isolated && keep[i] == 0;
}

OutlinerView outliner_view(const PreviewScene &scene,
                           const OutlinerViewOptions &options) {
    const auto tree = preview_outliner(scene);
    OutlinerView view;
    view.children.assign(scene.objects.size(), {});
    view.depth.assign(scene.objects.size(), 0);
    const auto shown = [&](int object) {
        const auto &node = scene.objects[static_cast<std::size_t>(object)];
        if (node.kind == PreviewNodeKind::collection)
            return true;
        switch (node.type) {
        case PreviewObjectType::mesh:
            return options.meshes;
        case PreviewObjectType::light:
            return options.lights;
        case PreviewObjectType::camera:
            return options.cameras;
        default:
            return options.others;
        }
    };
    const auto is_collection = [&](int object) {
        return scene.objects[static_cast<std::size_t>(object)].kind ==
               PreviewNodeKind::collection;
    };
    // `into` is the list the children of `from` land in.
    const auto gather = [&](const auto &self, const std::vector<int> &from,
                            std::vector<int> &into, int depth) -> void {
        for (const int child : from) {
            const auto index = static_cast<std::size_t>(child);
            if (!shown(child)) {
                self(self, tree.children[index], into, depth);
                continue;
            }
            into.push_back(child);
            view.depth[index] = depth;
            if (is_collection(child) || options.object_children)
                self(self, tree.children[index], view.children[index],
                     depth + 1);
            else
                self(self, tree.children[index], into, depth);
        }
    };
    gather(gather, tree.roots, view.roots, 0);
    // A linked object has a row in each collection it is linked into.
    for (int i = 0; i < static_cast<int>(scene.objects.size()); ++i)
        if (shown(i))
            for (const auto link :
                 scene.objects[static_cast<std::size_t>(i)].collections) {
                auto &list = view.children[static_cast<std::size_t>(link)];
                if (std::ranges::find(list, i) == list.end())
                    list.push_back(i);
            }
    if (options.sort_alphabetically) {
        const auto lower = [](std::string text) {
            std::ranges::transform(text, text.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return text;
        };
        const auto sort_list = [&](std::vector<int> &list) {
            const auto objects =
                std::ranges::stable_partition(list, is_collection).begin();
            std::stable_sort(objects, list.end(), [&](int a, int b) {
                return lower(scene.objects[static_cast<std::size_t>(a)].name) <
                       lower(scene.objects[static_cast<std::size_t>(b)].name);
            });
        };
        sort_list(view.roots);
        for (auto &list : view.children)
            sort_list(list);
    }
    return view;
}

std::vector<int> outliner_holders(const PreviewScene &scene, int object) {
    std::vector<int> out;
    const auto count = static_cast<int>(scene.objects.size());
    if (object < 0 || object >= count)
        return out;
    int guard = 0;
    for (int up = scene.objects[static_cast<std::size_t>(object)].parent;
         up >= 0 && up < count && guard <= count;
         up = scene.objects[static_cast<std::size_t>(up)].parent, ++guard)
        if (scene.objects[static_cast<std::size_t>(up)].kind ==
            PreviewNodeKind::collection) {
            out.push_back(up);
            break;
        }
    for (const auto link :
         scene.objects[static_cast<std::size_t>(object)].collections)
        if (std::ranges::find(out, link) == out.end())
            out.push_back(link);
    return out;
}

bool outliner_link(PreviewScene &scene, int object, int collection) {
    const auto count = static_cast<int>(scene.objects.size());
    if (object < 0 || object >= count || collection < 0 || collection >= count)
        return false;
    if (scene.objects[static_cast<std::size_t>(collection)].kind !=
            PreviewNodeKind::collection ||
        scene.objects[static_cast<std::size_t>(object)].kind ==
            PreviewNodeKind::collection)
        return false;
    const auto under = outliner_subtree(scene, object);
    if (std::ranges::find(under, collection) != under.end())
        return false;
    const auto holders = outliner_holders(scene, object);
    if (std::ranges::find(holders, collection) != holders.end())
        return false;
    scene.objects[static_cast<std::size_t>(object)].collections.push_back(
        collection);
    return true;
}

bool outliner_unlink(PreviewScene &scene, int object, int collection) {
    const auto count = static_cast<int>(scene.objects.size());
    if (object < 0 || object >= count)
        return false;
    auto &node = scene.objects[static_cast<std::size_t>(object)];
    if (std::erase(node.collections, collection) != 0)
        return true;
    const auto holders = outliner_holders(scene, object);
    if (holders.empty() || holders.front() != collection)
        return false;
    // Only a collection it sits directly in can give it up: under an object it
    // follows its parent.
    if (node.parent != collection)
        return false;
    if (!node.collections.empty()) {
        node.parent = node.collections.front();
        node.collections.erase(node.collections.begin());
    } else {
        node.parent = -1;
    }
    return true;
}

namespace {
std::array<float, 16> multiply(const std::array<float, 16> &a,
                               const std::array<float, 16> &b) {
    std::array<float, 16> out{};
    for (std::size_t c = 0; c < 4; ++c)
        for (std::size_t r = 0; r < 4; ++r)
            for (std::size_t k = 0; k < 4; ++k)
                out[c * 4 + r] += a[k * 4 + r] * b[c * 4 + k];
    return out;
}
} // namespace

std::vector<OutlinerInstance>
outliner_instances(const PreviewScene &scene,
                   std::span<const std::array<float, 16>> models,
                   std::span<const std::uint8_t> skip) {
    std::vector<OutlinerInstance> out;
    const auto count = static_cast<int>(scene.objects.size());
    const auto usable = [&](int i) {
        return i >= 0 && i < count &&
               (static_cast<std::size_t>(i) >= skip.size() ||
                skip[static_cast<std::size_t>(i)] == 0);
    };
    const auto model_of = [&](int i) {
        return static_cast<std::size_t>(i) < models.size()
                   ? models[static_cast<std::size_t>(i)]
                   : std::array<float, 16>{1, 0, 0, 0, 0, 1, 0, 0,
                                           0, 0, 1, 0, 0, 0, 0, 1};
    };
    const auto inherited_rays = [&](int object) {
        auto rays = kRayAll;
        for (int guard = 0; object >= 0 && object < count && guard <= count;
             ++guard) {
            rays &=
                scene.objects[static_cast<std::size_t>(object)].ray_visibility;
            object = scene.objects[static_cast<std::size_t>(object)].parent;
        }
        return rays;
    };
    const auto tree = preview_outliner(scene);
    constexpr int kMaxNesting = 8;
    // What `collection` shows, under `outer`; `open` is the way here.
    const auto show = [&](const auto &self, int collection,
                          const std::array<float, 16> &outer,
                          std::vector<int> &open, std::uint32_t rays) -> void {
        if (!usable(collection) ||
            static_cast<int>(open.size()) >= kMaxNesting ||
            std::ranges::find(open, collection) != open.end())
            return;
        open.push_back(collection);
        std::vector<int> members = outliner_subtree(scene, collection);
        for (int i = 0; i < count; ++i)
            if (std::ranges::find(
                    scene.objects[static_cast<std::size_t>(i)].collections,
                    collection) !=
                scene.objects[static_cast<std::size_t>(i)].collections.end()) {
                const auto linked = outliner_subtree(scene, i);
                members.insert(members.end(), linked.begin(), linked.end());
            }
        for (const int member : members) {
            if (!usable(member))
                continue;
            const auto &node = scene.objects[static_cast<std::size_t>(member)];
            if (node.instance_of >= 0)
                self(self, node.instance_of, multiply(outer, model_of(member)),
                     open, rays & inherited_rays(member));
            else if ((node.type == PreviewObjectType::mesh ||
                      node.type == PreviewObjectType::light) &&
                     node.kind == PreviewNodeKind::object)
                out.push_back({member, multiply(outer, model_of(member)),
                               rays & inherited_rays(member)});
        }
        open.pop_back();
    };
    for (int i = 0; i < count; ++i) {
        const auto &node = scene.objects[static_cast<std::size_t>(i)];
        if (node.instance_of < 0 || !usable(i))
            continue;
        std::vector<int> open;
        show(show, node.instance_of, model_of(i), open, inherited_rays(i));
    }
    return out;
}

void outliner_realize_instances(PreviewScene &scene,
                                std::vector<std::array<float, 16>> &models,
                                std::span<const std::uint8_t> skip) {
    const auto shown = outliner_instances(scene, models, skip);
    std::vector<std::string> taken;
    for (const auto &node : scene.objects)
        taken.push_back(node.name);
    for (const auto &instance : shown) {
        const auto source =
            scene.objects[static_cast<std::size_t>(instance.mesh)];
        if (source.type == PreviewObjectType::light) {
            const auto light = preview_component_index(
                scene.objects, instance.mesh, PreviewObjectType::light);
            if (light < 0 ||
                static_cast<std::size_t>(light) >= scene.lights.size())
                continue;
            const auto record = scene.lights[static_cast<std::size_t>(light)];
            PreviewObject lamp = source;
            lamp.ray_visibility &= instance.ray_visibility;
            lamp.parent = -1;
            lamp.collections.clear();
            lamp.persistent_id = 0;
            lamp.name = outliner_unique_name(source.name, taken);
            taken.push_back(lamp.name);
            scene.objects.push_back(std::move(lamp));
            scene.lights.push_back(record);
            models.push_back(instance.model);
            continue;
        }
        if (source.type != PreviewObjectType::mesh)
            continue;
        PreviewObject copy = source;
        copy.parent = -1;
        copy.collections.clear();
        copy.persistent_id = 0;
        copy.instance_of = -1;
        copy.name = outliner_unique_name(source.name, taken);
        taken.push_back(copy.name);
        copy.first_draw = static_cast<std::uint32_t>(scene.draws.size());
        const auto last = std::min<std::size_t>(
            std::size_t{source.first_draw} + source.draw_count,
            scene.draws.size());
        for (std::size_t d = source.first_draw; d < last; ++d) {
            auto draw = scene.draws[d];
            const auto vertex_base =
                static_cast<std::uint32_t>(scene.vertices.size());
            const auto start = draw.first_index;
            std::uint32_t low = std::numeric_limits<std::uint32_t>::max(),
                          high = 0;
            for (std::uint32_t i = 0; i < draw.index_count; ++i) {
                low = std::min(low, scene.indices[start + i]);
                high = std::max(high, scene.indices[start + i]);
            }
            if (draw.index_count == 0)
                low = 0;
            for (std::uint32_t v = low; draw.index_count != 0 && v <= high;
                 ++v) {
                const auto vertex = scene.vertices[v];
                scene.vertices.push_back(vertex);
            }
            draw.first_index =
                static_cast<std::uint32_t>(scene.indices.size());
            for (std::uint32_t i = 0; i < draw.index_count; ++i) {
                const auto index = scene.indices[start + i];
                scene.indices.push_back(index - low + vertex_base);
            }
            scene.draws.push_back(std::move(draw));
        }
        copy.ray_visibility &= instance.ray_visibility;
        scene.objects.push_back(std::move(copy));
        models.push_back(instance.model);
    }
}

std::optional<OutlinerHit>
outliner_ray_hit(const PreviewScene &scene,
                 std::span<const std::array<float, 16>> models, Vec3 origin,
                 Vec3 direction, std::span<const std::uint8_t> skip) {
    int best = -1;
    Vec3 best_e1{}, best_e2{};
    float nearest = std::numeric_limits<float>::max();
    const auto sub = [](Vec3 a, Vec3 b) {
        return Vec3{a.x - b.x, a.y - b.y, a.z - b.z};
    };
    const auto cross = [](Vec3 a, Vec3 b) {
        return Vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
                    a.x * b.y - a.y * b.x};
    };
    const auto dot = [](Vec3 a, Vec3 b) {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    };
    for (std::size_t o = 0; o < scene.objects.size(); ++o) {
        const auto &node = scene.objects[o];
        if ((o < skip.size() && skip[o] != 0) ||
            node.type != PreviewObjectType::mesh ||
            node.kind != PreviewNodeKind::object)
            continue;
        const std::array<float, 16> identity{1, 0, 0, 0, 0, 1, 0, 0,
                                             0, 0, 1, 0, 0, 0, 0, 1};
        const auto &m = o < models.size() ? models[o] : identity;
        const auto place = [&m](Vec3 p) {
            return Vec3{m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12],
                        m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
                        m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]};
        };
        const auto last = std::min<std::size_t>(std::size_t{node.first_draw} +
                                                    node.draw_count,
                                                scene.draws.size());
        for (std::size_t d = node.first_draw; d < last; ++d) {
            const auto &draw = scene.draws[d];
            const auto end = std::min<std::size_t>(
                std::size_t{draw.first_index} + draw.index_count,
                scene.indices.size());
            for (std::size_t i = draw.first_index; i + 2 < end; i += 3) {
                const auto a =
                    place(scene.vertices[scene.indices[i]].position);
                const auto e1 = sub(
                    place(scene.vertices[scene.indices[i + 1]].position), a);
                const auto e2 = sub(
                    place(scene.vertices[scene.indices[i + 2]].position), a);
                const auto p = cross(direction, e2);
                const float det = dot(e1, p);
                if (std::abs(det) < 1e-12F)
                    continue;
                const float inv = 1.F / det;
                const auto s = sub(origin, a);
                const float u = dot(s, p) * inv;
                if (u < 0.F || u > 1.F)
                    continue;
                const auto q = cross(s, e1);
                const float v = dot(direction, q) * inv;
                if (v < 0.F || u + v > 1.F)
                    continue;
                const float t = dot(e2, q) * inv;
                if (t > 0.F && t < nearest) {
                    nearest = t;
                    best = static_cast<int>(o);
                    best_e1 = e1;
                    best_e2 = e2;
                }
            }
        }
    }
    if (best < 0)
        return std::nullopt;
    OutlinerHit hit;
    hit.object = best;
    hit.distance = nearest;
    hit.point = {origin.x + direction.x * nearest,
                 origin.y + direction.y * nearest,
                 origin.z + direction.z * nearest};
    auto n = cross(best_e1, best_e2);
    const float length = std::sqrt(dot(n, n));
    if (length > 0.F) {
        n = {n.x / length, n.y / length, n.z / length};
        if (dot(n, direction) > 0.F)
            n = {-n.x, -n.y, -n.z};
        hit.normal = n;
    }
    return hit;
}

int outliner_pick(const PreviewScene &scene,
                  std::span<const std::array<float, 16>> models, Vec3 origin,
                  Vec3 direction, std::span<const std::uint8_t> skip) {
    const auto hit = outliner_ray_hit(scene, models, origin, direction, skip);
    return hit ? hit->object : -1;
}

bool outliner_inherits(const PreviewScene &scene, int object,
                       bool PreviewObject::*flag) {
    const auto count = static_cast<int>(scene.objects.size());
    int guard = 0;
    for (int walk = object; walk >= 0 && walk < count && guard <= count;
         walk = scene.objects[static_cast<std::size_t>(walk)].parent, ++guard)
        if (scene.objects[static_cast<std::size_t>(walk)].*flag)
            return true;
    return false;
}

OutlinerOrphans outliner_orphans(const PreviewScene &scene,
                                 const std::set<int> &in_use) {
    OutlinerOrphans out;
    std::vector<char> used(scene.textures.size(), 0);
    const auto mark = [&used](const auto &maps) {
        for (const auto map : maps)
            if (map >= 0 && static_cast<std::size_t>(map) < used.size())
                used[static_cast<std::size_t>(map)] = 1;
    };
    for (const auto &draw : scene.draws)
        mark(draw.textures);
    for (std::size_t m = 0; m < scene.materials.size(); ++m) {
        if (scene.materials[m].name.empty())
            continue;
        if (material_users(scene, static_cast<std::int32_t>(m)) == 0)
            out.materials.push_back(static_cast<int>(m));
        else
            mark(scene.materials[m].textures);
    }
    for (const int texture : in_use)
        if (texture >= 0 && static_cast<std::size_t>(texture) < used.size())
            used[static_cast<std::size_t>(texture)] = 1;
    for (std::size_t t = 0; t < scene.textures.size(); ++t)
        if (used[t] == 0 && scene.textures[t].width != 0)
            out.textures.push_back(static_cast<int>(t));
    return out;
}

OutlinerPurged outliner_purge(PreviewScene &scene,
                              const OutlinerOrphans &orphans) {
    OutlinerPurged purged;
    for (const int m : orphans.materials) {
        auto &material = scene.materials[static_cast<std::size_t>(m)];
        purged.materials.emplace_back(m, std::move(material));
        material = {};
    }
    for (const int t : orphans.textures) {
        auto &texture = scene.textures[static_cast<std::size_t>(t)];
        purged.textures.emplace_back(t, std::move(texture));
        texture = {};
    }
    return purged;
}

void outliner_restore(PreviewScene &scene, OutlinerPurged purged) {
    for (auto &[m, material] : purged.materials)
        scene.materials[static_cast<std::size_t>(m)] = std::move(material);
    for (auto &[t, texture] : purged.textures)
        scene.textures[static_cast<std::size_t>(t)] = std::move(texture);
}

std::vector<OutlinerDataRow>
outliner_data_rows(const PreviewScene &scene, std::span<const char> deleted,
                   OutlinerDataMode mode, const std::set<std::string> &open,
                   const std::set<int> &in_use) {
    std::vector<OutlinerDataRow> rows;
    const auto alive = [&deleted](std::size_t i) {
        return i >= deleted.size() || deleted[i] == 0;
    };
    const auto folder = [&](const std::string &key, const std::string &label,
                            std::size_t count, int depth = 0) {
        rows.push_back({key, label, std::to_string(count), depth, true});
        return open.contains(key);
    };
    const auto objects_where = [&](auto &&want) {
        std::vector<int> list;
        for (std::size_t i = 0; i < scene.objects.size(); ++i)
            if (alive(i) && want(scene.objects[i]))
                list.push_back(static_cast<int>(i));
        return list;
    };
    const auto add_objects = [&](const std::string &key, const char *label,
                                 auto &&want, int depth = 0) {
        const auto list = objects_where(want);
        if (folder(key, label, list.size(), depth))
            for (const int i : list) {
                OutlinerDataRow row;
                row.key = key + "/" + std::to_string(i);
                row.label = scene.objects[static_cast<std::size_t>(i)].name;
                row.depth = depth + 1;
                row.object = i;
                rows.push_back(std::move(row));
            }
    };
    const auto is_type = [](PreviewObjectType type) {
        return [type](const PreviewObject &o) {
            return o.kind == PreviewNodeKind::object && o.type == type;
        };
    };
    const auto is_collection = [](const PreviewObject &o) {
        return o.kind == PreviewNodeKind::collection;
    };
    const auto material_row = [&](int m, int depth, const std::string &key) {
        const auto &material = scene.materials[static_cast<std::size_t>(m)];
        OutlinerDataRow row;
        row.key = key + "/" + std::to_string(m);
        row.label = material.name;
        row.detail = std::to_string(material_users(scene, m)) + " users";
        row.depth = depth;
        row.material = m;
        rows.push_back(std::move(row));
    };
    const auto texture_row = [&](int t, int depth, const std::string &key) {
        const auto &texture = scene.textures[static_cast<std::size_t>(t)];
        OutlinerDataRow row;
        row.key = key + "/" + std::to_string(t);
        row.label = "Texture " + std::to_string(t);
        row.detail = std::to_string(texture.width) + "x" +
                     std::to_string(texture.height);
        row.depth = depth;
        row.texture = t;
        rows.push_back(std::move(row));
    };
    if (mode == OutlinerDataMode::scenes) {
        // Formwright has the one scene.
        if (!folder("scene", "Scene", 1))
            return rows;
        rows.push_back({"scene/view_layer", "View Layer", {}, 1, false});
        rows.push_back({"scene/world", "World", {}, 1, false});
        add_objects("scene/collections", "Collections", is_collection, 1);
        add_objects(
            "scene/objects", "Objects",
            [](const PreviewObject &o) {
                return o.kind == PreviewNodeKind::object;
            },
            1);
    } else if (mode == OutlinerDataMode::blender_file) {
        add_objects("file/cameras", "Cameras",
                    is_type(PreviewObjectType::camera));
        add_objects("file/collections", "Collections", is_collection);
        add_objects("file/empties", "Empties",
                    is_type(PreviewObjectType::empty));
        add_objects("file/lights", "Lights",
                    is_type(PreviewObjectType::light));
        std::vector<int> named;
        for (std::size_t m = 0; m < scene.materials.size(); ++m)
            if (!scene.materials[m].name.empty())
                named.push_back(static_cast<int>(m));
        if (folder("file/materials", "Materials", named.size()))
            for (const int m : named)
                material_row(m, 1, "file/materials");
        add_objects("file/meshes", "Meshes", is_type(PreviewObjectType::mesh));
        std::vector<int> sized;
        for (std::size_t t = 0; t < scene.textures.size(); ++t)
            if (scene.textures[t].width != 0)
                sized.push_back(static_cast<int>(t));
        if (folder("file/textures", "Textures", sized.size()))
            for (const int t : sized)
                texture_row(t, 1, "file/textures");
    } else {
        const auto orphans = outliner_orphans(scene, in_use);
        for (const int m : orphans.materials)
            material_row(m, 0, "orphan/materials");
        for (const int t : orphans.textures)
            texture_row(t, 0, "orphan/textures");
    }
    return rows;
}

std::optional<Transform> outliner_decompose(const std::array<float, 16> &m,
                                            Vec3 pivot) {
    const auto dot = [](const float *a, const float *b) {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    const float *x = &m[0], *y = &m[4], *z = &m[8];
    float sx = std::sqrt(dot(x, x));
    const float sy = std::sqrt(dot(y, y)), sz = std::sqrt(dot(z, z));
    if (sx < 1e-9F || sy < 1e-9F || sz < 1e-9F)
        return std::nullopt;
    constexpr float kSquare = 1e-3F;
    if (std::abs(dot(x, y)) > kSquare * sx * sy ||
        std::abs(dot(x, z)) > kSquare * sx * sz ||
        std::abs(dot(y, z)) > kSquare * sy * sz)
        return std::nullopt;
    // A mirror goes on X, the one axis this can choose.
    const float cross_z[3]{x[1] * y[2] - x[2] * y[1],
                           x[2] * y[0] - x[0] * y[2],
                           x[0] * y[1] - x[1] * y[0]};
    if (dot(cross_z, z) < 0.F)
        sx = -sx;
    const float r00 = x[0] / sx, r10 = x[1] / sx, r20 = x[2] / sx;
    const float r21 = y[2] / sy, r22 = z[2] / sz;
    const float r01 = y[0] / sy, r11 = y[1] / sy;
    Transform out;
    out.scale = {sx, sy, sz};
    const float cos_y = std::sqrt(r00 * r00 + r10 * r10);
    out.rotation.y = std::atan2(-r20, cos_y);
    if (cos_y > 1e-5F) {
        out.rotation.x = std::atan2(r21, r22);
        out.rotation.z = std::atan2(r10, r00);
    } else {
        // Straight up or down: X and Z are one turn, and X takes it.
        out.rotation.x = std::atan2(-r01 * -r20, r11);
        out.rotation.z = 0.F;
    }
    // m[12] = pivot - L * pivot + translation.
    out.translation = {
        m[12] - pivot.x + m[0] * pivot.x + m[4] * pivot.y + m[8] * pivot.z,
        m[13] - pivot.y + m[1] * pivot.x + m[5] * pivot.y + m[9] * pivot.z,
        m[14] - pivot.z + m[2] * pivot.x + m[6] * pivot.y + m[10] * pivot.z};
    return out;
}

Transform outliner_rebase_pivot(const Transform &transform,
                                const std::array<float, 16> &m, Vec3 pivot) {
    auto out = transform;
    out.translation = {
        m[12] - pivot.x + m[0] * pivot.x + m[4] * pivot.y + m[8] * pivot.z,
        m[13] - pivot.y + m[1] * pivot.x + m[5] * pivot.y + m[9] * pivot.z,
        m[14] - pivot.z + m[2] * pivot.x + m[6] * pivot.y + m[10] * pivot.z};
    return out;
}

} // namespace dcc
