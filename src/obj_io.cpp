#include "dcc/obj_io.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <istream>
#include <limits>
#include <locale>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace dcc {
namespace {
[[noreturn]] void malformed(std::size_t line, std::string_view message) {
    throw std::runtime_error("OBJ line " + std::to_string(line) + ": " +
                             std::string(message));
}

std::string_view next_token(std::string_view &rest) {
    const auto begin = rest.find_first_not_of(" \t\r");
    if (begin == std::string_view::npos) {
        rest = {};
        return {};
    }
    const auto end = rest.find_first_of(" \t\r", begin);
    if (end == std::string_view::npos) {
        const auto token = rest.substr(begin);
        rest = {};
        return token;
    }
    const auto token = rest.substr(begin, end - begin);
    rest = rest.substr(end);
    return token;
}

// from_chars rejects a leading '+', which exporters do emit, so it is peeled
// here rather than letting an otherwise valid file fail to parse.
bool try_float(std::string_view token, float &value) {
    if (!token.empty() && token.front() == '+')
        token.remove_prefix(1);
    if (token.empty())
        return false;
    const auto result =
        std::from_chars(token.data(), token.data() + token.size(), value);
    return result.ec == std::errc{} &&
           result.ptr == token.data() + token.size() && std::isfinite(value);
}

// ---------------------------------------------------------------------------
// Pull-based line reader. Two sources back it: a document already in memory,
// and a stream read a chunk at a time, so a file larger than comfortable
// memory can be imported without ever holding all of it. Both enforce the same
// line ceiling, so a document parses identically however it arrived.
//
// Ownership: `next` hands back a view that stays valid only until the next
// call on the same reader. Nothing that outlives a line may hold it; both
// readers copy what they keep.
// ---------------------------------------------------------------------------
class LineReader {
  public:
    LineReader(const LineReader &) = delete;
    LineReader &operator=(const LineReader &) = delete;
    virtual ~LineReader() = default;
    // False once the input is exhausted. A trailing line with no newline is
    // still a line; a trailing newline does not invent an empty one.
    [[nodiscard]] virtual bool next(std::string_view &line) = 0;

  protected:
    LineReader() = default;
};

class MemoryLineReader final : public LineReader {
  public:
    MemoryLineReader(std::string_view source, const ObjLimits &limits)
        : rest_(source), max_line_(limits.max_line_bytes) {}

    [[nodiscard]] bool next(std::string_view &line) override {
        if (rest_.empty())
            return false;
        const auto break_at = rest_.find('\n');
        if (break_at == std::string_view::npos) {
            line = rest_;
            rest_ = {};
        } else {
            line = rest_.substr(0, break_at);
            rest_.remove_prefix(break_at + 1);
        }
        if (line.size() > max_line_)
            throw std::runtime_error("OBJ exceeds line length limit");
        return true;
    }

  private:
    std::string_view rest_;
    std::size_t max_line_;
};

class StreamLineReader final : public LineReader {
  public:
    StreamLineReader(std::istream &input, const ObjLimits &limits)
        : input_(input), max_line_(limits.max_line_bytes),
          max_bytes_(limits.max_bytes),
          chunk_(std::max<std::size_t>(limits.stream_chunk_bytes, 4096U),
                 '\0') {}

    [[nodiscard]] bool next(std::string_view &line) override {
        held_.clear();
        for (;;) {
            const std::string_view buffered(chunk_.data() + begin_,
                                            end_ - begin_);
            if (const auto break_at = buffered.find('\n');
                break_at != std::string_view::npos) {
                const auto piece = buffered.substr(0, break_at);
                begin_ += break_at + 1;
                // The common case never copies: the whole line was inside the
                // buffer, and the view into it stays valid until the next
                // refill.
                if (held_.empty()) {
                    if (piece.size() > max_line_)
                        throw std::runtime_error(
                            "OBJ exceeds line length limit");
                    line = piece;
                    return true;
                }
                held_.append(piece);
                if (held_.size() > max_line_)
                    throw std::runtime_error("OBJ exceeds line length limit");
                line = held_;
                return true;
            }
            // The line runs past what is buffered, so carry it and read more.
            held_.append(buffered);
            begin_ = 0;
            end_ = 0;
            if (held_.size() > max_line_)
                throw std::runtime_error("OBJ exceeds line length limit");
            if (!refill()) {
                if (held_.empty())
                    return false;
                line = held_;
                return true;
            }
        }
    }

  private:
    bool refill() {
        if (!input_.good())
            return false;
        input_.read(chunk_.data(),
                    static_cast<std::streamsize>(chunk_.size()));
        if (input_.bad())
            throw std::runtime_error("cannot read OBJ stream");
        const auto got = static_cast<std::size_t>(input_.gcount());
        // The byte limit is still enforced here and not only from the file
        // size a caller happened to stat: a stream may be a pipe, or a file
        // that grew.
        consumed_ += got;
        if (consumed_ > max_bytes_)
            throw std::runtime_error("OBJ exceeds byte limit");
        end_ = got;
        return got > 0;
    }

    std::istream &input_;
    std::size_t max_line_;
    std::size_t max_bytes_;
    std::string chunk_;
    std::string held_;
    std::size_t begin_{};
    std::size_t end_{};
    std::size_t consumed_{};
};

float parse_float(std::string_view token, std::size_t line) {
    float value{};
    const auto result =
        std::from_chars(token.data(), token.data() + token.size(), value);
    if (result.ec != std::errc{} ||
        result.ptr != token.data() + token.size() || !std::isfinite(value))
        malformed(line, "invalid finite float");
    return value;
}

std::size_t parse_index(std::string_view token, std::size_t count,
                        std::size_t line) {
    if (token.empty())
        malformed(line, "missing vertex index");
    std::int64_t value{};
    const auto result =
        std::from_chars(token.data(), token.data() + token.size(), value);
    if (result.ec != std::errc{} ||
        result.ptr != token.data() + token.size() || value == 0)
        malformed(line, "invalid vertex index");
    const auto resolved =
        value > 0 ? value - 1 : static_cast<std::int64_t>(count) + value;
    if (resolved < 0 || static_cast<std::uint64_t>(resolved) >= count)
        malformed(line, "vertex index out of range");
    return static_cast<std::size_t>(resolved);
}

Vec3 normal(Vec3 a, Vec3 b, Vec3 c, std::size_t line) {
    const Vec3 u{b.x - a.x, b.y - a.y, b.z - a.z};
    const Vec3 v{c.x - a.x, c.y - a.y, c.z - a.z};
    Vec3 n{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z,
           u.x * v.y - u.y * v.x};
    const float length = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
    if (!(length > 0.0F) || !std::isfinite(length))
        malformed(line, "degenerate face");
    n.x /= length;
    n.y /= length;
    n.z /= length;
    return n;
}
} // namespace

namespace {

// The transactional reader, over whatever the line source is. Nothing in here
// holds a line past the iteration that produced it, which is what lets the
// same body serve an in-memory document and a stream.
Transaction import_obj_lines(LineReader &lines, MeshId id, std::string name,
                             const ObjLimits &limits) {
    if (!id)
        throw std::runtime_error("OBJ mesh ID must be nonzero");
    std::vector<Vec3> positions;
    Mesh mesh{id, std::move(name)};
    std::vector<std::size_t> face;
    std::size_t line_number = 0;
    std::size_t triangles = 0;
    std::string_view line;
    while (lines.next(line)) {
        ++line_number;
        auto rest = line;
        const auto keyword = next_token(rest);
        if (keyword.empty() || keyword.front() == '#')
            continue;
        if (keyword == "v") {
            const auto x = next_token(rest), y = next_token(rest),
                       z = next_token(rest);
            // The trailing `w` and the Blender vertex-colour form are both
            // rejected here on purpose: this reader keeps only what the
            // transaction can carry, so it refuses to guess at a record it
            // would silently truncate.
            if (z.empty() || !next_token(rest).empty())
                malformed(line_number, "vertex requires exactly 3 values");
            if (positions.size() >= limits.max_positions)
                throw std::runtime_error("OBJ exceeds position limit");
            positions.push_back({parse_float(x, line_number),
                                 parse_float(y, line_number),
                                 parse_float(z, line_number)});
        } else if (keyword == "f") {
            face.clear();
            for (auto token = next_token(rest); !token.empty();
                 token = next_token(rest)) {
                // Bounded here rather than by the triangle check below, which
                // only runs once the whole face is already in memory: one
                // malformed `f` line can otherwise name every corner in the
                // file before anything objects.
                if (face.size() >= limits.max_face_corners)
                    throw std::runtime_error("OBJ exceeds face corner limit");
                const auto slash = token.find('/');
                face.push_back(parse_index(token.substr(0, slash),
                                           positions.size(), line_number));
            }
            if (face.size() < 3)
                malformed(line_number, "face requires at least 3 vertices");
            if (face.size() - 2 > limits.max_triangles - triangles)
                throw std::runtime_error("OBJ exceeds triangle limit");
            for (std::size_t i = 1; i + 1 < face.size(); ++i) {
                const Vec3 a = positions[face[0]], b = positions[face[i]],
                           c = positions[face[i + 1]];
                const Vec3 n = normal(a, b, c, line_number);
                if (mesh.vertices.size() >
                    static_cast<std::size_t>(
                        std::numeric_limits<std::uint32_t>::max()) -
                        3)
                    throw std::runtime_error(
                        "OBJ exceeds indexable vertex limit");
                const auto base =
                    static_cast<std::uint32_t>(mesh.vertices.size());
                mesh.vertices.insert(mesh.vertices.end(),
                                     {{a, n}, {b, n}, {c, n}});
                mesh.indices.insert(mesh.indices.end(),
                                    {base, base + 1, base + 2});
                ++triangles;
            }
        }
        // Unknown records (including vt/vn/material metadata) are
        // intentionally ignored.
    }
    if (mesh.indices.empty())
        throw std::runtime_error("OBJ contains no faces");
    return Transaction{{CreateMesh{std::move(mesh)}}};
}

} // namespace

Transaction import_obj(std::string_view source, MeshId id, std::string name,
                       const ObjLimits &limits) {
    if (source.size() > limits.max_bytes)
        throw std::runtime_error("OBJ exceeds byte limit");
    MemoryLineReader lines(source, limits);
    return import_obj_lines(lines, id, std::move(name), limits);
}

Transaction import_obj_stream(std::istream &input, MeshId id, std::string name,
                              const ObjLimits &limits) {
    StreamLineReader lines(input, limits);
    return import_obj_lines(lines, id, std::move(name), limits);
}

Transaction import_obj_file(const std::filesystem::path &path, MeshId id,
                            std::string name, const ObjLimits &limits) {
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error)
        throw std::runtime_error("cannot stat OBJ file");
    if (size > limits.max_bytes)
        throw std::runtime_error("OBJ exceeds byte limit");
    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw std::runtime_error("cannot open OBJ file");
    return import_obj_stream(input, id, std::move(name), limits);
}

std::string export_obj(const Mesh &mesh) {
    if (mesh.indices.size() % 3 != 0)
        throw std::runtime_error("cannot export non-triangular index buffer");
    for (const auto index : mesh.indices) {
        if (index >= mesh.vertices.size())
            throw std::runtime_error("cannot export out-of-range mesh index");
    }
    std::ostringstream output;
    output.precision(std::numeric_limits<float>::max_digits10);
    output << "# agent-native-dcc mesh " << mesh.id.value << '\n';
    for (const auto &vertex : mesh.vertices)
        output << "v " << vertex.position.x << ' ' << vertex.position.y << ' '
               << vertex.position.z << '\n';
    // Mesh carries authored normals even though the transactional reader can
    // safely ignore optional OBJ shading records. Emitting them keeps exports
    // useful to standard OBJ consumers and preserves the data for the preview
    // importer.
    for (const auto &vertex : mesh.vertices)
        output << "vn " << vertex.normal.x << ' ' << vertex.normal.y << ' '
               << vertex.normal.z << '\n';
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3)
        output << "f " << mesh.indices[i] + 1 << "//" << mesh.indices[i] + 1
               << ' ' << mesh.indices[i + 1] + 1 << "//"
               << mesh.indices[i + 1] + 1 << ' ' << mesh.indices[i + 2] + 1
               << "//" << mesh.indices[i + 2] + 1 << '\n';
    return output.str();
}

std::string export_scene_obj(const PreviewScene &scene,
                             std::span<const int> objects,
                             std::span<const std::array<float, 16>> models) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(9);
    out << "# Formwright scene export\n";
    std::size_t base = 1; // OBJ indices count from 1 across the file
    const auto point = [](const std::array<float, 16> &m, Vec3 p) {
        return Vec3{m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12],
                    m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
                    m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]};
    };
    for (const int object : objects) {
        if (object < 0 ||
            static_cast<std::size_t>(object) >= scene.objects.size())
            continue;
        const auto &node = scene.objects[static_cast<std::size_t>(object)];
        const auto &m = static_cast<std::size_t>(object) < models.size()
                            ? models[static_cast<std::size_t>(object)]
                            : std::array<float, 16>{1, 0, 0, 0, 0, 1, 0, 0,
                                                    0, 0, 1, 0, 0, 0, 0, 1};
        // Normals by the inverse transpose of the upper 3x3.
        const float a = m[0], b = m[4], c = m[8], d = m[1], e = m[5], f = m[9],
                    g = m[2], h = m[6], i9 = m[10];
        const float det =
            a * (e * i9 - f * h) - b * (d * i9 - f * g) + c * (d * h - e * g);
        const float inv = std::abs(det) > 1e-20F ? 1.F / det : 1.F;
        const std::array<float, 9> n{
            (e * i9 - f * h) * inv, (c * h - b * i9) * inv,
            (b * f - c * e) * inv,  (f * g - d * i9) * inv,
            (a * i9 - c * g) * inv, (c * d - a * f) * inv,
            (d * h - e * g) * inv,  (b * g - a * h) * inv,
            (a * e - b * d) * inv};
        std::map<std::uint32_t, std::size_t> remap;
        std::vector<std::uint32_t> order;
        const auto last = std::min<std::size_t>(std::size_t{node.first_draw} +
                                                    node.draw_count,
                                                scene.draws.size());
        for (std::size_t di = node.first_draw; di < last; ++di) {
            const auto &draw = scene.draws[di];
            for (std::uint32_t i = 0; i < draw.index_count; ++i) {
                const auto at = std::size_t{draw.first_index} + i;
                if (at >= scene.indices.size())
                    break;
                const auto v = scene.indices[at];
                if (v < scene.vertices.size() &&
                    remap.emplace(v, order.size()).second)
                    order.push_back(v);
            }
        }
        if (order.empty())
            continue;
        std::string name = node.name.empty() ? "object" : node.name;
        for (auto &ch : name)
            if (ch == ' ' || ch == '\n' || ch == '\r')
                ch = '_';
        out << "o " << name << '\n';
        for (const auto v : order) {
            const auto p = point(m, scene.vertices[v].position);
            out << "v " << p.x << ' ' << p.y << ' ' << p.z << '\n';
        }
        for (const auto v : order)
            out << "vt " << scene.vertices[v].u << ' ' << scene.vertices[v].v
                << '\n';
        for (const auto v : order) {
            const auto q = scene.vertices[v].normal;
            Vec3 w{n[0] * q.x + n[3] * q.y + n[6] * q.z,
                   n[1] * q.x + n[4] * q.y + n[7] * q.z,
                   n[2] * q.x + n[5] * q.y + n[8] * q.z};
            const float len = std::sqrt(w.x * w.x + w.y * w.y + w.z * w.z);
            if (len > 1e-20F)
                w = {w.x / len, w.y / len, w.z / len};
            out << "vn " << w.x << ' ' << w.y << ' ' << w.z << '\n';
        }
        const auto corner = [&](std::uint32_t v) {
            const auto i = base + remap.at(v);
            out << ' ' << i << '/' << i << '/' << i;
        };
        for (std::size_t di = node.first_draw; di < last; ++di) {
            const auto &draw = scene.draws[di];
            const std::size_t tris = draw.index_count / 3U;
            const bool flagged = draw.quad_second.size() == tris;
            const auto index = [&](std::size_t t, std::size_t k) {
                return scene
                    .indices[std::size_t{draw.first_index} + t * 3 + k];
            };
            for (std::size_t t = 0; t < tris; ++t) {
                const std::array<std::uint32_t, 3> p{index(t, 0), index(t, 1),
                                                     index(t, 2)};
                if (flagged && t + 1 < tris && draw.quad_second[t + 1] != 0) {
                    const std::array<std::uint32_t, 3> q{
                        index(t + 1, 0), index(t + 1, 1), index(t + 1, 2)};
                    // The quad: p's corners, with q's own vertex inserted
                    // where q shares p's edge (running the other way).
                    std::uint32_t extra = 0xFFFFFFFFU;
                    for (const auto v : q)
                        if (std::find(p.begin(), p.end(), v) == p.end())
                            extra = v;
                    std::vector<std::uint32_t> quad;
                    for (std::size_t k = 0; k < 3; ++k) {
                        quad.push_back(p[k]);
                        const auto next = p[(k + 1) % 3];
                        for (std::size_t j = 0; j < 3; ++j)
                            if (q[j] == next && q[(j + 1) % 3] == p[k] &&
                                extra != 0xFFFFFFFFU)
                                quad.push_back(extra);
                    }
                    if (quad.size() == 4) {
                        out << 'f';
                        for (const auto v : quad)
                            corner(v);
                        out << '\n';
                        ++t;
                        continue;
                    }
                }
                out << 'f';
                for (const auto v : p)
                    corner(v);
                out << '\n';
            }
        }
        base += order.size();
    }
    return out.str();
}

void export_obj_file(const Mesh &mesh, const std::filesystem::path &path) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output)
        throw std::runtime_error("cannot open OBJ output");
    const auto source = export_obj(mesh);
    output.write(source.data(), static_cast<std::streamsize>(source.size()));
    if (!output)
        throw std::runtime_error("cannot write OBJ output");
}
} // namespace dcc

// ---------------------------------------------------------------------------
// Preview import: the same document read for display, where UVs and materials
// have somewhere to go. Kept separate from the reader above rather than
// widening dcc::Vertex, which would push a UV through the journal, the Python
// bindings and the on-disk scene formats for no gain outside the viewport.
// ---------------------------------------------------------------------------

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wold-style-cast"
#elif defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include "stb_image.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace dcc {
namespace {

constexpr std::uint32_t kNoRef = 0xFFFFFFFFU;
// Renderer channel order, mirroring PreviewDraw::textures.
constexpr std::size_t kChBase = 0, kChRoughness = 1, kChMetallic = 2,
                      kChNormal = 3, kChEmissive = 5;

float need_float(std::string_view token, std::size_t line) {
    float value{};
    if (!try_float(token, value))
        malformed(line, "invalid finite float");
    return value;
}

// One component of an `f` corner. `count` is the element count *at this line*,
// because a negative index is relative to what has been read so far.
std::uint32_t parse_ref(std::string_view token, std::size_t count,
                        std::size_t line) {
    // from_chars rejects a leading '+' on an integer as it does on a float.
    if (!token.empty() && token.front() == '+')
        token.remove_prefix(1);
    std::int64_t value{};
    const auto result =
        std::from_chars(token.data(), token.data() + token.size(), value);
    if (result.ec != std::errc{} ||
        result.ptr != token.data() + token.size() || value == 0)
        malformed(line, "invalid element index");
    const auto resolved =
        value > 0 ? value - 1 : static_cast<std::int64_t>(count) + value;
    if (resolved < 0 || static_cast<std::uint64_t>(resolved) >= count)
        malformed(line, "element index out of range");
    return static_cast<std::uint32_t>(resolved);
}

float luminance(Vec3 color) {
    return 0.2126F * color.x + 0.7152F * color.y + 0.0722F * color.z;
}

// Ns is a Phong specular exponent and has no exact microfacet equivalent, so
// what matters is round-tripping the tools that actually write OBJ. Blender's
// exporter and importer, and the OBJ readers in assimp and three.js, all agree
// on Ns = 1000*(1-roughness)^2 across Ns's conventional 0..1000 range, so the
// inverse is used here: Ns 1000 -> 0.0, Ns 250 (a default Blender material) ->
// 0.5, Ns 0 -> 1.0. Values past 1000 clamp to mirror-smooth rather than wrap.
float roughness_from_exponent(float exponent) {
    return std::clamp(
        1.0F - std::sqrt(std::clamp(exponent, 0.0F, 1000.0F) / 1000.0F), 0.0F,
        1.0F);
}

// Pm is the PBR extension and is taken verbatim when present. Ks is a Phong
// specular colour that says nothing about metalness on its own -- Blender
// emits `Ks 1 1 1` on every dielectric it exports, so reading it straight
// would turn each of those into a mirror. The one legacy convention it can be
// trusted for is how metals were written before Pm existed: a near-black
// diffuse under a bright specular tint. Anything else stays dielectric.
float metallic_from_phong(Vec3 diffuse, Vec3 specular) {
    const float kd = luminance(diffuse), ks = luminance(specular);
    if (kd > 0.1F || ks < 0.5F)
        return 0.0F;
    return std::clamp(ks, 0.0F, 1.0F);
}

// See gltf_io.cpp: the same box filter and row flip, because OBJ shares glTF's
// top-left UV origin while PreviewTexture stores bottom-left. Flipping the
// image keeps the UVs verbatim, which is what the paint atlas works in.
void box_downsample(std::vector<std::uint8_t> &rgba, std::uint32_t &width,
                    std::uint32_t &height, std::uint32_t limit) {
    while (width > limit || height > limit) {
        const std::uint32_t nw = std::max(1U, width / 2),
                            nh = std::max(1U, height / 2);
        std::vector<std::uint8_t> out(static_cast<std::size_t>(nw) * nh * 4U);
        for (std::uint32_t y = 0; y < nh; ++y)
            for (std::uint32_t x = 0; x < nw; ++x) {
                const std::uint32_t x0 = std::min(x * 2U, width - 1U),
                                    x1 = std::min(x * 2U + 1U, width - 1U);
                const std::uint32_t y0 = std::min(y * 2U, height - 1U),
                                    y1 = std::min(y * 2U + 1U, height - 1U);
                for (std::uint32_t c = 0; c < 4U; ++c) {
                    const auto at = [&](std::uint32_t px, std::uint32_t py) {
                        return static_cast<std::uint32_t>(
                            rgba[((static_cast<std::size_t>(py) * width) +
                                  px) *
                                     4U +
                                 c]);
                    };
                    const std::uint32_t sum =
                        at(x0, y0) + at(x1, y0) + at(x0, y1) + at(x1, y1);
                    out[((static_cast<std::size_t>(y) * nw) + x) * 4U + c] =
                        static_cast<std::uint8_t>((sum + 2U) / 4U);
                }
            }
        rgba.swap(out);
        width = nw;
        height = nh;
    }
}

void flip_rows(std::vector<std::uint8_t> &rgba, std::uint32_t width,
               std::uint32_t height) {
    const std::size_t stride = static_cast<std::size_t>(width) * 4U;
    for (std::uint32_t y = 0; y < height / 2U; ++y)
        std::swap_ranges(
            rgba.begin() + static_cast<std::ptrdiff_t>(y * stride),
            rgba.begin() + static_cast<std::ptrdiff_t>((y + 1U) * stride),
            rgba.begin() +
                static_cast<std::ptrdiff_t>((height - 1U - y) * stride));
}

std::vector<std::uint8_t> read_bounded(const std::filesystem::path &path,
                                       std::uint64_t max_bytes) {
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error || size > max_bytes)
        return {};
    std::ifstream input(path, std::ios::binary);
    if (!input)
        return {};
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    if (!bytes.empty() &&
        !input.read(reinterpret_cast<char *>(bytes.data()),
                    static_cast<std::streamsize>(bytes.size())))
        return {};
    return bytes;
}

// `map_Kd -s 1 1 1 -bm 0.2 wood grain.png`: option flags come first and the
// file name is everything left over, spaces included.
std::string map_filename(std::string_view rest) {
    std::vector<std::string_view> tokens;
    for (auto token = next_token(rest); !token.empty();
         token = next_token(rest))
        tokens.push_back(token);
    std::size_t i = 0;
    while (i < tokens.size() && tokens[i].size() > 1 &&
           tokens[i].front() == '-') {
        const auto option = tokens[i++];
        // -o/-s/-t take u and an optional v and w, so their tail is consumed
        // only while it still parses as a number; otherwise the file name is
        // swallowed.
        const std::size_t arity =
            option == "-mm"
                ? 2U
                : (option == "-o" || option == "-s" || option == "-t" ? 3U
                                                                      : 1U);
        for (std::size_t taken = 0; taken < arity && i < tokens.size();
             ++taken) {
            float ignored{};
            if (arity == 3U && taken > 0U && !try_float(tokens[i], ignored))
                break;
            ++i;
        }
    }
    std::string name;
    for (; i < tokens.size(); ++i) {
        if (!name.empty())
            name += ' ';
        name += tokens[i];
    }
    return name;
}

// Map paths are relative to the .mtl. The fallbacks cover the two ways that
// breaks in practice: a library written on Windows, whose backslashes are
// ordinary filename characters here, and an exporter that recorded an absolute
// path from a machine that no longer exists.
std::filesystem::path resolve_map(const std::filesystem::path &dir,
                                  std::string name) {
    std::error_code error;
    const auto try_path = [&](const std::filesystem::path &relative) {
        const auto candidate =
            relative.is_absolute() ? relative : dir / relative;
        return std::filesystem::is_regular_file(candidate, error)
                   ? candidate
                   : std::filesystem::path{};
    };
    if (auto found = try_path(std::filesystem::path(name)); !found.empty())
        return found;
    std::replace(name.begin(), name.end(), '\\', '/');
    const std::filesystem::path swapped(name);
    if (auto found = try_path(swapped); !found.empty())
        return found;
    return try_path(swapped.filename());
}

struct MtlMaterial {
    Vec3 base_color{0.8F, 0.8F, 0.8F};
    float roughness{0.5F};
    float metallic{};
    Vec3 specular{};
    bool has_pr{}, has_pm{}, has_ks{};
    std::array<std::string, kPreviewChannelCount> maps{};
};

class PreviewImporter {
  public:
    PreviewImporter(std::filesystem::path base_dir, std::string name,
                    const ObjLimits &limits, ObjImportReport &report)
        : base_dir_(std::move(base_dir)), limits_(limits), report_(report) {
        // Effective ceilings: an index is stored as a uint32 with kNoRef
        // reserved, so a caller raising a limit past that cannot widen the
        // reference space.
        limits_.max_positions =
            std::min<std::size_t>(limits_.max_positions, kNoRef - 1U);
        limits_.max_texcoords =
            std::min<std::size_t>(limits_.max_texcoords, kNoRef - 1U);
        limits_.max_normals =
            std::min<std::size_t>(limits_.max_normals, kNoRef - 1U);
        PreviewObject object;
        object.name = std::move(name);
        out_.objects.push_back(std::move(object));
        slot_names_
            .emplace_back(); // Slot 0 is "no usemtl": the default material.
        slot_protos_.emplace_back();
        slot_ready_.push_back(std::uint8_t{0});
    }

    PreviewScene run(LineReader &lines) {
        std::size_t line_number = 0;
        std::string_view line;
        while (lines.next(line)) {
            ++line_number;
            read_line(line, line_number);
        }
        flush_object();
        generate_missing_normals();
        if (out_.indices.empty())
            throw std::runtime_error("OBJ contains no faces");
        report_.positions = positions_.size();
        report_.texcoords = texcoords_.size();
        report_.normals = normals_.size();
        report_.triangles = triangles_;
        report_.objects = out_.objects.size();
        report_.draws = out_.draws.size();
        report_.smoothing_groups =
            seen_smoothing_record_ ? group_ids_.size() : 0U;
        return std::move(out_);
    }

  private:
    void read_line(std::string_view line, std::size_t number) {
        auto rest = line;
        const auto keyword = next_token(rest);
        if (keyword.empty() || keyword.front() == '#')
            return;
        if (keyword == "v")
            read_position(rest, number);
        else if (keyword == "vt")
            read_texcoord(rest, number);
        else if (keyword == "vn")
            read_normal(rest, number);
        else if (keyword == "f")
            read_face(rest, number);
        else if (keyword == "o")
            begin_object(std::string(next_token(rest)));
        else if (keyword == "g")
            begin_group(std::string(next_token(rest)));
        else if (keyword == "s")
            read_smoothing(next_token(rest));
        else if (keyword == "usemtl")
            use_material(std::string(next_token(rest)));
        else if (keyword == "mtllib")
            read_mtllib(rest);
        // l/p/curve records carry nothing the renderer can show.
    }

    // `s off`, `s 0` and `s <group>`. A file that never says `s` keeps the old
    // behaviour of averaging a generated normal over every face that touches a
    // position, because that is what the writers who omit the record mean and
    // what applying OBJ's own `s off` default would have quietly faceted.
    //
    // Once a file does say `s`, it is obeyed: two faces in different groups no
    // longer share a generated normal, and `s off` shades each face flat. The
    // group only affects corners whose `f` record named no `vn`; an authored
    // normal always wins.
    void read_smoothing(std::string_view token) {
        seen_smoothing_record_ = true;
        if (token.empty() || token == "off" || token == "0") {
            flat_ = true;
            return;
        }
        std::uint64_t group = 0;
        const auto result =
            std::from_chars(token.data(), token.data() + token.size(), group);
        if (result.ec != std::errc{} ||
            result.ptr != token.data() + token.size()) {
            // An unparseable group is a malformed record, not a malformed
            // file: the safe reading is the one that merges nothing it should
            // not.
            flat_ = true;
            return;
        }
        flat_ = false;
        current_group_ = intern_group(group);
    }

    // File group numbers and the fresh ids handed to flat faces are drawn from
    // one counter, so a `s off` face can never collide with a real group.
    std::uint32_t intern_group(std::uint64_t group) {
        const auto found = group_ids_.find(group);
        if (found != group_ids_.end())
            return found->second;
        const auto id = next_group_++;
        group_ids_.emplace(group, id);
        return id;
    }

    // `v x y z [w]` and the Blender vertex-colour form `v x y z r g b` are
    // both accepted; only the position is kept. The transactional reader
    // rejects both trailing forms, which is why a coloured export used to fail
    // to open at all.
    void read_position(std::string_view rest, std::size_t number) {
        if (positions_.size() >= limits_.max_positions)
            throw std::runtime_error("OBJ exceeds position limit");
        const auto x = next_token(rest), y = next_token(rest),
                   z = next_token(rest);
        positions_.push_back({need_float(x, number), need_float(y, number),
                              need_float(z, number)});
    }

    void read_texcoord(std::string_view rest, std::size_t number) {
        if (texcoords_.size() >= limits_.max_texcoords)
            throw std::runtime_error("OBJ exceeds texture coordinate limit");
        const auto u = next_token(rest), v = next_token(rest);
        // `vt u` with no v is legal; the missing coordinate is zero, not an
        // error.
        float second = 0.0F;
        if (!v.empty())
            second = need_float(v, number);
        texcoords_.push_back({need_float(u, number), second});
    }

    void read_normal(std::string_view rest, std::size_t number) {
        if (normals_.size() >= limits_.max_normals)
            throw std::runtime_error("OBJ exceeds normal limit");
        const auto x = next_token(rest), y = next_token(rest),
                   z = next_token(rest);
        normals_.push_back({need_float(x, number), need_float(y, number),
                            need_float(z, number)});
    }

    void read_face(std::string_view rest, std::size_t number) {
        face_.clear();
        head_.resize(positions_.size(), kNoRef);
        // Resolved once per face: a flat face wants an id nothing else shares.
        face_group_ = !seen_smoothing_record_
                          ? 0U
                          : (flat_ ? next_group_++ : current_group_);
        for (auto token = next_token(rest); !token.empty();
             token = next_token(rest)) {
            if (face_.size() >= limits_.max_face_corners)
                throw std::runtime_error("OBJ exceeds face corner limit");
            face_.push_back(corner_vertex(token, number));
        }
        if (face_.size() < 3)
            malformed(number, "face requires at least 3 vertices");
        const std::size_t added = face_.size() - 2;
        if (added > limits_.max_triangles - triangles_)
            throw std::runtime_error("OBJ exceeds triangle limit");
        triangles_ += added;
        auto &bucket = bucket_for(current_slot_);
        for (std::size_t i = 1; i + 1 < face_.size(); ++i)
            bucket.insert(bucket.end(), {face_[0], face_[i], face_[i + 1]});
    }

    // A corner is `v`, `v/vt`, `v/vt/vn` or `v//vn`. Each distinct triple is
    // its own PreviewVertex: two triples over one position is how OBJ spells a
    // UV seam, and merging them would erase the seam the painter needs.
    std::uint32_t corner_vertex(std::string_view token, std::size_t number) {
        const auto first = token.find('/');
        const auto position =
            parse_ref(token.substr(0, first), positions_.size(), number);
        std::uint32_t texcoord = kNoRef, direction = kNoRef;
        if (first != std::string_view::npos) {
            const auto tail = token.substr(first + 1);
            const auto second = tail.find('/');
            const auto uv = tail.substr(0, second);
            if (!uv.empty())
                texcoord = parse_ref(uv, texcoords_.size(), number);
            if (second != std::string_view::npos) {
                const auto normal_token = tail.substr(second + 1);
                if (normal_token.find('/') != std::string_view::npos)
                    malformed(number, "malformed face corner");
                if (!normal_token.empty())
                    direction =
                        parse_ref(normal_token, normals_.size(), number);
            }
        }
        // The smoothing group is part of a corner's identity only where the
        // normal will be generated: with an authored vn the group says
        // nothing, and splitting on it there would duplicate vertices for no
        // visible difference.
        const auto group = direction == kNoRef ? face_group_ : 0U;
        for (auto corner = head_[position]; corner != kNoRef;
             corner = corners_[corner].next)
            if (corners_[corner].texcoord == texcoord &&
                corners_[corner].normal == direction &&
                corners_[corner].smoothing == group)
                return corner;
        if (out_.vertices.size() >= kNoRef)
            throw std::runtime_error("OBJ exceeds indexable vertex limit");
        const auto index = static_cast<std::uint32_t>(out_.vertices.size());
        PreviewVertex vertex{};
        vertex.position = positions_[position];
        if (texcoord != kNoRef) {
            vertex.u = texcoords_[texcoord][0];
            vertex.v = texcoords_[texcoord][1];
        }
        if (direction != kNoRef) {
            const auto &n = normals_[direction];
            const float length = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
            vertex.normal =
                length > 0.0F ? Vec3{n.x / length, n.y / length, n.z / length}
                              : Vec3{};
        }
        out_.vertices.push_back(vertex);
        needs_normal_.push_back(direction == kNoRef ? std::uint8_t{1}
                                                    : std::uint8_t{0});
        missing_normals_ = missing_normals_ || direction == kNoRef;
        corners_.push_back({texcoord, direction, group, head_[position]});
        head_[position] = index;
        return index;
    }

    // Face normals accumulated per vertex, and only into vertices whose corner
    // named no vn, so a file that gives normals for part of itself keeps them.
    void generate_missing_normals() {
        if (!missing_normals_)
            return;
        for (std::size_t i = 0; i + 2 < out_.indices.size(); i += 3) {
            const auto ia = out_.indices[i], ib = out_.indices[i + 1],
                       ic = out_.indices[i + 2];
            const auto &a = out_.vertices[ia].position;
            const auto &b = out_.vertices[ib].position;
            const auto &c = out_.vertices[ic].position;
            const Vec3 e0{b.x - a.x, b.y - a.y, b.z - a.z},
                e1{c.x - a.x, c.y - a.y, c.z - a.z};
            const Vec3 n{e0.y * e1.z - e0.z * e1.y, e0.z * e1.x - e0.x * e1.z,
                         e0.x * e1.y - e0.y * e1.x};
            for (const auto index : {ia, ib, ic}) {
                if (!needs_normal_[index])
                    continue;
                out_.vertices[index].normal.x += n.x;
                out_.vertices[index].normal.y += n.y;
                out_.vertices[index].normal.z += n.z;
            }
        }
        for (std::size_t i = 0; i < out_.vertices.size(); ++i) {
            if (!needs_normal_[i])
                continue;
            auto &n = out_.vertices[i].normal;
            const float length = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
            n = length > 0.0F ? Vec3{n.x / length, n.y / length, n.z / length}
                              : Vec3{0.0F, 1.0F, 0.0F};
        }
    }

    std::vector<std::uint32_t> &bucket_for(std::uint32_t slot) {
        if (pending_.size() <= slot)
            pending_.resize(static_cast<std::size_t>(slot) + 1U);
        auto &bucket = pending_[slot];
        if (bucket.empty())
            pending_order_.push_back(slot);
        return bucket;
    }

    void begin_object(std::string name) {
        if (name.empty())
            name = "Object";
        seen_object_record_ = true;
        // An `o` before any face just names the object that is already open,
        // so a file whose first record is `o` does not leave an empty entry
        // behind it.
        if (pending_order_.empty() && out_.objects.back().parent < 0) {
            out_.objects.back().name = std::move(name);
            root_ = static_cast<std::int32_t>(out_.objects.size()) - 1;
            return;
        }
        flush_object();
        root_ = static_cast<std::int32_t>(out_.objects.size());
        PreviewObject object;
        object.name = std::move(name);
        out_.objects.push_back(std::move(object));
    }

    // `g` names a group, which is not an object. Writers use it two ways: as
    // the only structure in a file that never says `o`, and as a subdivision
    // of an `o`. Both are kept -- the first as a top-level object, the second
    // as a child of the object it appeared under, which is what
    // PreviewObject::parent is for. A `g` that merely repeats the enclosing
    // object's name adds no structure and is ignored, because several
    // exporters emit `o Cube` and `g Cube` together.
    void begin_group(std::string name) {
        if (name.empty())
            name = "Group";
        if (!seen_object_record_) {
            begin_object(std::move(name));
            // begin_object records that the file named an object; a `g` has
            // not, so a later `o` still gets to claim the top level.
            seen_object_record_ = false;
            return;
        }
        if (root_ >= 0 &&
            out_.objects[static_cast<std::size_t>(root_)].name == name)
            return;
        flush_object();
        PreviewObject object;
        object.name = std::move(name);
        object.parent = root_;
        out_.objects.push_back(std::move(object));
    }

    // Indices are bucketed per material and concatenated here, so an object
    // that interleaves `usemtl` still becomes one draw per material rather
    // than one per run, and every object owns a contiguous span of draws for
    // the outliner.
    void flush_object() {
        auto &object = out_.objects.back();
        object.first_draw = static_cast<std::uint32_t>(out_.draws.size());
        for (const auto slot : pending_order_) {
            auto &bucket = pending_[slot];
            if (bucket.empty())
                continue;
            PreviewDraw draw = material_proto(slot);
            draw.first_index = static_cast<std::uint32_t>(out_.indices.size());
            draw.index_count = static_cast<std::uint32_t>(bucket.size());
            out_.indices.insert(out_.indices.end(), bucket.begin(),
                                bucket.end());
            out_.draws.push_back(draw);
            std::vector<std::uint32_t>{}.swap(bucket);
        }
        object.draw_count =
            static_cast<std::uint32_t>(out_.draws.size()) - object.first_draw;
        object.type = object.draw_count > 0 ? PreviewObjectType::mesh
                                            : PreviewObjectType::empty;
        pending_order_.clear();
    }

    void use_material(std::string name) {
        if (name.empty()) {
            current_slot_ = 0;
            return;
        }
        if (const auto found = slot_of_.find(name); found != slot_of_.end()) {
            current_slot_ = found->second;
            return;
        }
        if (slot_names_.size() > limits_.max_materials)
            throw std::runtime_error("OBJ exceeds material limit");
        current_slot_ = static_cast<std::uint32_t>(slot_names_.size());
        slot_of_.emplace(name, current_slot_);
        slot_names_.push_back(std::move(name));
        slot_protos_.emplace_back();
        slot_ready_.push_back(std::uint8_t{0});
    }

    // Built on first use, so a library defining fifty materials decodes
    // textures only for the handful the geometry actually references.
    const PreviewDraw &material_proto(std::uint32_t slot) {
        auto &proto = slot_protos_[slot];
        if (slot_ready_[slot])
            return proto;
        slot_ready_[slot] = std::uint8_t{1};
        if (slot == 0)
            return proto;
        const auto found = library_.find(slot_names_[slot]);
        if (found == library_.end()) {
            report_.warnings.push_back(
                "usemtl " + slot_names_[slot] +
                ": no such material, using the default");
            return proto;
        }
        const auto &material = found->second;
        ++report_.materials;
        proto.base_color = material.base_color;
        proto.roughness = material.roughness;
        proto.metallic =
            material.has_pm ? material.metallic
            : material.has_ks
                ? metallic_from_phong(material.base_color, material.specular)
                : 0.0F;
        for (std::size_t channel = 0; channel < kPreviewChannelCount;
             ++channel)
            if (!material.maps[channel].empty())
                proto.textures[channel] =
                    load_texture(material.maps[channel], slot_names_[slot]);
        return proto;
    }

    std::int32_t load_texture(const std::string &path,
                              const std::string &owner) {
        if (const auto cached = texture_cache_.find(path);
            cached != texture_cache_.end())
            return cached->second;
        const auto bytes = read_bounded(path, limits_.max_texture_bytes);
        int width = 0, height = 0, channels = 0;
        std::uint8_t *decoded =
            bytes.empty() ||
                    bytes.size() > static_cast<std::size_t>(
                                       std::numeric_limits<int>::max())
                ? nullptr
                : stbi_load_from_memory(bytes.data(),
                                        static_cast<int>(bytes.size()), &width,
                                        &height, &channels, 4);
        if (!decoded || width <= 0 || height <= 0) {
            if (decoded)
                stbi_image_free(decoded);
            report_.warnings.push_back(owner + ": could not decode " + path);
            texture_cache_.emplace(path, -1);
            return -1;
        }
        auto w = static_cast<std::uint32_t>(width),
             h = static_cast<std::uint32_t>(height);
        std::vector<std::uint8_t> rgba(
            decoded, decoded + static_cast<std::size_t>(w) * h * 4U);
        stbi_image_free(decoded);
        box_downsample(rgba, w, h, limits_.max_texture_dim);
        flip_rows(rgba, w, h);
        const auto size = static_cast<std::uint64_t>(w) * h * 4ULL;
        if (size > limits_.max_texture_bytes - report_.texture_bytes) {
            report_.warnings.push_back(
                owner + ": texture budget exhausted, skipped " + path);
            texture_cache_.emplace(path, -1);
            return -1;
        }
        const auto index = static_cast<std::int32_t>(out_.textures.size());
        out_.textures.push_back(PreviewTexture{w, h, std::move(rgba)});
        ++report_.textures;
        report_.texture_bytes += size;
        texture_cache_.emplace(path, index);
        return index;
    }

    // One `mtllib` line may name several libraries, and a name may contain
    // spaces. Each is tried whole first, then token by token, which is what
    // every other reader ends up doing because the format gives no way to tell
    // the two apart.
    void read_mtllib(std::string_view rest) {
        if (base_dir_.empty())
            return;
        std::vector<std::string_view> tokens;
        for (auto token = next_token(rest); !token.empty();
             token = next_token(rest))
            tokens.push_back(token);
        if (tokens.empty())
            return;
        std::string joined;
        for (const auto token : tokens) {
            if (!joined.empty())
                joined += ' ';
            joined += token;
        }
        // A name with spaces resolves as a whole; otherwise each token is a
        // library.
        if (tokens.size() > 1 && !resolve_map(base_dir_, joined).empty()) {
            (void)load_mtl(joined);
            return;
        }
        for (const auto token : tokens)
            (void)load_mtl(std::string(token));
    }

    // Non-fatal by design: a missing or broken library costs the materials,
    // not the geometry, because an OBJ that will not open is worse than a grey
    // one.
    bool load_mtl(const std::string &name) {
        const auto path = resolve_map(base_dir_, name);
        if (path.empty()) {
            report_.warnings.push_back("mtllib " + name +
                                       ": not found beside the OBJ");
            return false;
        }
        if (!loaded_libraries_.insert(path.string()).second)
            return true;
        const auto bytes = read_bounded(path, limits_.max_mtl_bytes);
        if (bytes.empty()) {
            report_.warnings.push_back("mtllib " + name +
                                       ": unreadable or over the size limit");
            return false;
        }
        const auto dir = path.parent_path();
        std::string_view source(reinterpret_cast<const char *>(bytes.data()),
                                bytes.size());
        MtlMaterial *current = nullptr;
        float exponent = 0.0F;
        bool has_ns = false;
        const auto finish = [&] {
            // Pr wins over Ns: it is the PBR extension and says what it means,
            // while Ns is a Phong exponent that only approximates the same
            // thing.
            if (current && has_ns && !current->has_pr)
                current->roughness = roughness_from_exponent(exponent);
            has_ns = false;
        };
        while (!source.empty()) {
            const auto break_at = source.find('\n');
            auto line = break_at == std::string_view::npos
                            ? source
                            : source.substr(0, break_at);
            source = break_at == std::string_view::npos
                         ? std::string_view{}
                         : source.substr(break_at + 1);
            const auto keyword = next_token(line);
            if (keyword.empty() || keyword.front() == '#')
                continue;
            if (keyword == "newmtl") {
                finish();
                auto material_name = std::string(next_token(line));
                if (library_.size() >= limits_.max_materials) {
                    report_.warnings.push_back(
                        "mtllib " + name +
                        ": material limit reached, rest ignored");
                    break;
                }
                current = &library_[std::move(material_name)];
                *current = MtlMaterial{};
                continue;
            }
            if (!current)
                continue;
            const auto scalar = [&](float &out) {
                float value{};
                if (try_float(next_token(line), value)) {
                    out = value;
                    return true;
                }
                return false;
            };
            const auto color = [&](Vec3 &out) {
                float r{}, g{}, b{};
                if (!try_float(next_token(line), r))
                    return false;
                // `Kd 0.5` is legal shorthand for a grey; the tail is
                // optional.
                if (!try_float(next_token(line), g)) {
                    out = {r, r, r};
                    return true;
                }
                if (!try_float(next_token(line), b))
                    return false;
                out = {r, g, b};
                return true;
            };
            if (keyword == "Kd")
                (void)color(current->base_color);
            else if (keyword == "Ks")
                current->has_ks = color(current->specular);
            else if (keyword == "Ns")
                has_ns = scalar(exponent);
            else if (keyword == "Pr")
                current->has_pr = scalar(current->roughness);
            else if (keyword == "Pm")
                current->has_pm = scalar(current->metallic);
            else if (keyword == "map_Kd")
                set_map(*current, kChBase, dir, line, name);
            else if (keyword == "map_Pr")
                set_map(*current, kChRoughness, dir, line, name);
            else if (keyword == "map_Pm")
                set_map(*current, kChMetallic, dir, line, name);
            else if (keyword == "map_Ke")
                set_map(*current, kChEmissive, dir, line, name);
            // Blender writes normal maps as `map_Bump`, and `norm` is the PBR
            // extension's spelling, so all three feed the normal slot. Slot 4
            // (height) stays empty for the painter rather than guessing which
            // of the three a given exporter meant as displacement.
            else if (keyword == "map_Bump" || keyword == "map_bump" ||
                     keyword == "bump" || keyword == "norm")
                set_map(*current, kChNormal, dir, line, name);
        }
        finish();
        return true;
    }

    void set_map(MtlMaterial &material, std::size_t channel,
                 const std::filesystem::path &dir, std::string_view rest,
                 const std::string &library) {
        const auto filename = map_filename(rest);
        if (filename.empty())
            return;
        const auto path = resolve_map(dir, filename);
        if (path.empty()) {
            report_.warnings.push_back("mtllib " + library +
                                       ": texture not found, " + filename);
            return;
        }
        material.maps[channel] = path.string();
    }

    struct Corner {
        std::uint32_t texcoord{}, normal{}, smoothing{}, next{};
    };

    std::filesystem::path base_dir_;
    ObjLimits limits_;
    ObjImportReport &report_;
    PreviewScene out_;
    std::vector<Vec3> positions_, normals_;
    std::vector<std::array<float, 2>> texcoords_;
    // Per position, the head of a chain through corners_, which runs parallel
    // to out_.vertices. A hash of the (v, vt, vn) triple would do the same
    // job; the chain wins because the triples that can collide all share a
    // position, so each list is a handful of entries long even on a
    // million-vertex file.
    std::vector<std::uint32_t> head_;
    std::vector<Corner> corners_;
    std::vector<std::uint8_t> needs_normal_;
    std::vector<std::uint32_t> face_;
    std::vector<std::vector<std::uint32_t>> pending_;
    std::vector<std::uint32_t> pending_order_;
    std::unordered_map<std::string, MtlMaterial> library_;
    std::unordered_set<std::string> loaded_libraries_;
    std::map<std::string, std::int32_t> texture_cache_;
    std::unordered_map<std::string, std::uint32_t> slot_of_;
    std::vector<std::string> slot_names_;
    std::vector<PreviewDraw> slot_protos_;
    std::vector<std::uint8_t> slot_ready_;
    std::uint32_t current_slot_{};
    std::size_t triangles_{};
    // Interned smoothing groups. Id 0 means "the file said nothing about
    // smoothing"; every other id comes from next_group_, shared between real
    // groups and the fresh id each `s off` face is given.
    std::unordered_map<std::uint64_t, std::uint32_t> group_ids_;
    std::uint32_t next_group_{1};
    std::uint32_t current_group_{};
    std::uint32_t face_group_{};
    std::int32_t root_{-1};
    bool flat_{};
    bool seen_smoothing_record_{};
    bool missing_normals_{};
    bool seen_object_record_{};
};

} // namespace

PreviewScene import_obj_preview_source(std::string_view source,
                                       const std::filesystem::path &base_dir,
                                       std::string name,
                                       const ObjLimits &limits,
                                       ObjImportReport *report) {
    if (source.size() > limits.max_bytes)
        throw std::runtime_error("OBJ exceeds byte limit");
    ObjImportReport local;
    PreviewImporter importer(base_dir, std::move(name), limits,
                             report ? *report : local);
    MemoryLineReader lines(source, limits);
    return importer.run(lines);
}

PreviewScene import_obj_preview_stream(std::istream &input,
                                       const std::filesystem::path &base_dir,
                                       std::string name,
                                       const ObjLimits &limits,
                                       ObjImportReport *report) {
    ObjImportReport local;
    PreviewImporter importer(base_dir, std::move(name), limits,
                             report ? *report : local);
    StreamLineReader lines(input, limits);
    return importer.run(lines);
}

PreviewScene import_obj_preview(const std::filesystem::path &path,
                                const ObjLimits &limits,
                                ObjImportReport *report) {
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error)
        throw std::runtime_error("cannot stat OBJ file: " + path.string());
    if (size > limits.max_bytes)
        throw std::runtime_error("OBJ exceeds byte limit");
    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw std::runtime_error("cannot open OBJ file: " + path.string());
    auto dir = path.parent_path();
    if (dir.empty())
        dir = ".";
    // Streamed rather than slurped: a 400MiB sculpt export used to cost its
    // own size in resident bytes before a single vertex had been parsed.
    return import_obj_preview_stream(input, dir, path.stem().string(), limits,
                                     report);
}

} // namespace dcc
