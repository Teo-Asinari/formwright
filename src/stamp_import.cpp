#include "dcc/stamp_import.hpp"

#include "dcc/scene_load.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace dcc {

std::shared_ptr<const VoxelStamp> voxel_stamp_from_mesh(const Mesh &mesh,
                                                        int resolution) {
    if (mesh.indices.size() < 3 || mesh.vertices.empty())
        throw std::invalid_argument("the part has no triangles");
    Vec3 lo{std::numeric_limits<float>::max(),
            std::numeric_limits<float>::max(),
            std::numeric_limits<float>::max()};
    Vec3 hi{-lo.x, -lo.y, -lo.z};
    for (const auto index : mesh.indices) {
        if (index >= mesh.vertices.size())
            throw std::invalid_argument("the part has a broken triangle");
        const auto p = mesh.vertices[index].position;
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
            throw std::invalid_argument("the part has a point at infinity");
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    const float longest = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z});
    if (!(longest > 0.F))
        throw std::invalid_argument("the part is flat in every direction");
    const float voxel =
        longest / static_cast<float>(std::clamp(resolution, 8, 512));
    return capture_voxel_stamp(SparseVoxelVolume::voxelize(mesh, voxel));
}

std::shared_ptr<const VoxelStamp>
import_voxel_stamp(const std::filesystem::path &path, int resolution) {
    if (!is_loadable_scene_path(path))
        throw std::invalid_argument("not a glTF, OBJ or .blend file");
    const auto scene = load_scene_file(path);
    Mesh part{MeshId{1}, path.stem().string()};
    const auto take = [&](std::size_t first, std::size_t count) {
        for (std::size_t d = first;
             d < std::min(first + count, scene.draws.size()); ++d) {
            const auto &draw = scene.draws[d];
            const auto begin = static_cast<std::size_t>(draw.first_index);
            const auto end =
                std::min(begin + draw.index_count, scene.indices.size());
            for (std::size_t i = begin; i + 3 <= end; i += 3) {
                const std::uint32_t corner[3]{scene.indices[i],
                                              scene.indices[i + 1],
                                              scene.indices[i + 2]};
                if (std::any_of(std::begin(corner), std::end(corner),
                                [&](std::uint32_t c) {
                                    return c >= scene.vertices.size();
                                }))
                    continue;
                for (const auto c : corner) {
                    const auto &v = scene.vertices[c];
                    part.vertices.push_back({v.position, v.normal});
                    part.indices.push_back(
                        static_cast<std::uint32_t>(part.vertices.size() - 1));
                }
            }
        }
    };
    if (scene.objects.empty()) {
        take(0, scene.draws.size());
    } else {
        for (const auto &object : scene.objects)
            if (object.type == PreviewObjectType::mesh &&
                !object.hide_viewport && !object.exclude)
                take(object.first_draw, object.draw_count);
    }
    if (part.indices.empty())
        throw std::invalid_argument("the file has no visible mesh");
    return voxel_stamp_from_mesh(part, resolution);
}

namespace {
std::string lower(std::string_view s) {
    std::string out(s);
    for (auto &c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}
std::string trimmed(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\r*");
    if (first == std::string_view::npos)
        return {};
    const auto last = s.find_last_not_of(" \t\r");
    return std::string(s.substr(first, last - first + 1));
}
} // namespace

bool StampCredit::needs_attribution() const {
    const auto l = lower(licence);
    return l.find("by") != std::string::npos || l == "unknown" || l.empty();
}

std::string stamp_licence_badge(std::string_view licence) {
    const auto l = lower(licence);
    if (l.empty() || l == "unknown")
        return "?";
    if (l == "own work")
        return "Own";
    if (l.starts_with("cc0"))
        return "CC0";
    if (l.starts_with("cc-by-")) {
        // CC-BY-NC-SA-4.0 -> BY-NC-SA
        auto rest = std::string(licence.substr(3));
        if (const auto v = rest.rfind('-');
            v != std::string::npos && v + 1 < rest.size() &&
            std::isdigit(static_cast<unsigned char>(rest[v + 1])))
            rest.resize(v);
        return rest;
    }
    return std::string(licence.substr(0, 6));
}

std::string stamp_credit_text(const StampCredit &c) {
    std::string out;
    const auto put = [&](const char *key, const std::string &value) {
        if (!value.empty())
            out += std::string(key) + ": " + value + "\n";
    };
    put("title", c.title);
    put("author", c.author);
    put("licence", c.licence);
    put("url", c.url);
    put("source", c.source);
    return out;
}

StampCredit parse_stamp_credit(std::string_view text) {
    StampCredit c;
    std::size_t at = 0;
    while (at <= text.size()) {
        auto end = text.find('\n', at);
        if (end == std::string_view::npos)
            end = text.size();
        const auto line = text.substr(at, end - at);
        at = end + 1;
        if (line.empty() || line.front() == '#')
            continue;
        const auto colon = line.find(':');
        if (colon == std::string_view::npos)
            continue;
        const auto key = lower(trimmed(line.substr(0, colon)));
        const auto value = trimmed(line.substr(colon + 1));
        if (key == "title")
            c.title = value;
        else if (key == "author")
            c.author = value;
        else if (key == "licence" || key == "license")
            c.licence = value.empty() ? "Unknown" : value;
        else if (key == "url")
            c.url = value;
        else if (key == "source")
            c.source = value;
    }
    return c;
}

std::string stamp_credits_text(std::span<const StampCredit> credits) {
    std::string out;
    for (const auto &c : credits) {
        if (!out.empty())
            out += "\n";
        out += stamp_credit_text(c);
    }
    return out;
}

std::vector<StampCredit> parse_stamp_credits(std::string_view text) {
    std::vector<StampCredit> out;
    std::size_t at = 0;
    while (at < text.size()) {
        auto end = text.find("\n\n", at);
        if (end == std::string_view::npos)
            end = text.size();
        const auto block = text.substr(at, end - at);
        at = end + 2;
        if (block.find(':') != std::string_view::npos)
            out.push_back(parse_stamp_credit(block));
    }
    return out;
}

std::string stamp_attribution_text(std::span<const StampCredit> credits) {
    std::string out;
    for (const auto &c : credits) {
        if (!c.needs_attribution())
            continue;
        std::string line =
            "\"" + (c.title.empty() ? c.source : c.title) + "\"";
        if (!c.author.empty())
            line += " by " + c.author;
        if (!c.url.empty())
            line += " (" + c.url + ")";
        line += ", licensed " + c.licence;
        if (lower(c.licence) == "unknown")
            line += " -- check its terms before publishing";
        out += line + "\n";
    }
    if (!out.empty())
        out = "Credits for kitbash parts used in this model\n\n" + out;
    return out;
}

std::filesystem::path stamp_credit_path(const std::filesystem::path &gvs) {
    auto out = gvs;
    out.replace_extension(".credit");
    return out;
}

StampCredit read_stamp_credit(const std::filesystem::path &gvs) {
    std::ifstream in(stamp_credit_path(gvs), std::ios::binary);
    StampCredit c;
    if (in) {
        const std::string text((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
        c = parse_stamp_credit(text);
    }
    if (c.title.empty())
        c.title = gvs.stem().string();
    return c;
}

void write_stamp_credit(const std::filesystem::path &gvs,
                        const StampCredit &credit) {
    std::ofstream out(stamp_credit_path(gvs),
                      std::ios::binary | std::ios::trunc);
    out << stamp_credit_text(credit);
}

std::string licence_in_text(std::string_view text) {
    const auto t = lower(text);
    const auto has = [&](std::string_view s) {
        return t.find(s) != std::string::npos;
    };
    if (has("cc-by-nc-sa") || has("cc by-nc-sa") ||
        has("attribution-noncommercial-sharealike"))
        return "CC-BY-NC-SA-4.0";
    if (has("cc-by-nc") || has("cc by-nc") || has("attribution-noncommercial"))
        return "CC-BY-NC-4.0";
    if (has("cc-by-sa") || has("cc by-sa") || has("attribution-sharealike"))
        return "CC-BY-SA-4.0";
    if (has("cc0") || has("creative commons zero") || has("public domain") ||
        has("publicdomain/zero"))
        return "CC0-1.0";
    if (has("cc-by") || has("cc by") || has("attribution 4.0") ||
        has("creative commons attribution") || has("licenses/by/"))
        return "CC-BY-4.0";
    return {};
}

StampCredit detect_stamp_credit(const std::filesystem::path &part) {
    StampCredit c;
    c.source = part.filename().string();
    c.title = part.stem().string();
    std::error_code ec;
    auto dir = part.parent_path();
    for (int up = 0; up < 3 && !dir.empty(); ++up) {
        for (std::filesystem::directory_iterator it(dir, ec), end;
             !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec))
                continue;
            const auto name = lower(it->path().filename().string());
            const bool notes =
                name.starts_with("license") || name.starts_with("licence") ||
                name.starts_with("readme") || name.starts_with("credit") ||
                name.starts_with("attribution");
            if (!notes || it->file_size(ec) > 256U * 1024U)
                continue;
            std::ifstream in(it->path(), std::ios::binary);
            const std::string text((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
            // Sketchfab's own fields first.
            std::size_t at = 0;
            while (at < text.size()) {
                auto eol = text.find('\n', at);
                if (eol == std::string::npos)
                    eol = text.size();
                const std::string_view line(text.data() + at, eol - at);
                at = eol + 1;
                const auto colon = line.find(':');
                if (colon == std::string_view::npos)
                    continue;
                const auto key = lower(trimmed(line.substr(0, colon)));
                const auto value = trimmed(line.substr(colon + 1));
                if (value.empty())
                    continue;
                if (key == "title" && c.title == part.stem().string())
                    c.title = value;
                else if (key == "author" && c.author.empty())
                    c.author = value;
                else if (key == "source" && c.url.empty())
                    c.url = value;
                else if ((key == "license type" || key == "license" ||
                          key == "licence") &&
                         c.licence == "Unknown") {
                    const auto named = licence_in_text(value);
                    c.licence = named.empty() ? value : named;
                }
            }
            if (c.licence == "Unknown")
                if (const auto named = licence_in_text(text); !named.empty())
                    c.licence = named;
            // "Created/distributed by Kenney (www.kenney.nl)"
            if (c.author.empty()) {
                const auto l = lower(text);
                for (const char *cue :
                     {"created/distributed by ", "created by ", "made by "})
                    if (const auto p = l.find(cue); p != std::string::npos) {
                        const auto from = p + std::strlen(cue);
                        const auto stop = text.find_first_of("(\n\r", from);
                        c.author = trimmed(std::string_view(text).substr(
                            from, stop == std::string::npos ? std::string::npos
                                                            : stop - from));
                        break;
                    }
            }
        }
        if (c.licence != "Unknown")
            break;
        dir = dir.parent_path();
    }
    return c;
}

std::shared_ptr<const VoxelStamp>
read_voxel_stamp_file(const std::filesystem::path &path) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec)
        throw std::invalid_argument("missing");
    if (size > 64U * 1024U * 1024U)
        throw std::invalid_argument("larger than 64 MB");
    std::ifstream in(path, std::ios::binary);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    if (!in.read(reinterpret_cast<char *>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size())))
        throw std::invalid_argument("could not be read");
    return capture_voxel_stamp(SparseVoxelVolume::decode(bytes));
}

namespace {
Vec3 add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 scaled(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
Vec3 unit(Vec3 a) {
    const float l = std::sqrt(dot(a, a));
    return l > 0.F ? scaled(a, 1.F / l) : Vec3{0, 1, 0};
}
} // namespace

std::vector<std::uint8_t> render_stamp_thumbnail(const VoxelStamp &stamp,
                                                 int size) {
    size = std::clamp(size, 8, 1024);
    const int big = size * 2;
    std::vector<std::uint8_t> out(static_cast<std::size_t>(size) *
                                      static_cast<std::size_t>(size) * 4,
                                  0);
    const auto &volume = stamp.volume;
    const auto bounds = volume.cell_bounds();
    if (!bounds)
        return out;
    const float voxel = volume.voxel_size();
    // A dense copy of the stamp: tracing reads it many times.
    const VoxelCoord c0{bounds->first.x - 1, bounds->first.y - 1,
                        bounds->first.z - 1};
    const int nx = bounds->second.x - bounds->first.x + 3;
    const int ny = bounds->second.y - bounds->first.y + 3;
    const int nz = bounds->second.z - bounds->first.z + 3;
    if (static_cast<std::int64_t>(nx) * ny * nz > 64'000'000)
        return out;
    std::vector<float> grid;
    volume.gather(c0, nx, ny, nz, grid);
    const auto density = [&](Vec3 p) {
        const float gx = p.x / voxel - 0.5F - static_cast<float>(c0.x);
        const float gy = p.y / voxel - 0.5F - static_cast<float>(c0.y);
        const float gz = p.z / voxel - 0.5F - static_cast<float>(c0.z);
        if (!(gx >= 0.F && gy >= 0.F && gz >= 0.F &&
              gx < static_cast<float>(nx - 1) &&
              gy < static_cast<float>(ny - 1) &&
              gz < static_cast<float>(nz - 1)))
            return 0.F;
        const int x = static_cast<int>(gx), y = static_cast<int>(gy),
                  z = static_cast<int>(gz);
        const float fx = gx - static_cast<float>(x),
                    fy = gy - static_cast<float>(y),
                    fz = gz - static_cast<float>(z);
        const auto at = [&](int dx, int dy, int dz) {
            return grid[(static_cast<std::size_t>(z + dz) *
                             static_cast<std::size_t>(ny) +
                         static_cast<std::size_t>(y + dy)) *
                            static_cast<std::size_t>(nx) +
                        static_cast<std::size_t>(x + dx)];
        };
        const float a = at(0, 0, 0) + (at(1, 0, 0) - at(0, 0, 0)) * fx;
        const float b = at(0, 1, 0) + (at(1, 1, 0) - at(0, 1, 0)) * fx;
        const float c = at(0, 0, 1) + (at(1, 0, 1) - at(0, 0, 1)) * fx;
        const float d = at(0, 1, 1) + (at(1, 1, 1) - at(0, 1, 1)) * fx;
        const float e = a + (b - a) * fy, f = c + (d - c) * fy;
        return e + (f - e) * fz;
    };
    // Framed on the solid's bounding sphere.
    const Vec3 lo{(static_cast<float>(bounds->first.x)) * voxel,
                  (static_cast<float>(bounds->first.y)) * voxel,
                  (static_cast<float>(bounds->first.z)) * voxel};
    const Vec3 hi{(static_cast<float>(bounds->second.x) + 1.F) * voxel,
                  (static_cast<float>(bounds->second.y) + 1.F) * voxel,
                  (static_cast<float>(bounds->second.z) + 1.F) * voxel};
    const Vec3 centre = scaled(add(lo, hi), 0.5F);
    const Vec3 half = scaled(add(hi, scaled(lo, -1.F)), 0.5F);
    const float radius = std::max(std::sqrt(dot(half, half)) * 0.92F, voxel);
    // The eye: in front, a little to the side and above.
    const float yaw = 0.6F, pitch = 0.4F;
    const Vec3 toward_eye{std::cos(pitch) * std::sin(yaw), std::sin(pitch),
                          std::cos(pitch) * std::cos(yaw)};
    const Vec3 forward = scaled(toward_eye, -1.F);
    const Vec3 right = unit(cross(forward, {0, 1, 0}));
    const Vec3 up = cross(right, forward);
    const Vec3 light =
        unit(add(add(toward_eye, scaled(right, -0.7F)), scaled(up, 0.9F)));
    const float band = 2.F * kSculptBand;
    std::vector<float> rgba(static_cast<std::size_t>(big) *
                                static_cast<std::size_t>(big) * 4,
                            0.F);
    for (int py = 0; py < big; ++py)
        for (int px = 0; px < big; ++px) {
            const float sx = (static_cast<float>(px) + 0.5F) /
                                 static_cast<float>(big) * 2.F -
                             1.F;
            const float sy = (static_cast<float>(py) + 0.5F) /
                                 static_cast<float>(big) * 2.F -
                             1.F;
            const Vec3 start = add(add(centre, scaled(right, sx * radius)),
                                   add(scaled(up, sy * radius),
                                       scaled(toward_eye, 2.F * radius)));
            // Sphere tracing on the stored band: an empty sample is at
            // least the band away, a partial one says how far.
            float t = 0.F, previous = 0.F;
            bool hit = false;
            const float far = 4.F * radius;
            while (t < far) {
                const float d = density(add(start, scaled(forward, t)));
                if (d >= 0.5F) {
                    hit = true;
                    break;
                }
                previous = t;
                t += voxel * std::max(0.3F, (0.5F - d) * band * 0.85F);
            }
            if (!hit)
                continue;
            float a = previous, b = t;
            for (int k = 0; k < 8; ++k) {
                const float m = 0.5F * (a + b);
                (density(add(start, scaled(forward, m))) >= 0.5F ? b : a) = m;
            }
            const Vec3 p = add(start, scaled(forward, b));
            const Vec3 g{density(add(p, {voxel, 0, 0})) -
                             density(add(p, {-voxel, 0, 0})),
                         density(add(p, {0, voxel, 0})) -
                             density(add(p, {0, -voxel, 0})),
                         density(add(p, {0, 0, voxel})) -
                             density(add(p, {0, 0, -voxel}))};
            const Vec3 n = unit(scaled(g, -1.F));
            const float diffuse = std::max(0.F, dot(n, light));
            const float sky = 0.5F + 0.5F * n.y;
            const float facing = std::max(0.F, dot(n, toward_eye));
            const float rim = std::pow(1.F - facing, 3.F) * 0.22F;
            const float clay[3]{0.80F, 0.77F, 0.72F};
            auto *o = &rgba[(static_cast<std::size_t>(py) *
                                 static_cast<std::size_t>(big) +
                             static_cast<std::size_t>(px)) *
                            4];
            for (int k = 0; k < 3; ++k)
                o[k] = clay[k] * (0.16F + 0.78F * diffuse + 0.18F * sky) + rim;
            o[3] = 1.F;
        }
    // Down to `size`, colour weighted by coverage so edges do not darken.
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            float sum[4]{};
            for (int dy = 0; dy < 2; ++dy)
                for (int dx = 0; dx < 2; ++dx) {
                    const auto *s =
                        &rgba[(static_cast<std::size_t>(y * 2 + dy) *
                                   static_cast<std::size_t>(big) +
                               static_cast<std::size_t>(x * 2 + dx)) *
                              4];
                    for (int k = 0; k < 3; ++k)
                        sum[k] += s[k] * s[3];
                    sum[3] += s[3];
                }
            auto *o = &out[(static_cast<std::size_t>(y) *
                                static_cast<std::size_t>(size) +
                            static_cast<std::size_t>(x)) *
                           4];
            for (int k = 0; k < 3; ++k)
                o[k] = static_cast<std::uint8_t>(std::lround(
                    std::clamp(sum[3] > 0.F ? sum[k] / sum[3] : 0.F, 0.F,
                               1.F) *
                    255.F));
            o[3] = static_cast<std::uint8_t>(
                std::lround(std::clamp(sum[3] * 0.25F, 0.F, 1.F) * 255.F));
        }
    return out;
}

} // namespace dcc
