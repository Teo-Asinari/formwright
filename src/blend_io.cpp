// .blend import. See include/dcc/blend_io.hpp for what is carried over and
// src/blend_file.hpp for how the container is read.
//
// Blender is Z-up and formwright is Y-up: (x, y, z) becomes (x, z, -y), the
// same turn scripts/export_blender_preview.py makes. Geometry is baked to
// world space, as the glTF import does.

#include "dcc/blend_io.hpp"

#include "blend_file.hpp"
#include "blend_impasto.hpp"
#include "stb_image.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <numeric>
#include <optional>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace dcc {
namespace {

using blend::BlendFile;
using blend::Block;
using blend::View;

// CustomData layer types (DNA_customdata_types.h).
constexpr int kCdInt32 = 11;
constexpr int kCdCustomNormal = 41;
constexpr int kCdInt32Pair = 46;
constexpr int kCdFloat3 = 48;
constexpr int kCdFloat2 = 49;
constexpr int kCdBool = 50;
// AttrType, the 5.x attribute storage's own numbering.
constexpr int kAttrBool = 0;
constexpr int kAttrInt32 = 3;
constexpr int kAttrInt32Pair = 4;
constexpr int kAttrFloat2 = 6;
constexpr int kAttrFloat3 = 7;

enum class Domain : std::uint8_t { point = 0, edge = 1, face = 2, corner = 3 };

// Object, light and camera enums.
constexpr int kObEmpty = 0, kObMesh = 1, kObLight = 10, kObCamera = 11;
constexpr int kHideViewport = 1, kHideRender = 4;
constexpr int kBaseHidden = 1 << 8;
constexpr int kLayerExclude = 1 << 4, kLayerHide = 1 << 7;
constexpr int kCollectionHideViewport = 1, kCollectionHideRender = 1 << 3;
constexpr int kDupliCollection = 1 << 8;
constexpr int kLightPoint = 0, kLightSun = 1, kLightSpot = 2, kLightArea = 4;
constexpr int kNodeDoOutput = 1 << 6;

// Row-major 4x4.
struct Mat4 {
    std::array<double, 16> m{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    double &operator()(int r, int c) {
        return m[static_cast<std::size_t>(r * 4 + c)];
    }
    double operator()(int r, int c) const {
        return m[static_cast<std::size_t>(r * 4 + c)];
    }
    Mat4 operator*(const Mat4 &o) const {
        Mat4 out;
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c) {
                double sum = 0.0;
                for (int k = 0; k < 4; ++k)
                    sum += (*this)(r, k) * o(k, c);
                out(r, c) = sum;
            }
        return out;
    }
    [[nodiscard]] std::array<double, 3> point(const double *p) const {
        std::array<double, 3> out{};
        for (int r = 0; r < 3; ++r)
            out[static_cast<std::size_t>(r)] =
                (*this)(r, 0) * p[0] + (*this)(r, 1) * p[1] +
                (*this)(r, 2) * p[2] + (*this)(r, 3);
        return out;
    }
    [[nodiscard]] std::array<double, 3> vector(const double *v) const {
        std::array<double, 3> out{};
        for (int r = 0; r < 3; ++r)
            out[static_cast<std::size_t>(r)] = (*this)(r, 0) * v[0] +
                                               (*this)(r, 1) * v[1] +
                                               (*this)(r, 2) * v[2];
        return out;
    }
    [[nodiscard]] double det3() const {
        const auto &a = *this;
        return a(0, 0) * (a(1, 1) * a(2, 2) - a(1, 2) * a(2, 1)) -
               a(0, 1) * (a(1, 0) * a(2, 2) - a(1, 2) * a(2, 0)) +
               a(0, 2) * (a(1, 0) * a(2, 1) - a(1, 1) * a(2, 0));
    }
    // Inverse transpose of the 3x3 part, for normals.
    [[nodiscard]] Mat4 normal_matrix() const {
        const auto &a = *this;
        Mat4 out;
        out(0, 0) = a(1, 1) * a(2, 2) - a(1, 2) * a(2, 1);
        out(0, 1) = a(1, 2) * a(2, 0) - a(1, 0) * a(2, 2);
        out(0, 2) = a(1, 0) * a(2, 1) - a(1, 1) * a(2, 0);
        out(1, 0) = a(0, 2) * a(2, 1) - a(0, 1) * a(2, 2);
        out(1, 1) = a(0, 0) * a(2, 2) - a(0, 2) * a(2, 0);
        out(1, 2) = a(0, 1) * a(2, 0) - a(0, 0) * a(2, 1);
        out(2, 0) = a(0, 1) * a(1, 2) - a(0, 2) * a(1, 1);
        out(2, 1) = a(0, 2) * a(1, 0) - a(0, 0) * a(1, 2);
        out(2, 2) = a(0, 0) * a(1, 1) - a(0, 1) * a(1, 0);
        return out; // cofactors: the inverse transpose up to scale
    }
};

Mat4 axis_rotation(int axis, double angle) {
    Mat4 r;
    const double c = std::cos(angle), s = std::sin(angle);
    const int a = (axis + 1) % 3, b = (axis + 2) % 3;
    r(a, a) = c;
    r(a, b) = -s;
    r(b, a) = s;
    r(b, b) = c;
    return r;
}

// Blender's rotmode 1..6 is XYZ, XZY, YXZ, YZX, ZXY, ZYX: the first axis is
// applied first, so the matrix is the reverse product.
Mat4 euler(const View &ob, std::string_view field, int mode) {
    static constexpr std::array<std::array<int, 3>, 6> kOrders{
        {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}}};
    const auto &order = kOrders[static_cast<std::size_t>(mode - 1)];
    Mat4 out;
    for (const int axis : order)
        out =
            axis_rotation(axis, ob.f(field, static_cast<std::size_t>(axis))) *
            out;
    return out;
}

Mat4 quaternion(double w, double x, double y, double z) {
    const double n = std::sqrt(w * w + x * x + y * y + z * z);
    Mat4 r;
    if (n < 1e-12)
        return r;
    w /= n, x /= n, y /= n, z /= n;
    r(0, 0) = 1 - 2 * (y * y + z * z);
    r(0, 1) = 2 * (x * y - w * z);
    r(0, 2) = 2 * (x * z + w * y);
    r(1, 0) = 2 * (x * y + w * z);
    r(1, 1) = 1 - 2 * (x * x + z * z);
    r(1, 2) = 2 * (y * z - w * x);
    r(2, 0) = 2 * (x * z - w * y);
    r(2, 1) = 2 * (y * z + w * x);
    r(2, 2) = 1 - 2 * (x * x + y * y);
    return r;
}

Mat4 axis_angle(const View &ob, std::string_view axis,
                std::string_view angle) {
    const double a = ob.f(angle), x = ob.f(axis, 0), y = ob.f(axis, 1),
                 z = ob.f(axis, 2);
    const double n = std::sqrt(x * x + y * y + z * z);
    if (n < 1e-12)
        return {};
    const double s = std::sin(a / 2) / n;
    return quaternion(std::cos(a / 2), x * s, y * s, z * s);
}

// BKE_object_to_mat4: translation, then delta and plain rotation, then scale.
Mat4 local_matrix(const View &ob) {
    const auto mode = static_cast<int>(ob.i("rotmode"));
    Mat4 rot;
    if (mode >= 1 && mode <= 6)
        rot = euler(ob, "drot", mode) * euler(ob, "rot", mode);
    else if (mode == -1)
        rot = axis_angle(ob, "drotAxis", "drotAngle") *
              axis_angle(ob, "rotAxis", "rotAngle");
    else
        rot = quaternion(ob.f("dquat", 0, 1.F), ob.f("dquat", 1),
                         ob.f("dquat", 2), ob.f("dquat", 3)) *
              quaternion(ob.f("quat", 0, 1.F), ob.f("quat", 1),
                         ob.f("quat", 2), ob.f("quat", 3));
    Mat4 out = rot;
    for (int c = 0; c < 3; ++c) {
        const auto k = static_cast<std::size_t>(c);
        // dsize was the delta scale before 2.70 made it multiplicative.
        const double scale = ob.f("size", k, 1.F) *
                             (ob.has("dscale") ? ob.f("dscale", k, 1.F)
                                               : 1.0 + ob.f("dsize", k, 0.F));
        for (int r = 0; r < 3; ++r)
            out(r, c) *= scale;
        out(c, 3) = ob.f("loc", k) + ob.f("dloc", k);
    }
    return out;
}

// Blender stores float[4][4] column by column.
Mat4 stored_matrix(const View &ob, std::string_view field) {
    Mat4 out;
    if (!ob.has(field))
        return out;
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            out(r, c) = ob.f(field, static_cast<std::size_t>(c * 4 + r));
    return out;
}

Vec3 y_up(const std::array<double, 3> &v) {
    return {static_cast<float>(v[0]), static_cast<float>(v[2]),
            static_cast<float>(-v[1])};
}

Vec3 normalized(Vec3 v, Vec3 fallback) {
    const float n = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if (!(n > 1e-20F))
        return fallback;
    return {v.x / n, v.y / n, v.z / n};
}

// Display colours are gamma-2.2 coded (see path_trace_scene.cpp); Blender's
// socket values are linear.
float coded(double linear) {
    return static_cast<float>(
        std::pow(std::clamp(linear, 0.0, 1.0), 1.0 / 2.2));
}

std::string id_name(const View &id_owner) {
    const auto name = id_owner.sub("id").str("name");
    return name.size() > 2 ? name.substr(2) : name;
}

// The same downscale and row flip the glTF and OBJ readers apply; see
// gltf_io.cpp for why.
void box_downsample(std::vector<std::uint8_t> &rgba, std::uint32_t &width,
                    std::uint32_t &height, std::uint32_t limit) {
    while (width > limit || height > limit) {
        const std::uint32_t nw = std::max(1U, width / 2);
        const std::uint32_t nh = std::max(1U, height / 2);
        std::vector<std::uint8_t> out(std::size_t{nw} * nh * 4U);
        for (std::uint32_t y = 0; y < nh; ++y)
            for (std::uint32_t x = 0; x < nw; ++x)
                for (std::uint32_t c = 0; c < 4U; ++c) {
                    std::uint32_t sum = 0;
                    for (std::uint32_t k = 0; k < 4U; ++k) {
                        const auto px = std::min(x * 2U + (k & 1U), width - 1);
                        const auto py =
                            std::min(y * 2U + (k >> 1U), height - 1);
                        sum += rgba[(std::size_t{py} * width + px) * 4U + c];
                    }
                    out[(std::size_t{y} * nw + x) * 4U + c] =
                        static_cast<std::uint8_t>((sum + 2U) / 4U);
                }
        rgba.swap(out);
        width = nw;
        height = nh;
    }
}

void flip_rows(std::vector<std::uint8_t> &rgba, std::uint32_t width,
               std::uint32_t height) {
    const std::size_t stride = std::size_t{width} * 4U;
    for (std::uint32_t y = 0; y < height / 2U; ++y)
        std::swap_ranges(
            rgba.begin() +
                static_cast<std::ptrdiff_t>(std::size_t{y} * stride),
            rgba.begin() +
                static_cast<std::ptrdiff_t>(std::size_t{y + 1} * stride),
            rgba.begin() + static_cast<std::ptrdiff_t>(
                               std::size_t{height - 1 - y} * stride));
}

std::vector<std::uint8_t> read_file(const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return {};
    return {std::istreambuf_iterator<char>(in),
            std::istreambuf_iterator<char>()};
}

std::string c_string(std::span<const std::uint8_t> bytes) {
    if (bytes.empty())
        return {};
    const auto *begin = reinterpret_cast<const char *>(bytes.data());
    return {begin, strnlen(begin, bytes.size())};
}

// One mesh attribute's array, from CustomData (up to 5.x) or the 5.x
// attribute storage. `single` holds one value for every element.
struct Attr {
    std::span<const std::uint8_t> bytes;
    bool single{};
    template <class T> [[nodiscard]] T get(std::size_t i) const {
        T value{};
        std::memcpy(&value, bytes.data() + (single ? 0 : i) * sizeof(T),
                    sizeof(T));
        return value;
    }
};

class MeshAttributes {
  public:
    MeshAttributes(const BlendFile &file, const View &mesh)
        : file_(file), mesh_(mesh) {}

    // Looks the attribute up by name and type; checks it covers `count`
    // elements of `size` bytes.
    [[nodiscard]] std::optional<Attr> find(Domain domain,
                                           std::string_view name, int cd_type,
                                           int attr_type, std::size_t size,
                                           std::size_t count) const {
        for (const auto &layer : layers(domain))
            if (layer.i("type") == cd_type && layer.str("name") == name)
                return checked(
                    {file_.bytes_at(layer.ptr("data"), mesh_.block())}, size,
                    count);
        for (const auto &attr : stored())
            if (attr.domain == domain && attr.type == attr_type &&
                attr.name == name)
                return checked(attr.data, size, count);
        return std::nullopt;
    }

    // The bytes of the first layer of a type, for the legacy structs.
    [[nodiscard]] std::span<const std::uint8_t> first_of(Domain domain,
                                                         int cd_type) const {
        for (const auto &layer : layers(domain))
            if (layer.i("type") == cd_type)
                return file_.bytes_at(layer.ptr("data"), mesh_.block());
        return {};
    }

    // The layer of a type flagged for rendering (legacy UVs).
    [[nodiscard]] std::span<const std::uint8_t>
    render_layer(Domain domain, int cd_type) const {
        std::vector<View> of_type;
        for (const auto &layer : layers(domain))
            if (layer.i("type") == cd_type)
                of_type.push_back(layer);
        if (of_type.empty())
            return {};
        const auto k = static_cast<std::size_t>(
            std::max<std::int64_t>(0, of_type.front().i("active_rnd")));
        const auto &layer = of_type[std::min(k, of_type.size() - 1)];
        return file_.bytes_at(layer.ptr("data"), mesh_.block());
    }

    [[nodiscard]] bool has_type(Domain domain, int cd_type) const {
        const auto all = layers(domain);
        return std::any_of(all.begin(), all.end(), [&](const View &layer) {
            return layer.i("type") == cd_type;
        });
    }

    // The UV map a render uses: the mesh's named default in 5.x, else the
    // CustomData layer flagged active for rendering.
    [[nodiscard]] std::optional<Attr> uv(std::size_t corners) const {
        std::vector<std::string> names;
        std::string chosen = c_string(file_.bytes_at(
            mesh_.ptr("default_uv_map_attribute"), mesh_.block()));
        const auto all = layers(Domain::corner);
        for (const auto &layer : all)
            if (layer.i("type") == kCdFloat2 && !layer.str("name").empty() &&
                layer.str("name")[0] != '.')
                names.push_back(layer.str("name"));
        for (const auto &attr : stored())
            if (attr.domain == Domain::corner && attr.type == kAttrFloat2 &&
                !attr.name.empty() && attr.name[0] != '.')
                names.push_back(attr.name);
        if (names.empty())
            return std::nullopt;
        if (std::find(names.begin(), names.end(), chosen) == names.end()) {
            chosen = names.front();
            for (const auto &layer : all)
                if (layer.i("type") == kCdFloat2) {
                    const auto k = static_cast<std::size_t>(
                        std::max<std::int64_t>(0, layer.i("active_rnd")));
                    if (k < names.size())
                        chosen = names[k];
                    break;
                }
        }
        return find(Domain::corner, chosen, kCdFloat2, kAttrFloat2, 8,
                    corners);
    }

  private:
    struct Stored {
        std::string name;
        Domain domain{};
        std::int64_t type{};
        Attr data;
    };

    static std::optional<Attr> checked(Attr attr, std::size_t size,
                                       std::size_t count) {
        const std::size_t need = attr.single ? size : size * count;
        if (attr.bytes.size() < need)
            return std::nullopt;
        return attr;
    }

    [[nodiscard]] std::vector<View> layers(Domain domain) const {
        static constexpr std::array<std::string_view, 4> kNames{
            "vdata", "edata", "pdata", "ldata"};
        const auto data = mesh_.sub(kNames[static_cast<std::size_t>(domain)]);
        const Block *block = file_.find(data.ptr("layers"), mesh_.block());
        std::vector<View> out;
        if (!block)
            return out;
        const auto first = file_.view_as(*block, "CustomDataLayer");
        for (std::int64_t k = 0; first && k < data.i("totlayer"); ++k)
            if (const auto layer = first.at(static_cast<std::size_t>(k)))
                out.push_back(layer);
        return out;
    }

    [[nodiscard]] std::vector<Stored> stored() const {
        std::vector<Stored> out;
        const auto storage = mesh_.sub("attribute_storage");
        const Block *block =
            file_.find(storage.ptr("dna_attributes"), mesh_.block());
        if (!block)
            return out;
        const auto first = file_.view_as(*block, "Attribute");
        const auto count = storage.i("dna_attributes_num");
        for (std::int64_t k = 0; first && k < count; ++k) {
            const auto attr = first.at(static_cast<std::size_t>(k));
            if (!attr)
                break;
            Stored s;
            s.name = c_string(file_.bytes_at(attr.ptr("name"), mesh_.block()));
            s.domain = static_cast<Domain>(attr.i("domain"));
            s.type = attr.i("data_type");
            const Block *holder = file_.find(attr.ptr("data"), mesh_.block());
            const bool single = attr.i("storage_type") == 1;
            const auto array =
                holder ? file_.view_as(*holder, single ? "AttributeSingle"
                                                       : "AttributeArray")
                       : View{};
            s.data.bytes = file_.bytes_at(array.ptr("data"), mesh_.block());
            s.data.single = single || array.i("is_single") != 0;
            out.push_back(std::move(s));
        }
        return out;
    }

    const BlendFile &file_;
    View mesh_;
};

// A mesh's geometry in one layout, whichever layout the file used: the
// generic attributes of Blender 3.5 onwards, or the MVert/MPoly/MLoop
// structs that 3.x still writes for older versions to read.
struct MeshArrays {
    std::vector<std::array<float, 3>> positions;
    std::vector<std::int32_t> offsets; // faces + 1
    std::vector<std::int32_t> corner_verts;
    std::vector<std::int32_t> material_index; // empty: all slot 0
    std::vector<std::uint8_t> sharp_face;     // empty: all smooth
    std::vector<std::uint64_t> sharp_edges;   // edge_key of each
    std::vector<std::int32_t> corner_edges;   // per corner, or empty
    std::size_t edge_count{};
    std::vector<std::array<float, 2>> uv; // per corner, or empty
    std::vector<std::array<float, 3>> custom_normals;
    bool custom_normals_skipped{};
};

std::uint64_t edge_key(std::size_t a, std::size_t b) {
    return (std::uint64_t{std::min(a, b)} << 32U) | std::max(a, b);
}

template <class T> std::vector<T> copy_attr(const Attr &attr, std::size_t n) {
    std::vector<T> out(n);
    for (std::size_t i = 0; i < n; ++i)
        out[i] = attr.get<T>(i);
    return out;
}

std::optional<MeshArrays> read_generic(const BlendFile &file, const View &mesh,
                                       std::size_t verts, std::size_t faces,
                                       std::size_t corners) {
    const MeshAttributes attrs(file, mesh);
    const auto position = attrs.find(Domain::point, "position", kCdFloat3,
                                     kAttrFloat3, 12, verts);
    const auto corner_vert = attrs.find(Domain::corner, ".corner_vert",
                                        kCdInt32, kAttrInt32, 4, corners);
    const Attr offsets{
        file.bytes_at(mesh.ptr("poly_offset_indices"), mesh.block())};
    if (!position || !corner_vert || offsets.bytes.size() < (faces + 1) * 4)
        return std::nullopt;
    MeshArrays m;
    m.positions = copy_attr<std::array<float, 3>>(*position, verts);
    m.corner_verts = copy_attr<std::int32_t>(*corner_vert, corners);
    m.offsets = copy_attr<std::int32_t>(offsets, faces + 1);
    if (const auto a = attrs.find(Domain::face, "material_index", kCdInt32,
                                  kAttrInt32, 4, faces))
        m.material_index = copy_attr<std::int32_t>(*a, faces);
    if (const auto a = attrs.find(Domain::face, "sharp_face", kCdBool,
                                  kAttrBool, 1, faces))
        m.sharp_face = copy_attr<std::uint8_t>(*a, faces);
    const auto edges =
        static_cast<std::size_t>(std::max<std::int64_t>(0, mesh.i("totedge")));
    if (const auto a = attrs.find(Domain::corner, ".corner_edge", kCdInt32,
                                  kAttrInt32, 4, corners)) {
        m.corner_edges = copy_attr<std::int32_t>(*a, corners);
        m.edge_count = edges;
    }
    const auto edge_verts = attrs.find(Domain::edge, ".edge_verts",
                                       kCdInt32Pair, kAttrInt32Pair, 8, edges);
    const auto sharp =
        attrs.find(Domain::edge, "sharp_edge", kCdBool, kAttrBool, 1, edges);
    if (edge_verts && sharp)
        for (std::size_t e = 0; e < edges; ++e)
            if (sharp->get<std::uint8_t>(e) != 0) {
                const auto ev =
                    edge_verts->get<std::array<std::int32_t, 2>>(e);
                m.sharp_edges.push_back(
                    edge_key(static_cast<std::uint32_t>(ev[0]),
                             static_cast<std::uint32_t>(ev[1])));
            }
    if (const auto uv = attrs.uv(corners))
        m.uv = copy_attr<std::array<float, 2>>(*uv, corners);
    if (const auto n = attrs.find(Domain::corner, "custom_normal", kCdFloat3,
                                  kAttrFloat3, 12, corners))
        m.custom_normals = copy_attr<std::array<float, 3>>(*n, corners);
    else
        m.custom_normals_skipped =
            attrs.has_type(Domain::corner, kCdCustomNormal) ||
            attrs.find(Domain::corner, "custom_normal", -1, 2, 4, corners)
                .has_value();
    return m;
}

// Reads `field` of `count` structs laid out `def` apart in `bytes`.
template <class T>
std::vector<T>
strided(const BlendFile &file, std::span<const std::uint8_t> bytes,
        std::string_view type, std::string_view field, std::size_t count) {
    const auto *def = file.struct_def(type);
    const auto *f = def ? def->find(field) : nullptr;
    if (!f || f->size < sizeof(T) || bytes.size() < count * def->size)
        return {};
    std::vector<T> out(count);
    for (std::size_t i = 0; i < count; ++i)
        std::memcpy(&out[i], bytes.data() + i * def->size + f->offset,
                    sizeof(T));
    return out;
}

// NOLINTNEXTLINE(readability-function-size)
std::optional<MeshArrays> read_legacy(const BlendFile &file, const View &mesh,
                                      std::size_t verts, std::size_t faces,
                                      std::size_t corners) {
    constexpr int kCdMVert = 0, kCdMEdge = 3, kCdMLoopUv = 16, kCdMPoly = 25,
                  kCdMLoop = 26;
    constexpr std::uint16_t kEdgeSharp = 1U << 9U;
    constexpr std::uint8_t kPolySmooth = 1U;
    const MeshAttributes attrs(file, mesh);
    const auto layer = [&](Domain d, int type) {
        return attrs.first_of(d, type);
    };
    const auto mvert = layer(Domain::point, kCdMVert);
    const auto mpoly = layer(Domain::face, kCdMPoly);
    const auto mloop = layer(Domain::corner, kCdMLoop);
    MeshArrays m;
    m.positions =
        strided<std::array<float, 3>>(file, mvert, "MVert", "co", verts);
    m.corner_verts = strided<std::int32_t>(file, mloop, "MLoop", "v", corners);
    m.corner_edges = strided<std::int32_t>(file, mloop, "MLoop", "e", corners);
    m.edge_count =
        static_cast<std::size_t>(std::max<std::int64_t>(0, mesh.i("totedge")));
    const auto starts =
        strided<std::int32_t>(file, mpoly, "MPoly", "loopstart", faces);
    const auto sizes =
        strided<std::int32_t>(file, mpoly, "MPoly", "totloop", faces);
    if (m.positions.empty() || m.corner_verts.empty() || starts.empty() ||
        sizes.empty())
        return std::nullopt;
    // Offsets need faces stored in corner order, which Blender keeps.
    m.offsets.resize(faces + 1);
    for (std::size_t f = 0; f < faces; ++f)
        m.offsets[f] = starts[f];
    m.offsets[faces] = faces ? starts[faces - 1] + sizes[faces - 1] : 0;
    const auto mat_nr =
        strided<std::int16_t>(file, mpoly, "MPoly", "mat_nr", faces);
    m.material_index.assign(mat_nr.begin(), mat_nr.end());
    const auto flags =
        strided<std::uint8_t>(file, mpoly, "MPoly", "flag", faces);
    for (const auto flag : flags)
        m.sharp_face.push_back((flag & kPolySmooth) == 0 ? 1U : 0U);
    const auto edges =
        static_cast<std::size_t>(std::max<std::int64_t>(0, mesh.i("totedge")));
    const auto medge = layer(Domain::edge, kCdMEdge);
    const auto v1 = strided<std::int32_t>(file, medge, "MEdge", "v1", edges);
    const auto v2 = strided<std::int32_t>(file, medge, "MEdge", "v2", edges);
    const auto eflag =
        strided<std::uint16_t>(file, medge, "MEdge", "flag", edges);
    for (std::size_t e = 0; e < eflag.size() && e < v1.size() && e < v2.size();
         ++e)
        if ((eflag[e] & kEdgeSharp) != 0)
            m.sharp_edges.push_back(
                edge_key(static_cast<std::uint32_t>(v1[e]),
                         static_cast<std::uint32_t>(v2[e])));
    m.uv = strided<std::array<float, 2>>(
        file, attrs.render_layer(Domain::corner, kCdMLoopUv), "MLoopUV", "uv",
        corners);
    m.custom_normals_skipped = attrs.has_type(Domain::corner, kCdCustomNormal);
    return m;
}

// Splits one face into triangles, appending corner indices into `ring`
// (three per triangle, wound as the face is) to `out`. Triangles and quads,
// nearly every face in practice, take a path with no allocation; larger
// faces are ear-clipped in the face's plane.
// NOLINTNEXTLINE(readability-function-size)
void triangulate(std::span<const std::array<double, 3>> ring,
                 const std::array<double, 3> &normal,
                 std::vector<std::uint32_t> &out) {
    const std::size_t n = ring.size();
    if (n == 3) {
        out.insert(out.end(), {0U, 1U, 2U});
        return;
    }
    const auto facing = [&](std::size_t a, std::size_t b, std::size_t c) {
        const auto &p = ring[a], &q = ring[b], &r = ring[c];
        const double ux = q[0] - p[0], uy = q[1] - p[1], uz = q[2] - p[2];
        const double vx = r[0] - p[0], vy = r[1] - p[1], vz = r[2] - p[2];
        return (uy * vz - uz * vy) * normal[0] +
               (uz * vx - ux * vz) * normal[1] +
               (ux * vy - uy * vx) * normal[2];
    };
    if (n == 4) {
        // The 0-2 diagonal unless the quad is concave at 1 or 3.
        if (facing(0, 1, 2) > 0 && facing(0, 2, 3) > 0)
            out.insert(out.end(), {0U, 1U, 2U, 0U, 2U, 3U});
        else
            out.insert(out.end(), {1U, 2U, 3U, 1U, 3U, 0U});
        return;
    }
    // Project onto the plane: drop the normal's dominant axis.
    std::size_t drop = 0;
    for (std::size_t a = 1; a < 3; ++a)
        if (std::abs(normal[a]) > std::abs(normal[drop]))
            drop = a;
    const std::size_t u = (drop + 1) % 3, v = (drop + 2) % 3;
    const double sign = normal[drop] < 0 ? -1.0 : 1.0;
    std::vector<std::array<double, 2>> p(n);
    for (std::size_t k = 0; k < n; ++k)
        p[k] = {ring[k][u], ring[k][v] * sign};
    const auto cross = [&](std::size_t a, std::size_t b, std::size_t c) {
        return (p[b][0] - p[a][0]) * (p[c][1] - p[a][1]) -
               (p[b][1] - p[a][1]) * (p[c][0] - p[a][0]);
    };
    std::vector<std::uint32_t> left(n);
    std::iota(left.begin(), left.end(), 0U);
    const auto is_ear = [&](std::size_t k) {
        const auto a = left[(k + left.size() - 1) % left.size()];
        const auto b = left[k];
        const auto c = left[(k + 1) % left.size()];
        if (cross(a, b, c) <= 0)
            return false;
        for (const auto q : left)
            if (q != a && q != b && q != c && cross(a, b, q) >= 0 &&
                cross(b, c, q) >= 0 && cross(c, a, q) >= 0)
                return false;
        return true;
    };
    // Walk the ring clipping ears; a full lap without one means the rest is
    // degenerate or self-intersecting, and is fanned.
    std::size_t at = 0, misses = 0;
    while (left.size() > 3 && misses < left.size()) {
        at %= left.size();
        if (!is_ear(at)) {
            ++at;
            ++misses;
            continue;
        }
        out.insert(out.end(), {left[(at + left.size() - 1) % left.size()],
                               left[at], left[(at + 1) % left.size()]});
        left.erase(left.begin() + static_cast<std::ptrdiff_t>(at));
        at = (at + left.size() - 1) % left.size();
        misses = 0;
    }
    for (std::size_t k = 1; k + 1 < left.size(); ++k)
        out.insert(out.end(), {left[0], left[k], left[k + 1]});
}

// Union-find over face corners, for smooth-shading fans.
struct Fans {
    std::vector<std::uint32_t> parent;
    explicit Fans(std::size_t n) : parent(n) {
        std::iota(parent.begin(), parent.end(), 0U);
    }
    std::uint32_t root(std::uint32_t x) {
        while (parent[x] != x)
            x = parent[x] = parent[parent[x]];
        return x;
    }
    void join(std::uint32_t a, std::uint32_t b) { parent[root(a)] = root(b); }
};

// Newell normals, one per face; also records each corner's face.
std::vector<std::array<double, 3>>
face_normals(const MeshArrays &m, std::size_t verts,
             std::vector<std::uint32_t> &corner_face) {
    const std::size_t faces = m.offsets.size() - 1;
    const std::size_t corners = m.corner_verts.size();
    std::vector<std::array<double, 3>> out(faces, {0.0, 0.0, 1.0});
    for (std::size_t f = 0; f < faces; ++f) {
        const auto a = std::min(
            corners, static_cast<std::size_t>(std::max(0, m.offsets[f])));
        const auto b = std::min(
            corners, static_cast<std::size_t>(std::max(0, m.offsets[f + 1])));
        std::array<double, 3> n{};
        for (std::size_t c = a; c < b; ++c) {
            corner_face[c] = static_cast<std::uint32_t>(f);
            const auto pv = static_cast<std::size_t>(m.corner_verts[c]);
            const auto qv = static_cast<std::size_t>(
                m.corner_verts[c + 1 < b ? c + 1 : a]);
            if (pv >= verts || qv >= verts)
                continue;
            const auto &p = m.positions[pv];
            const auto &q = m.positions[qv];
            n[0] += static_cast<double>(p[1] - q[1]) * (p[2] + q[2]);
            n[1] += static_cast<double>(p[2] - q[2]) * (p[0] + q[0]);
            n[2] += static_cast<double>(p[0] - q[0]) * (p[1] + q[1]);
        }
        const double len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (len > 0)
            out[f] = {n[0] / len, n[1] / len, n[2] / len};
    }
    return out;
}

// Smooth corners around a vertex share a normal unless a sharp edge or a
// flat face separates them. Corners are joined across every smooth edge two
// smooth faces share; each group's normal is its faces' normals weighted by
// corner angle, as Blender weights them.
struct FanNormals {
    std::vector<std::uint32_t> root;           // per corner
    std::vector<std::array<double, 3>> normal; // by root corner
};

// NOLINTNEXTLINE(readability-function-size)
FanNormals fan_normals(const MeshArrays &m, std::size_t verts,
                       const std::vector<std::array<double, 3>> &face_normal,
                       const std::vector<std::uint32_t> &corner_face) {
    const std::size_t faces = m.offsets.size() - 1;
    const std::size_t corners = m.corner_verts.size();
    const auto range = [&](std::size_t f) {
        const auto a = std::min(
            corners, static_cast<std::size_t>(std::max(0, m.offsets[f])));
        const auto b = std::min(
            corners, static_cast<std::size_t>(std::max(0, m.offsets[f + 1])));
        return std::pair{a, std::max(a, b)};
    };
    const auto vert = [&](std::size_t c) {
        const auto v = static_cast<std::size_t>(m.corner_verts[c]);
        return v < verts ? v : 0;
    };
    const auto next = [&](std::size_t c) {
        const auto [a, b] = range(corner_face[c]);
        return c + 1 < b ? c + 1 : a;
    };
    const auto smooth = [&](std::size_t f) {
        return m.sharp_face.empty() || m.sharp_face[f] == 0;
    };
    const std::unordered_set<std::uint64_t> sharp(m.sharp_edges.begin(),
                                                  m.sharp_edges.end());
    Fans fans(corners);
    // Two smooth faces meeting at a smooth edge share its end corners.
    const auto join = [&](std::uint32_t c0, std::uint32_t c1) {
        const auto n0 = static_cast<std::uint32_t>(next(c0));
        const auto n1 = static_cast<std::uint32_t>(next(c1));
        if (!sharp.empty() && sharp.contains(edge_key(vert(c0), vert(n0))))
            return;
        if (vert(c0) == vert(n1) && vert(n0) == vert(c1)) {
            fans.join(c0, n1);
            fans.join(n0, c1);
        } else if (vert(c0) == vert(c1) && vert(n0) == vert(n1)) {
            fans.join(c0, c1); // a neighbour wound the other way
            fans.join(n0, n1);
        }
    };
    constexpr std::uint32_t kNone = 0xFFFFFFFFU, kMany = 0xFFFFFFFEU;
    if (!m.corner_edges.empty() && m.edge_count > 0) {
        // The mesh names each corner's edge: pair corners per edge in O(n).
        std::vector<std::uint32_t> first(m.edge_count, kNone),
            second(m.edge_count, kNone);
        for (std::size_t f = 0; f < faces; ++f) {
            if (!smooth(f))
                continue;
            const auto [a, b] = range(f);
            for (std::size_t c = a; c < b; ++c) {
                const auto e = static_cast<std::size_t>(m.corner_edges[c]);
                if (e >= m.edge_count)
                    continue;
                const auto corner = static_cast<std::uint32_t>(c);
                if (first[e] == kNone)
                    first[e] = corner;
                else
                    second[e] = second[e] == kNone ? corner : kMany;
            }
        }
        for (std::size_t e = 0; e < m.edge_count; ++e)
            if (first[e] != kNone && second[e] < kMany)
                join(first[e], second[e]);
    } else {
        // No edge indices: find the pairs by sorting corners by edge key.
        std::vector<std::pair<std::uint64_t, std::uint32_t>> keyed;
        keyed.reserve(corners);
        for (std::size_t f = 0; f < faces; ++f) {
            if (!smooth(f))
                continue;
            const auto [a, b] = range(f);
            for (std::size_t c = a; c < b; ++c)
                keyed.emplace_back(edge_key(vert(c), vert(next(c))),
                                   static_cast<std::uint32_t>(c));
        }
        std::sort(keyed.begin(), keyed.end());
        for (std::size_t i = 0; i < keyed.size();) {
            std::size_t j = i + 1;
            while (j < keyed.size() && keyed[j].first == keyed[i].first)
                ++j;
            if (j - i == 2)
                join(keyed[i].second, keyed[i + 1].second);
            i = j;
        }
    }
    FanNormals out;
    out.root.resize(corners);
    out.normal.assign(corners, {0.0, 0.0, 0.0});
    for (std::size_t f = 0; f < faces; ++f) {
        const auto [a, b] = range(f);
        for (std::size_t c = a; c < b; ++c) {
            out.root[c] = fans.root(static_cast<std::uint32_t>(c));
            if (!smooth(f))
                continue;
            const auto &here = m.positions[vert(c)];
            const auto &prev = m.positions[vert(c > a ? c - 1 : b - 1)];
            const auto &after = m.positions[vert(next(c))];
            std::array<double, 3> e0{}, e1{};
            for (std::size_t k = 0; k < 3; ++k) {
                e0[k] = static_cast<double>(prev[k]) - here[k];
                e1[k] = static_cast<double>(after[k]) - here[k];
            }
            const double l0 =
                std::sqrt(e0[0] * e0[0] + e0[1] * e0[1] + e0[2] * e0[2]);
            const double l1 =
                std::sqrt(e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2]);
            const double cosine =
                l0 > 0 && l1 > 0
                    ? (e0[0] * e1[0] + e0[1] * e1[1] + e0[2] * e1[2]) /
                          (l0 * l1)
                    : 1.0;
            const double angle = std::acos(std::clamp(cosine, -1.0, 1.0));
            auto &sum = out.normal[out.root[c]];
            for (std::size_t k = 0; k < 3; ++k)
                sum[k] += face_normal[f][k] * angle;
        }
    }
    return out;
}

enum class Extract : std::uint8_t { rgba, red, green, blue, alpha };

class Importer {
  public:
    Importer(const BlendFile &file, std::filesystem::path dir,
             const BlendImportOptions &options, BlendImportReport &report)
        : file_(file), dir_(std::move(dir)), options_(options),
          report_(report) {}

    PreviewScene run();

  private:
    // Scene traversal.
    void walk_collection(const View &collection, const View &layer,
                         std::int32_t parent, bool root);
    void walk_legacy_bases();
    void add_object(const View &ob, std::int32_t parent,
                    const Mat4 *instance = nullptr, int depth = 0);
    void expand_instance(const View &collection, const Mat4 &world,
                         std::int32_t parent, int depth,
                         const std::string &owner);
    void instance_objects(const View &collection, const Mat4 &placed,
                          std::int32_t parent, int depth,
                          const std::string &owner);
    Mat4 world_matrix(const View &ob);
    void note(std::string text) {
        report_.warnings.push_back(std::move(text));
    }
    // Reports `stage`, and stops here when the import was cancelled.
    void progress(std::string stage) {
        if (options_.cancel && options_.cancel->load())
            throw BlendImportCancelled();
        if (options_.progress) {
            BlendImportProgress at{std::move(stage), objects_seen_,
                                   objects_total_};
            if (work_total_ > 0) {
                at.fraction = std::min(work_done_ / work_total_, 1.0);
                at.next =
                    std::min((work_done_ + work_step_) / work_total_, 1.0);
            }
            options_.progress(at);
        }
    }
    // The next step's weight, reported with `stage`, then counted done.
    void progress(std::string stage, double weight) {
        work_step_ = weight;
        progress(std::move(stage));
        work_done_ += weight;
        work_step_ = 0.0;
    }
    std::size_t objects_seen_{}, objects_total_{};
    // Estimated cost, in units of one plain object. A paint layer's images
    // are decoded and composited at full size; on 4K stacks one measured
    // about seven objects' worth on average, with a wide spread.
    static constexpr double kImpastoStepWeight = 7.0;
    double work_total_{}, work_done_{}, work_step_{};

    // Object data.
    void add_mesh(const View &ob, const View &mesh, const Mat4 &world);
    void
    emit_draws(std::map<std::int64_t, std::vector<std::uint32_t>> &by_slot,
               const std::vector<std::uint64_t> &slots, bool mirrored);
    void add_light(const View &ob, const View &light, const Mat4 &world);
    void add_camera(const View &cam, const Mat4 &world);
    void read_depth_of_field(const View &cam, const Mat4 &world,
                             PreviewCamera &out);
    void read_ambient(const View &scene);
    void note_unevaluated(const View &ob, const std::string &name);

    // Materials and images.
    std::vector<std::uint64_t> material_slots(const View &ob,
                                              const View &mesh) const;
    const PreviewDraw &material(std::uint64_t address);
    PreviewDraw read_material(const View &mat);
    // A socket in a node tree, and the group nodes passed through to reach
    // that tree (outer tree, group node), innermost last.
    struct Port {
        View tree;
        View socket;
        std::vector<std::pair<View, View>> groups;
    };
    // What drives a port: a node and the output it links from, in the tree
    // `at` names; or no node, and `at.socket` holds the value that applies.
    struct Feed {
        View node;
        View output;
        Port at;
    };
    [[nodiscard]] Feed feed(Port port) const;
    [[nodiscard]] Port
    input(const Feed &at, std::initializer_list<std::string_view> names) const;
    [[nodiscard]] double value(const Port &port, std::size_t index,
                               double fallback, int depth = 0) const;
    Feed pick_shader(Feed shader, const std::string &owner);
    // A volume shader's coefficients per scene unit, summed through Add and
    // mixed through Mix Shader (surface_graph's VolumeClosure).
    struct VolumeTerms {
        Vec3 scatter{}, absorb{}, emission{};
        float g_weight{};
    };
    VolumeTerms volume_terms(const Feed &shader, const std::string &owner,
                             int depth);
    void read_principled_layers(const Feed &bsdf, PreviewDraw &draw,
                                const std::string &owner);
    void read_alpha_mode(const View &mat, const Feed &surface,
                         PreviewDraw &draw) const;
    void apply_bsdf(const Feed &bsdf, PreviewDraw &draw,
                    const std::string &owner);
    std::int32_t texture(const Port &port, Extract extract,
                         const std::string &owner);
    std::int32_t image_texture(std::uint64_t image, Extract extract,
                               const View &scope);
    std::vector<std::uint8_t> image_bytes(const View &image);
    void add_impasto(const std::string &object,
                     const std::vector<std::uint64_t> &slots);
    std::optional<blend::ImpastoImage> image_named(const std::string &name);
    std::unordered_map<std::uint64_t, std::optional<blend::IdProperty>>
        impasto_stacks_;
    std::unordered_map<std::string, View> images_by_name_;
    std::unordered_map<std::uint64_t, std::size_t> impasto_sets_;
    // A stack's subsurface radius, when its layers paint one.
    std::unordered_map<std::uint64_t, std::array<float, 3>> impasto_sss_;
    void apply_impasto_sss(std::uint64_t address);
    std::int32_t solid_texture(Vec3 coded_rgb);

    const BlendFile &file_;
    std::filesystem::path dir_;
    BlendImportOptions options_;
    BlendImportReport &report_;
    PreviewScene out_;
    View scene_;
    std::unordered_set<std::uint64_t> placed_, hidden_bases_;
    std::unordered_map<std::uint64_t, std::vector<View>> children_;
    std::unordered_map<std::uint64_t, Mat4> worlds_;
    std::unordered_map<std::uint64_t, PreviewDraw> materials_;
    std::map<std::pair<std::uint64_t, Extract>, std::int32_t> textures_;
    // Each placed object's row, and the cameras (by slot) whose focus object
    // is resolved to a row once every object is placed.
    std::unordered_map<std::uint64_t, std::int32_t> object_rows_;
    std::vector<std::pair<std::size_t, std::uint64_t>> focus_links_;
    double aspect_{16.0 / 9.0};
    bool over_budget_{};
};

View socket_named(const BlendFile &file, const View &node,
                  std::initializer_list<std::string_view> identifiers,
                  std::string_view list = "inputs") {
    for (const auto &socket : file.list(node, list))
        for (const auto id : identifiers)
            if (socket.str("identifier") == id)
                return socket;
    return {};
}

double socket_value(const View &socket, std::size_t index, double fallback) {
    const auto value = socket.deref("default_value");
    return value ? value.number("value", index, fallback) : fallback;
}

PreviewScene Importer::run() {
    // FileGlobal names the scene and view layer the file was saved showing.
    View global;
    for (const auto &block : file_.blocks())
        if (block.code == blend::kCodeGlob)
            global = file_.view(block);
    const Block *scene_block = file_.find(global.ptr("curscene"), nullptr);
    scene_ = scene_block ? file_.view(*scene_block) : View{};
    if (!scene_) {
        const auto scenes = file_.ids(blend::block_code('S', 'C'));
        if (scenes.empty())
            throw std::runtime_error("The .blend file has no scene");
        scene_ = scenes.front();
    }
    const auto r = scene_.sub("r");
    const double w = r.f("xsch", 0, 1920.F) * r.f("xasp", 0, 1.F);
    const double h = r.f("ysch", 0, 1080.F) * r.f("yasp", 0, 1.F);
    if (w > 0 && h > 0)
        aspect_ = w / h;
    objects_total_ = file_.ids(blend::block_code('O', 'B')).size();
    // Every stack a material carries, counted up front to weigh the bar;
    // the importer looks them up by address as it reaches them.
    std::size_t impasto_steps = 0;
    for (const auto &mat : file_.ids(blend::block_code('M', 'A'))) {
        auto &stack = impasto_stacks_[mat.block()->old];
        stack = blend::impasto_stack(file_, mat);
        if (stack)
            impasto_steps += blend::impasto_step_count(*stack);
    }
    work_total_ = static_cast<double>(objects_total_) +
                  kImpastoStepWeight * static_cast<double>(impasto_steps);
    progress("Reading objects");

    View layer;
    const auto layers = file_.list(scene_, "view_layers");
    const auto wanted = global.ptr("cur_view_layer");
    for (const auto &l : layers)
        if (!layer || l.block()->old == wanted)
            layer = l;
    for (const auto &base : file_.list(layer, "object_bases"))
        if ((base.i("flag") & kBaseHidden) != 0)
            hidden_bases_.insert(base.ptr("object"));

    const auto master = scene_.deref("master_collection");
    const auto root_layer = file_.list(layer, "layer_collections");
    if (master)
        walk_collection(master,
                        root_layer.empty() ? View{} : root_layer.front(), -1,
                        true);
    else
        walk_legacy_bases();
    read_ambient(scene_);
    for (const auto &[slot, address] : focus_links_)
        if (const auto row = object_rows_.find(address);
            row != object_rows_.end())
            out_.cameras[slot].focus_object = row->second;
    if (out_.vertices.empty())
        throw std::runtime_error(
            "The .blend scene has no visible mesh geometry");
    return std::move(out_);
}

// NOLINTNEXTLINE(readability-function-size)
void Importer::walk_collection(const View &collection, const View &layer,
                               std::int32_t parent, bool root) {
    if (layer && (layer.i("flag") & kLayerExclude) != 0)
        return;
    const auto index = static_cast<std::int32_t>(out_.objects.size());
    PreviewObject node;
    node.name = root ? "Scene Collection" : id_name(collection);
    node.kind = PreviewNodeKind::collection;
    node.type = PreviewObjectType::empty;
    node.parent = parent;
    const auto flag = collection.i("flag");
    node.hide_viewport = (flag & kCollectionHideViewport) != 0 ||
                         (layer && (layer.i("flag") & kLayerHide) != 0);
    node.hide_render = (flag & kCollectionHideRender) != 0;
    node.first_draw = static_cast<std::uint32_t>(out_.draws.size());
    out_.objects.push_back(node);

    std::vector<View> objects;
    for (const auto &entry : file_.list(collection, "gobject"))
        if (const auto ob = entry.deref("ob"))
            objects.push_back(ob);
    // An object sits under its parent when that parent is in this
    // collection too, as in Blender's outliner; otherwise under the
    // collection.
    std::unordered_set<std::uint64_t> here;
    for (const auto &ob : objects)
        here.insert(ob.block()->old);
    for (const auto &ob : objects)
        if (here.contains(ob.ptr("parent")))
            children_[ob.ptr("parent")].push_back(ob);
    for (const auto &ob : objects)
        if (!here.contains(ob.ptr("parent")))
            add_object(ob, index);

    const auto child_layers = file_.list(layer, "layer_collections");
    for (const auto &child : file_.list(collection, "children")) {
        const auto sub = child.deref("collection");
        if (!sub)
            continue;
        View sub_layer;
        for (const auto &l : child_layers)
            if (l.ptr("collection") == sub.block()->old)
                sub_layer = l;
        walk_collection(sub, sub_layer, index, false);
    }
}

// Before 2.80 a scene listed its objects directly, as Base entries.
void Importer::walk_legacy_bases() {
    PreviewObject root;
    root.name = "Scene Collection";
    root.kind = PreviewNodeKind::collection;
    root.type = PreviewObjectType::empty;
    root.first_draw = static_cast<std::uint32_t>(out_.draws.size());
    out_.objects.push_back(root);
    std::vector<View> objects;
    for (const auto &base : file_.list(scene_, "base"))
        if (const auto ob = base.deref("object"))
            objects.push_back(ob);
    std::unordered_set<std::uint64_t> here;
    for (const auto &ob : objects)
        here.insert(ob.block()->old);
    for (const auto &ob : objects)
        if (here.contains(ob.ptr("parent")))
            children_[ob.ptr("parent")].push_back(ob);
    for (const auto &ob : objects)
        if (!here.contains(ob.ptr("parent")))
            add_object(ob, 0);
}

// `instance` places the object inside a collection instance; such copies
// are listed flat under the instancing empty, since their matrices already
// hold their parents.
// NOLINTNEXTLINE(readability-function-size)
void Importer::add_object(const View &ob, std::int32_t parent,
                          const Mat4 *instance, int depth) {
    const auto address = ob.block()->old;
    if (!instance && !placed_.insert(address).second)
        return;
    const auto index = out_.objects.size();
    const auto type = ob.i("type");
    PreviewObject node;
    node.name = id_name(ob);
    objects_seen_ = std::min(objects_seen_ + 1, objects_total_);
    progress("Object " + node.name, 1.0);
    node.parent = parent;
    node.type = type == kObMesh     ? PreviewObjectType::mesh
                : type == kObLight  ? PreviewObjectType::light
                : type == kObCamera ? PreviewObjectType::camera
                                    : PreviewObjectType::empty;
    const auto visibility = ob.i("restrictflag");
    node.hide_viewport = (visibility & kHideViewport) != 0 ||
                         (!instance && hidden_bases_.contains(address));
    node.hide_render = (visibility & kHideRender) != 0;
    const auto ray_flags = ob.i("visibility_flag");
    for (const auto &[source, mask] : {std::pair{3, kRayCamera},
                                       {4, kRayDiffuse},
                                       {5, kRayGlossy},
                                       {6, kRayTransmission},
                                       {8, kRayShadow}})
        if ((ray_flags & (std::int64_t{1} << source)) != 0)
            node.ray_visibility &= ~mask;
    // OB_SHADOW_CATCHER, after OB_HOLDOUT (1 << 9) in DNA_object_types.h.
    node.shadow_catcher = (ray_flags & (std::int64_t{1} << 10)) != 0;
    node.first_draw = static_cast<std::uint32_t>(out_.draws.size());
    if (!instance)
        object_rows_[address] = static_cast<std::int32_t>(index);
    out_.objects.push_back(node);
    ++report_.objects;
    if (type != kObEmpty && type != kObMesh && type != kObLight &&
        type != kObCamera)
        note(node.name + ": only mesh, light, camera and empty objects are "
                         "read; imported as an empty");
    note_unevaluated(ob, node.name);

    const auto world =
        instance ? *instance * world_matrix(ob) : world_matrix(ob);
    const auto data = ob.deref("data");
    if (type == kObMesh && data)
        add_mesh(ob, data, world);
    else if (type == kObLight)
        add_light(ob, data, world);
    else if (type == kObCamera)
        add_camera(data, world);
    out_.objects[index].draw_count =
        static_cast<std::uint32_t>(out_.draws.size()) -
        out_.objects[index].first_draw;

    if ((ob.i("transflag") & kDupliCollection) != 0)
        if (const auto group = ob.deref("dup_group"))
            expand_instance(group, world, static_cast<std::int32_t>(index),
                            depth + 1, node.name);
    if (instance)
        return;
    const auto children = children_.find(address);
    if (children != children_.end())
        for (const auto &child : children->second)
            add_object(child, static_cast<std::int32_t>(index), nullptr, 0);
}

// A collection instance draws every object of the collection and of its
// child collections, moved by the empty's matrix less the collection's
// instance offset. Its source collection is often excluded from the view
// layer, so the view layer is not consulted.
void Importer::expand_instance(const View &collection, const Mat4 &world,
                               std::int32_t parent, int depth,
                               const std::string &owner) {
    constexpr int kMaxDepth = 8;
    if (depth > kMaxDepth) {
        note(owner + ": collection instances nested too deep; stopped");
        return;
    }
    Mat4 offset;
    for (int k = 0; k < 3; ++k)
        offset(k, 3) = -collection.f("dupli_ofs", static_cast<std::size_t>(k));
    instance_objects(collection, world * offset, parent, depth, owner);
}

// The instanced collection's offset applies to its child collections too.
void Importer::instance_objects(const View &collection, const Mat4 &placed,
                                std::int32_t parent, int depth,
                                const std::string &owner) {
    // Instances copy geometry; a scene of millions of them would not fit.
    constexpr std::size_t kVertexBudget = 20'000'000;
    if (out_.vertices.size() > kVertexBudget) {
        if (!over_budget_)
            note(owner + ": instances beyond 20M vertices skipped");
        over_budget_ = true;
        return;
    }
    for (const auto &entry : file_.list(collection, "gobject"))
        if (const auto ob = entry.deref("ob"))
            add_object(ob, parent, &placed, depth);
    for (const auto &child : file_.list(collection, "children"))
        if (const auto sub = child.deref("collection"))
            instance_objects(sub, placed, parent, depth, owner);
}

void Importer::note_unevaluated(const View &ob, const std::string &name) {
    // Each modifier type's struct embeds ModifierData as `modifier`.
    for (const auto &modifier : file_.list(ob, "modifiers"))
        note(name + ": modifier '" +
             (modifier.has("name") ? modifier : modifier.sub("modifier"))
                 .str("name") +
             "' not applied (the base mesh is imported)");
    if (!file_.list(ob, "constraints").empty())
        note(name + ": constraints ignored");
    const auto partype = ob.i("partype") & 15;
    if (ob.ptr("parent") != 0 && partype != 0)
        note(name + ": bone or vertex parent treated as an object parent");
}

Mat4 Importer::world_matrix(const View &ob) {
    const auto address = ob.block()->old;
    if (const auto it = worlds_.find(address); it != worlds_.end())
        return it->second;
    Mat4 world = local_matrix(ob);
    const Block *parent = file_.find(ob.ptr("parent"), nullptr);
    // Bounded against a (damaged) parent cycle by the memo entry below.
    worlds_[address] = world;
    if (parent)
        if (const auto p = file_.view(*parent))
            world = world_matrix(p) * stored_matrix(ob, "parentinv") * world;
    worlds_[address] = world;
    return world;
}

// NOLINTNEXTLINE(readability-function-size)
void Importer::add_mesh(const View &ob, const View &mesh, const Mat4 &world) {
    const std::string name = id_name(ob);
    const auto count = [&](std::string_view field) {
        return static_cast<std::size_t>(
            std::max<std::int64_t>(0, mesh.i(field)));
    };
    const auto verts = count("totvert"), faces = count("totpoly"),
               corners = count("totloop");
    if (verts == 0 || faces == 0)
        return;
    auto arrays = read_generic(file_, mesh, verts, faces, corners);
    if (!arrays)
        arrays = read_legacy(file_, mesh, verts, faces, corners);
    if (!arrays) {
        note(name + ": mesh data not found in a layout this reader knows");
        return;
    }
    ++report_.meshes;
    const MeshArrays &m = *arrays;
    if (m.custom_normals_skipped)
        note(name + ": custom split normals ignored");

    const auto pos = [&](std::size_t v) {
        const auto &p = m.positions[v];
        return std::array<double, 3>{p[0], p[1], p[2]};
    };
    const auto face_range = [&](std::size_t f) {
        const auto clamp = [&](std::int32_t o) {
            return std::min(static_cast<std::size_t>(std::max(0, o)), corners);
        };
        const auto a = clamp(m.offsets[f]), b = clamp(m.offsets[f + 1]);
        return std::pair{a, std::max(a, b)};
    };
    const auto vert_of = [&](std::size_t c) {
        const auto v = m.corner_verts[c];
        return v >= 0 && static_cast<std::size_t>(v) < verts
                   ? static_cast<std::size_t>(v)
                   : 0;
    };
    const auto smooth = [&](std::size_t f) {
        return m.sharp_face.empty() || m.sharp_face[f] == 0;
    };
    std::vector<std::uint32_t> corner_face(corners);
    const auto face_normal = face_normals(m, verts, corner_face);
    const auto fan_normal = fan_normals(m, verts, face_normal, corner_face);

    // Emit one draw per material slot used, welding corners that agree on
    // vertex, normal and UV.
    const auto slots = material_slots(ob, mesh);
    const auto last_slot = std::max<std::int64_t>(0, std::ssize(slots) - 1);
    const auto normal_matrix = world.normal_matrix();
    std::map<std::int64_t, std::vector<std::uint32_t>> by_slot;
    // Corners become one vertex when they agree on vertex, normal fan and
    // UV. Candidates are chained per source vertex, which rarely holds more
    // than a few, so no hashing is needed.
    struct Emitted {
        std::uint64_t normal_id;
        std::uint64_t uv;
        std::int32_t next;
    };
    std::vector<std::int32_t> head(verts, -1);
    std::vector<Emitted> emitted;
    emitted.reserve(verts);
    const auto base = static_cast<std::uint32_t>(out_.vertices.size());
    std::vector<std::array<double, 3>> ring;
    std::vector<std::uint32_t> tris;
    for (std::size_t f = 0; f < faces; ++f) {
        const auto [a, b] = face_range(f);
        if (b - a < 3)
            continue;
        ring.clear();
        for (std::size_t c = a; c < b; ++c)
            ring.push_back(pos(vert_of(c)));
        const auto slot =
            m.material_index.empty()
                ? 0
                : std::clamp<std::int64_t>(m.material_index[f], 0, last_slot);
        auto &indices = by_slot[slot];
        tris.clear();
        triangulate(ring, face_normal[f], tris);
        for (const auto k : tris) {
            const std::size_t c = a + k;
            // A flat face's corners share its normal: key them by face.
            const std::uint64_t normal_id =
                smooth(f) ? fan_normal.root[c] : corners + f;
            const std::array<float, 2> st =
                m.uv.empty() ? std::array{0.F, 0.F} : m.uv[c];
            std::uint64_t uv_bits{};
            std::memcpy(&uv_bits, st.data(), sizeof uv_bits);
            const auto v = vert_of(c);
            std::int32_t found = head[v];
            while (found >= 0 &&
                   (emitted[static_cast<std::size_t>(found)].normal_id !=
                        normal_id ||
                    emitted[static_cast<std::size_t>(found)].uv != uv_bits))
                found = emitted[static_cast<std::size_t>(found)].next;
            if (found < 0) {
                found = static_cast<std::int32_t>(emitted.size());
                emitted.push_back({normal_id, uv_bits, head[v]});
                head[v] = found;
                auto n = smooth(f) ? fan_normal.normal[fan_normal.root[c]]
                                   : face_normal[f];
                if (!m.custom_normals.empty())
                    n = {m.custom_normals[c][0], m.custom_normals[c][1],
                         m.custom_normals[c][2]};
                const auto p = pos(v);
                PreviewVertex vertex;
                vertex.position = y_up(world.point(p.data()));
                vertex.normal = normalized(
                    y_up(normal_matrix.vector(n.data())), {0.F, 1.F, 0.F});
                vertex.u = st[0];
                vertex.v = st[1];
                out_.vertices.push_back(vertex);
            }
            indices.push_back(base + static_cast<std::uint32_t>(found));
        }
    }
    emit_draws(by_slot, slots, world.det3() < 0);
    add_impasto(name, slots);
}

void Importer::emit_draws(
    std::map<std::int64_t, std::vector<std::uint32_t>> &by_slot,
    const std::vector<std::uint64_t> &slots, bool mirrored) {
    for (auto &[slot, indices] : by_slot) {
        // A mirroring transform turns the winding inside out.
        if (mirrored)
            for (std::size_t t = 0; t + 2 < indices.size(); t += 3)
                std::swap(indices[t + 1], indices[t + 2]);
        PreviewDraw draw =
            slot < std::ssize(slots)
                ? material(slots[static_cast<std::size_t>(slot)])
                : PreviewDraw{};
        draw.first_index = static_cast<std::uint32_t>(out_.indices.size());
        draw.index_count = static_cast<std::uint32_t>(indices.size());
        out_.indices.insert(out_.indices.end(), indices.begin(),
                            indices.end());
        out_.draws.push_back(draw);
        report_.triangles += indices.size() / 3;
    }
}

// Slot i uses the object's material when the object's link bit is set,
// otherwise the mesh's.
std::vector<std::uint64_t> Importer::material_slots(const View &ob,
                                                    const View &mesh) const {
    const auto count = static_cast<std::size_t>(
        std::max<std::int64_t>(0, std::max(ob.i("totcol"), mesh.i("totcol"))));
    const auto ob_mats = file_.bytes_at(ob.ptr("mat"), ob.block());
    const auto me_mats = file_.bytes_at(mesh.ptr("mat"), mesh.block());
    const auto bits = file_.bytes_at(ob.ptr("matbits"), ob.block());
    const auto ps = file_.pointer_size();
    std::vector<std::uint64_t> out(count, 0);
    for (std::size_t k = 0; k < count; ++k) {
        const bool object_linked = k < bits.size() && bits[k] != 0;
        const auto &from = object_linked ? ob_mats : me_mats;
        if ((k + 1) * ps <= from.size())
            out[k] = file_.read_pointer(from.data() + k * ps);
    }
    return out;
}

const PreviewDraw &Importer::material(std::uint64_t address) {
    if (const auto it = materials_.find(address); it != materials_.end())
        return it->second;
    const Block *block = file_.find(address, nullptr);
    PreviewDraw draw;
    if (block)
        if (const auto mat = file_.view(*block)) {
            draw = read_material(mat);
            // Cycles keeps Emission Sampling in its add-on's properties
            // (material.cycles), absent while it is the default, Auto.
            if (const auto cycles =
                    blend::read_id_property(file_, mat, "cycles"))
                if (const auto v = cycles->num("emission_sampling", 1.0);
                    v >= 0.0 && v <= 4.0)
                    draw.bsdf.emission_sampling =
                        static_cast<EmissionSampling>(static_cast<int>(v));
            // One datablock, however many slots and objects show it.
            out_.materials.push_back(material_from_draw(
                draw, unique_material_name(out_, id_name(mat))));
            draw.material =
                static_cast<std::int32_t>(out_.materials.size() - 1);
        }
    return materials_.emplace(address, draw).first->second;
}

PreviewDraw Importer::read_material(const View &mat) {
    PreviewDraw draw;
    const std::string name = id_name(mat);
    // Viewport display values, for materials without nodes.
    draw.base_color = {coded(mat.f("r", 0, 0.8F)), coded(mat.f("g", 0, 0.8F)),
                       coded(mat.f("b", 0, 0.8F))};
    draw.roughness = mat.f("roughness", 0, 0.4F);
    draw.metallic = mat.f("metallic");
    const auto tree = mat.deref("nodetree");
    if (!tree)
        return draw;
    const auto owner = "material " + name;
    const auto nodes = file_.list(tree, "nodes");
    Feed surface;
    for (const auto &node : nodes)
        if (node.str("idname") == "ShaderNodeOutputMaterial" &&
            (!surface.node || (node.i("flag") & kNodeDoOutput) != 0))
            if (auto shader =
                    feed({tree, socket_named(file_, node, {"Surface"}), {}});
                shader.node)
                surface = std::move(shader);
    // The Volume link: what fills the material's inside.
    Feed volume;
    for (const auto &node : nodes)
        if (node.str("idname") == "ShaderNodeOutputMaterial" &&
            (!volume.node || (node.i("flag") & kNodeDoOutput) != 0))
            if (auto shader =
                    feed({tree, socket_named(file_, node, {"Volume"}), {}});
                shader.node)
                volume = std::move(shader);
    if (volume.node &&
        volume.node.str("idname") == "ShaderNodeVolumePrincipled") {
        // One Principled Volume: its own values.
        const auto colour = [&](std::string_view name, double fallback) {
            const auto port = input(volume, {name});
            return Vec3{
                static_cast<float>(std::max(value(port, 0, fallback), 0.0)),
                static_cast<float>(std::max(value(port, 1, fallback), 0.0)),
                static_cast<float>(std::max(value(port, 2, fallback), 0.0))};
        };
        const auto number = [&](std::string_view name, double fallback) {
            return static_cast<float>(
                value(input(volume, {name}), 0, fallback));
        };
        (void)volume_terms(volume, owner, 0); // its notes
        auto &v = draw.volume;
        v.color = colour("Color", 0.5);
        v.density = std::max(number("Density", 1.0), 0.F);
        v.anisotropy = std::clamp(number("Anisotropy", 0.0), -1.F, 1.F);
        v.absorption_color = colour("Absorption Color", 0.0);
        v.emission_strength = std::max(number("Emission Strength", 0.0), 0.F);
        v.emission_color = colour("Emission Color", 1.0);
        if (!surface.node) {
            v.surface = false;
            return draw;
        }
    } else if (volume.node) {
        const auto t = volume_terms(volume, owner, 0);
        const float scattered = 0.2126F * t.scatter.x + 0.7152F * t.scatter.y +
                                0.0722F * t.scatter.z;
        draw.volume = volume_from_coefficients(
            t.scatter, t.absorb, t.emission,
            scattered > 0.F ? t.g_weight / scattered : 0.F);
        // Only a volume: rays pass through the boundary.
        if (!surface.node) {
            draw.volume.surface = false;
            return draw;
        }
    }
    surface = pick_shader(std::move(surface), owner);
    if (!surface.node)
        for (const auto &node : nodes)
            if (node.str("idname") == "ShaderNodeBsdfPrincipled")
                surface = {node, {}, {tree, {}, {}}};
    if (!surface.node) {
        note(owner + ": no BSDF found; used its viewport colour");
        return draw;
    }
    apply_bsdf(surface, draw, owner);
    read_alpha_mode(mat, surface, draw);
    return draw;
}

// Blender before 4.2 says how alpha is drawn with the material's blend
// mode (Opaque, Alpha Clip, Alpha Hashed, Alpha Blend); from 4.2 alpha
// always applies, so a material with any is blended.
void Importer::read_alpha_mode(const View &mat, const Feed &surface,
                               PreviewDraw &draw) const {
    constexpr std::int64_t kClip = 3, kHashed = 4, kBlend = 5;
    const bool linked =
        surface.node.str("idname") == "ShaderNodeBsdfPrincipled" &&
        feed(input(surface, {"Alpha"})).node;
    auto &b = draw.bsdf;
    if (file_.version() >= 402) {
        b.alpha_mode =
            linked || b.alpha < 1.F ? AlphaMode::blend : AlphaMode::opaque;
        return;
    }
    const auto method = mat.i("blend_method");
    b.alpha_mode = method == kClip                         ? AlphaMode::clip
                   : method == kHashed || method == kBlend ? AlphaMode::blend
                                                           : AlphaMode::opaque;
    b.alpha_cutoff = std::clamp(mat.f("alpha_threshold", 0, 0.5F), 0.F, 1.F);
}

// Cycles' volume closures, as surface_graph evaluates them: Principled
// Volume scatters density * color and absorbs density * (1 - color) *
// (1 - sqrt(absorption color)); Volume Scatter only scatters; Volume
// Absorption absorbs density * (1 - color); Emission is light per unit
// length. Inputs driven by textures or attributes take their own value.
Importer::VolumeTerms Importer::volume_terms(const Feed &shader,
                                             const std::string &owner,
                                             int depth) {
    VolumeTerms v;
    if (!shader.node || depth > 16)
        return v;
    const auto idname = shader.node.str("idname");
    const auto number = [&](std::string_view name, double fallback) {
        const auto port = input(shader, {name});
        if (feed(port).node)
            note(owner + ": volume input " + std::string(name) +
                 " is driven; its own value used");
        return static_cast<float>(value(port, 0, fallback));
    };
    const auto colour = [&](std::string_view name, double fallback) {
        const auto port = input(shader, {name});
        if (feed(port).node)
            note(owner + ": volume input " + std::string(name) +
                 " is driven; its own value used");
        return Vec3{
            static_cast<float>(std::max(value(port, 0, fallback), 0.0)),
            static_cast<float>(std::max(value(port, 1, fallback), 0.0)),
            static_cast<float>(std::max(value(port, 2, fallback), 0.0))};
    };
    const auto scaled = [](Vec3 c, float k) {
        k = std::max(k, 0.F);
        return Vec3{c.x * k, c.y * k, c.z * k};
    };
    const auto mixed = [](Vec3 a, Vec3 b, float f) {
        return Vec3{a.x + (b.x - a.x) * f, a.y + (b.y - a.y) * f,
                    a.z + (b.z - a.z) * f};
    };
    const auto added = [](Vec3 a, Vec3 b) {
        return Vec3{a.x + b.x, a.y + b.y, a.z + b.z};
    };
    const auto lum = [](Vec3 c) {
        return 0.2126F * c.x + 0.7152F * c.y + 0.0722F * c.z;
    };
    if (idname == "ShaderNodeVolumePrincipled") {
        const Vec3 c = colour("Color", 0.5);
        const float d = std::max(number("Density", 1.0), 0.F);
        const Vec3 a = colour("Absorption Color", 0.0);
        const auto absorbed = [d](float ci, float ai) {
            return std::max(1.F - ci, 0.F) *
                   std::max(1.F - std::sqrt(ai), 0.F) * d;
        };
        v.scatter = scaled(c, d);
        v.absorb = {absorbed(c.x, a.x), absorbed(c.y, a.y),
                    absorbed(c.z, a.z)};
        v.g_weight =
            std::clamp(number("Anisotropy", 0.0), -1.F, 1.F) * lum(v.scatter);
        v.emission = scaled(colour("Emission Color", 1.0),
                            number("Emission Strength", 0.0));
        if (number("Blackbody Intensity", 0.0) > 0.F)
            note(owner + ": Principled Volume blackbody emission ignored");
    } else if (idname == "ShaderNodeVolumeScatter") {
        v.scatter = scaled(colour("Color", 0.8),
                           std::max(number("Density", 1.0), 0.F));
        v.g_weight =
            std::clamp(number("Anisotropy", 0.0), -1.F, 1.F) * lum(v.scatter);
    } else if (idname == "ShaderNodeVolumeAbsorption") {
        const Vec3 c = colour("Color", 0.8);
        v.absorb = scaled({std::max(1.F - c.x, 0.F), std::max(1.F - c.y, 0.F),
                           std::max(1.F - c.z, 0.F)},
                          std::max(number("Density", 1.0), 0.F));
    } else if (idname == "ShaderNodeEmission") {
        v.emission = scaled(colour("Color", 1.0), number("Strength", 1.0));
    } else if (idname == "ShaderNodeMixShader") {
        const float f = std::clamp(number("Fac", 0.5), 0.F, 1.F);
        const auto a =
            volume_terms(feed(input(shader, {"Shader"})), owner, depth + 1);
        const auto b = volume_terms(feed(input(shader, {"Shader_001"})), owner,
                                    depth + 1);
        v.scatter = mixed(a.scatter, b.scatter, f);
        v.absorb = mixed(a.absorb, b.absorb, f);
        v.emission = mixed(a.emission, b.emission, f);
        v.g_weight = a.g_weight * (1.F - f) + b.g_weight * f;
    } else if (idname == "ShaderNodeAddShader") {
        const auto a =
            volume_terms(feed(input(shader, {"Shader"})), owner, depth + 1);
        const auto b = volume_terms(feed(input(shader, {"Shader_001"})), owner,
                                    depth + 1);
        v.scatter = added(a.scatter, b.scatter);
        v.absorb = added(a.absorb, b.absorb);
        v.emission = added(a.emission, b.emission);
        v.g_weight = a.g_weight + b.g_weight;
    } else {
        note(owner + ": " + idname + " in the Volume output is not supported");
    }
    return v;
}

// Mix and Add Shader have no single-BSDF equivalent: the shader that
// dominates the mix stands in for it.
Importer::Feed Importer::pick_shader(Feed shader, const std::string &owner) {
    for (int depth = 0; depth < 16 && shader.node; ++depth) {
        const auto idname = shader.node.str("idname");
        if (idname == "ShaderNodeMixShader") {
            const double fac = value(input(shader, {"Fac"}), 0, 0.5);
            note(owner + ": Mix Shader approximated by its stronger input");
            shader =
                feed(input(shader, {fac <= 0.5 ? "Shader" : "Shader_001"}));
        } else if (idname == "ShaderNodeAddShader") {
            note(owner + ": Add Shader approximated by its first input");
            shader = feed(input(shader, {"Shader"}));
        } else {
            break;
        }
    }
    return shader;
}

// NOLINTNEXTLINE(readability-function-size)
void Importer::apply_bsdf(const Feed &bsdf, PreviewDraw &draw,
                          const std::string &owner) {
    const auto idname = bsdf.node.str("idname");
    const bool principled = idname == "ShaderNodeBsdfPrincipled";
    const bool emission = idname == "ShaderNodeEmission";
    const bool glossy = idname == "ShaderNodeBsdfGlossy" ||
                        idname == "ShaderNodeBsdfAnisotropic" ||
                        idname == "ShaderNodeBsdfMetallic";
    const bool glass = idname == "ShaderNodeBsdfGlass" ||
                       idname == "ShaderNodeBsdfRefraction";
    if (!principled && !emission && !glossy && !glass &&
        idname != "ShaderNodeBsdfDiffuse") {
        note(owner + ": " + idname + " surface approximated by its colour");
    }
    const auto color = input(bsdf, {"Base Color", "Color"});
    draw.base_color = {coded(value(color, 0, 0.8)),
                       coded(value(color, 1, 0.8)),
                       coded(value(color, 2, 0.8))};
    draw.textures[0] = texture(color, Extract::rgba, owner);
    const auto roughness = input(bsdf, {"Roughness"});
    draw.roughness = static_cast<float>(value(roughness, 0, 0.5));
    draw.textures[1] = texture(roughness, Extract::red, owner);
    const auto metallic = input(bsdf, {"Metallic"});
    draw.metallic = glossy ? 1.F : static_cast<float>(value(metallic, 0, 0));
    draw.textures[2] = texture(metallic, Extract::red, owner);
    if (principled) {
        // Blender 4 split Subsurface into a weight and a scale on the
        // radius; before that the radius was in scene units as it stood.
        const auto weight = input(bsdf, {"Subsurface Weight", "Subsurface"});
        draw.subsurface =
            static_cast<float>(std::clamp(value(weight, 0, 0), 0.0, 1.0));
        if (feed(weight).node && draw.subsurface > 0.F)
            note(owner + ": a mapped subsurface weight is imported as its "
                         "value; paint the Subsurface channel for detail");
        const auto radius = input(bsdf, {"Subsurface Radius"});
        const double scale =
            file_.version() >= 400
                ? value(input(bsdf, {"Subsurface Scale"}), 0, 0.05)
                : 1.0;
        draw.subsurface_radius = {
            static_cast<float>(value(radius, 0, 1.0) * scale),
            static_cast<float>(value(radius, 1, 0.2) * scale),
            static_cast<float>(value(radius, 2, 0.1) * scale)};
    }
    const auto normal = input(bsdf, {"Normal"});
    draw.textures[3] = texture(normal, Extract::rgba, owner);

    // A Bump node's height map is the height channel.
    if (const auto bump = feed(normal);
        bump.node && bump.node.str("idname") == "ShaderNodeBump") {
        draw.textures[3] =
            texture(input(bump, {"Normal"}), Extract::rgba, owner);
        draw.textures[4] =
            texture(input(bump, {"Height"}), Extract::red, owner);
    }

    if (glass) {
        draw.metallic = 0.F;
        draw.bsdf.transmission = 1.F;
        draw.bsdf.ior = std::max(
            static_cast<float>(value(input(bsdf, {"IOR"}), 0, 1.45)), 1.F);
    }
    if (principled)
        read_principled_layers(bsdf, draw, owner);

    const auto glow =
        emission ? color : input(bsdf, {"Emission Color", "Emission"});
    const double s = value(input(bsdf, {"Emission Strength", "Strength"}), 0,
                           emission ? 1.0 : 0.0);
    if (emission) {
        draw.base_color = {0.F, 0.F, 0.F};
        draw.textures[0] = -1;
    }
    if (!glow.socket || s <= 0.0)
        return;
    // Blender's colours are linear, as BsdfInputs keeps them; a map stands
    // for the colour, at the same strength.
    draw.bsdf.emission_strength = static_cast<float>(s);
    const auto map = texture(glow, Extract::rgba, owner);
    if (map >= 0) {
        draw.textures[5] = map;
        return;
    }
    draw.bsdf.emission_color = {
        static_cast<float>(std::max(value(glow, 0, 0), 0.0)),
        static_cast<float>(std::max(value(glow, 1, 0), 0.0)),
        static_cast<float>(std::max(value(glow, 2, 0), 0.0))};
}

// The Principled BSDF's inputs beyond the metal/rough core, under Blender
// 4's names and the 3.x names they replaced. A linked input is read as its
// own value; only the base colour, roughness, metallic, normal and emission
// take maps.
void Importer::read_principled_layers(const Feed &bsdf, PreviewDraw &draw,
                                      const std::string &owner) {
    const auto number = [&](std::initializer_list<std::string_view> names,
                            double fallback, double lo, double hi) {
        return static_cast<float>(
            std::clamp(value(input(bsdf, names), 0, fallback), lo, hi));
    };
    const auto tint = [&](std::initializer_list<std::string_view> names) {
        const auto port = input(bsdf, names);
        // 3.x's tints were factors toward the base colour, not colours.
        if (!port.socket || port.socket.str("idname") == "NodeSocketFloat" ||
            port.socket.str("idname") == "NodeSocketFloatFactor")
            return Vec3{1.F, 1.F, 1.F};
        return Vec3{static_cast<float>(std::max(value(port, 0, 1), 0.0)),
                    static_cast<float>(std::max(value(port, 1, 1), 0.0)),
                    static_cast<float>(std::max(value(port, 2, 1), 0.0))};
    };
    auto &b = draw.bsdf;
    b.alpha = number({"Alpha"}, 1.0, 0.0, 1.0);
    b.transmission =
        number({"Transmission Weight", "Transmission"}, 0.0, 0.0, 1.0);
    b.ior = number({"IOR"}, 1.5, 1.0, 100.0);
    b.coat = number({"Coat Weight", "Clearcoat"}, 0.0, 0.0, 1.0);
    b.coat_roughness =
        number({"Coat Roughness", "Clearcoat Roughness"}, 0.03, 0.0, 1.0);
    b.sheen = number({"Sheen Weight", "Sheen"}, 0.0, 0.0, 1.0);
    b.sheen_roughness = number({"Sheen Roughness"}, 0.5, 0.0, 1.0);
    b.sheen_tint = tint({"Sheen Tint"});
    // 3.x's Specular was F0 / 0.08, which is the IOR level at IOR 1.5.
    b.specular_level =
        number({"Specular IOR Level", "Specular"}, 0.5, 0.0, 100.0);
    b.specular_tint = tint({"Specular Tint"});
    if (feed(input(bsdf, {"Coat Normal", "Clearcoat Normal"})).node ||
        number({"Anisotropic"}, 0.0, 0.0, 1.0) > 0.F)
        note(owner + ": coat normal and anisotropy not read");
}

// What drives `port`, following links through reroutes and into and out of
// node groups: a group node's output continues from the matching input of
// the group's output node, inside the group; a Group Input node continues
// from the matching input of the group node, outside. Returns the first
// other node, or, when the chain ends unlinked, the socket whose own value
// applies (a group node's input carries the value the group was given).
// NOLINTNEXTLINE(readability-function-size)
Importer::Feed Importer::feed(Port port) const {
    constexpr std::size_t kMaxGroupDepth = 16;
    for (int hops = 0; hops < 256 && port.socket; ++hops) {
        View link;
        const auto target = port.socket.block()->old;
        for (const auto &candidate : file_.list(port.tree, "links"))
            if (candidate.ptr("tosock") == target) {
                link = candidate;
                break;
            }
        const auto node = link ? link.deref("fromnode") : View{};
        if (!node)
            return {{}, {}, std::move(port)};
        const auto output = link.deref("fromsock");
        const auto idname = node.str("idname");
        const auto id = output.str("identifier");
        if (idname == "NodeReroute") {
            const auto inputs = file_.list(node, "inputs");
            port.socket = inputs.empty() ? View{} : inputs.front();
        } else if (idname == "ShaderNodeGroup") {
            const auto inner = node.deref("id");
            View exit;
            if (inner && port.groups.size() < kMaxGroupDepth)
                for (const auto &n : file_.list(inner, "nodes"))
                    if (n.str("idname") == "NodeGroupOutput" &&
                        (!exit || (n.i("flag") & kNodeDoOutput) != 0))
                        exit = n;
            if (!exit)
                return {node, output, std::move(port)};
            port.groups.emplace_back(port.tree, node);
            port.tree = inner;
            port.socket = socket_named(file_, exit, {id});
        } else if (idname == "NodeGroupInput") {
            if (port.groups.empty())
                return {{}, {}, {port.tree, {}, {}}};
            const auto [outer, group] = port.groups.back();
            port.groups.pop_back();
            port.tree = outer;
            port.socket = socket_named(file_, group, {id});
        } else {
            return {node, output, std::move(port)};
        }
    }
    return {{}, {}, std::move(port)};
}

Importer::Port
Importer::input(const Feed &at,
                std::initializer_list<std::string_view> names) const {
    return {at.at.tree, socket_named(file_, at.node, names), at.at.groups};
}

// A Mix node blends its inputs' values by its factor, which is exact while
// both are constants and otherwise their unlinked part. Any other linked
// socket this reader cannot follow keeps its own value.
double Importer::value(const Port &port, std::size_t index, double fallback,
                       int depth) const {
    const auto source = feed(port);
    if (!source.node)
        return socket_value(source.at.socket, index, fallback);
    const auto idname = source.node.str("idname");
    const bool legacy = idname == "ShaderNodeMixRGB";
    if (depth < 8 && (legacy || idname == "ShaderNodeMix")) {
        // ShaderNodeMix names its sockets by type: Result_Color from
        // A_Color and B_Color, and so on.
        const auto result = source.output.str("identifier");
        const auto suffix = result.starts_with("Result")
                                ? result.substr(std::string("Result").size())
                                : std::string("_Color");
        const auto k = suffix == "_Float" ? 0 : index;
        const std::string a = legacy ? "Color1" : "A" + suffix;
        const std::string b = legacy ? "Color2" : "B" + suffix;
        const double fac =
            std::clamp(value(input(source, {legacy ? "Fac" : "Factor_Float"}),
                             0, 0.5, depth + 1),
                       0.0, 1.0);
        const double from = value(input(source, {a}), k, fallback, depth + 1);
        const double to = value(input(source, {b}), k, fallback, depth + 1);
        return from + (to - from) * fac;
    }
    return socket_value(port.socket, index, fallback);
}

// NOLINTNEXTLINE(readability-function-size)
std::int32_t Importer::texture(const Port &port, Extract extract,
                               const std::string &owner) {
    auto source = feed(port);
    if (!source.node)
        return -1;
    auto idname = source.node.str("idname");
    if (idname == "ShaderNodeNormalMap") {
        source = feed(input(source, {"Color"}));
        if (!source.node)
            return -1;
        idname = source.node.str("idname");
    }
    if (idname == "ShaderNodeSeparateColor" ||
        idname == "ShaderNodeSeparateRGB") {
        const auto channel = source.output.str("identifier");
        extract = channel == "Red" || channel == "R"     ? Extract::red
                  : channel == "Green" || channel == "G" ? Extract::green
                                                         : Extract::blue;
        source = feed(input(source, {"Color", "Image"}));
        if (!source.node)
            return -1;
        idname = source.node.str("idname");
    }
    if (idname == "ShaderNodeBump")
        return -1; // read by the caller
    if (idname == "ShaderNodeMix" || idname == "ShaderNodeMixRGB") {
        note(owner + ": " + port.socket.str("identifier") +
             " is a Mix; its inputs' values were blended, not their maps");
        return -1;
    }
    if (idname != "ShaderNodeTexImage") {
        note(owner + ": " + port.socket.str("identifier") + " is driven by " +
             idname + "; used the socket's own value");
        return -1;
    }
    if (source.output.str("identifier") == "Alpha")
        extract = Extract::alpha;
    return image_texture(source.node.ptr("id"), extract, source.node);
}

// NOLINTNEXTLINE(readability-function-size)
std::int32_t Importer::image_texture(std::uint64_t address, Extract extract,
                                     const View &scope) {
    const auto key = std::pair{address, extract};
    if (const auto it = textures_.find(key); it != textures_.end())
        return it->second;
    textures_[key] = -1;
    const Block *block = file_.find(address, scope.block());
    const auto image = block ? file_.view(*block) : View{};
    if (!image)
        return -1;
    const auto name = id_name(image);
    const auto source = image.i("source");
    if (source == 6) {
        note("image " + name + ": UDIM tiles are not read");
        return -1;
    }
    const auto bytes = image_bytes(image);
    // A packed image reads whatever its source; a generated one otherwise
    // has no pixels in the file.
    if (bytes.empty() && source != 1) {
        note("image " + name + ": generated images are not read");
        return -1;
    }
    if (bytes.empty()) {
        note("image " + name + ": file not found (" + image.str("name") + ")");
        return -1;
    }
    int w = 0, h = 0, channels = 0;
    std::uint8_t *decoded = stbi_load_from_memory(
        bytes.data(), static_cast<int>(bytes.size()), &w, &h, &channels, 4);
    if (!decoded || w <= 0 || h <= 0) {
        if (decoded)
            stbi_image_free(decoded);
        note("image " + name + ": not a PNG or JPEG this reader decodes");
        return -1;
    }
    auto width = static_cast<std::uint32_t>(w);
    auto height = static_cast<std::uint32_t>(h);
    std::vector<std::uint8_t> rgba(decoded,
                                   decoded + std::size_t{width} * height * 4U);
    stbi_image_free(decoded);
    if (extract != Extract::rgba) {
        const std::size_t offset = static_cast<std::size_t>(extract) - 1U;
        for (std::size_t k = 0; k < rgba.size(); k += 4U) {
            const auto value = rgba[k + offset];
            rgba[k] = rgba[k + 1] = rgba[k + 2] = value;
            rgba[k + 3] = 255U;
        }
    }
    box_downsample(rgba, width, height, options_.max_texture_dim);
    // Files are stored top row first; PreviewTexture and Blender's UVs are
    // bottom-left.
    flip_rows(rgba, width, height);
    const auto index = static_cast<std::int32_t>(out_.textures.size());
    out_.textures.push_back({width, height, std::move(rgba)});
    ++report_.textures;
    textures_[key] = index;
    return index;
}

// An object whose material carries an Impasto stack gets that stack as
// its formwright paint layers (the first such material, as formwright paints
// one stack per object).
void Importer::add_impasto(const std::string &object,
                           const std::vector<std::uint64_t> &slots) {
    for (const auto &set : report_.painted)
        if (set.object == object ||
            std::find(set.shared.begin(), set.shared.end(), object) !=
                set.shared.end())
            return;
    std::vector<std::uint64_t> stacked;
    for (const auto address : slots) {
        auto [it, fresh] = impasto_stacks_.try_emplace(address);
        if (fresh)
            if (const Block *block = file_.find(address, nullptr))
                if (const auto mat = file_.view(*block))
                    it->second = blend::impasto_stack(file_, mat);
        if (it->second && std::find(stacked.begin(), stacked.end(), address) ==
                              stacked.end())
            stacked.push_back(address);
    }
    if (stacked.empty())
        return;
    if (stacked.size() > 1)
        note(object + ": several Impasto materials; formwright paints one "
                      "stack per object, so only the first was imported");
    // Objects sharing a material share one stack, as they do in Blender:
    // painting one shows on all of them.
    const auto address = stacked.front();
    if (const auto built = impasto_sets_.find(address);
        built != impasto_sets_.end()) {
        report_.painted[built->second].shared.push_back(object);
        apply_impasto_sss(address);
        return;
    }
    const Block *block = file_.find(address, nullptr);
    const auto owner = "Impasto " + id_name(file_.view(*block));
    std::optional<std::array<float, 3>> sss;
    report_.painted.push_back(blend::impasto_painted_set(
        *impasto_stacks_[address], object,
        [this](const std::string &name) { return image_named(name); }, owner,
        report_.warnings, &sss,
        [&](std::size_t done, std::size_t total) {
            if (done < total)
                progress("Impasto paint layers for " + object + "   (layer " +
                             std::to_string(done + 1) + " of " +
                             std::to_string(total) + ")",
                         kImpastoStepWeight);
        }));
    impasto_sets_[address] = report_.painted.size() - 1;
    if (sss)
        impasto_sss_[address] = *sss;
    apply_impasto_sss(address);
}

// The object being added is the last one; its draws run to the end.
void Importer::apply_impasto_sss(std::uint64_t address) {
    const auto found = impasto_sss_.find(address);
    if (found == impasto_sss_.end() || out_.objects.empty())
        return;
    const auto &r = found->second;
    for (auto d = out_.objects.back().first_draw; d < out_.draws.size(); ++d)
        out_.draws[d].subsurface_radius = {r[0], r[1], r[2]};
}

// A Blender image by name, decoded to straight RGBA8, bottom row first. A
// generated image (an Impasto canvas never painted) is its fill colour.
std::optional<blend::ImpastoImage>
Importer::image_named(const std::string &name) {
    if (images_by_name_.empty())
        for (const auto &image : file_.ids(blend::block_code('I', 'M')))
            images_by_name_.emplace(id_name(image), image);
    const auto found = images_by_name_.find(name);
    if (found == images_by_name_.end())
        return std::nullopt;
    const View &image = found->second;
    const auto bytes = image_bytes(image);
    blend::ImpastoImage out;
    if (bytes.empty()) {
        if (image.i("source") != 4)
            return std::nullopt;
        out.width = static_cast<std::uint32_t>(
            std::clamp<std::int64_t>(image.i("gen_x", 0, 1024), 1, 8192));
        out.height = static_cast<std::uint32_t>(
            std::clamp<std::int64_t>(image.i("gen_y", 0, 1024), 1, 8192));
        std::array<std::uint8_t, 4> fill{};
        for (std::size_t k = 0; k < 4; ++k)
            fill[k] = static_cast<std::uint8_t>(std::lround(
                std::clamp(image.f("gen_color", k), 0.F, 1.F) * 255.F));
        out.rgba.resize(std::size_t{out.width} * out.height * 4);
        for (std::size_t i = 0; i < out.rgba.size(); i += 4)
            std::copy(fill.begin(), fill.end(),
                      out.rgba.begin() + static_cast<std::ptrdiff_t>(i));
        return out;
    }
    int w = 0, h = 0, channels = 0;
    std::uint8_t *decoded = stbi_load_from_memory(
        bytes.data(), static_cast<int>(bytes.size()), &w, &h, &channels, 4);
    if (!decoded || w <= 0 || h <= 0) {
        if (decoded)
            stbi_image_free(decoded);
        return std::nullopt;
    }
    out.width = static_cast<std::uint32_t>(w);
    out.height = static_cast<std::uint32_t>(h);
    out.rgba.assign(decoded,
                    decoded + std::size_t{out.width} * out.height * 4);
    stbi_image_free(decoded);
    flip_rows(out.rgba, out.width, out.height);
    return out;
}

// Packed bytes when the image is packed, else the file, looked for where the
// path says and then beside the .blend.
std::vector<std::uint8_t> Importer::image_bytes(const View &image) {
    auto packed = image.deref("packedfile");
    if (!packed)
        for (const auto &entry : file_.list(image, "packedfiles"))
            if ((packed = entry.deref("packedfile")))
                break;
    if (packed) {
        const auto data = file_.bytes_at(packed.ptr("data"), packed.block());
        const auto size = static_cast<std::size_t>(
            std::max<std::int64_t>(0, packed.i("size")));
        return {data.begin(), data.begin() + static_cast<std::ptrdiff_t>(
                                                 std::min(size, data.size()))};
    }
    auto path = image.str("name");
    if (path.empty())
        return {};
    std::replace(path.begin(), path.end(), '\\', '/');
    std::vector<std::filesystem::path> tries;
    if (path.starts_with("//"))
        tries.push_back(dir_ / path.substr(2));
    else
        tries.emplace_back(path);
    const auto leaf = std::filesystem::path(path).filename();
    tries.push_back(dir_ / leaf);
    tries.push_back(dir_ / "textures" / leaf);
    for (const auto &candidate : tries) {
        std::error_code error;
        if (std::filesystem::is_regular_file(candidate, error))
            return read_file(candidate);
    }
    return {};
}

std::int32_t Importer::solid_texture(Vec3 coded_rgb) {
    const auto byte = [](float c) {
        return static_cast<std::uint8_t>(
            std::lround(std::clamp(c, 0.F, 1.F) * 255.F));
    };
    const auto index = static_cast<std::int32_t>(out_.textures.size());
    out_.textures.push_back(
        {1,
         1,
         {byte(coded_rgb.x), byte(coded_rgb.y), byte(coded_rgb.z), 255}});
    ++report_.textures;
    return index;
}

void Importer::add_light(const View &ob, const View &light,
                         const Mat4 &world) {
    PreviewLight out;
    const auto type = light.i("type");
    const std::array<double, 3> origin{0, 0, 0}, down{0, 0, -1};
    out.position = y_up(world.point(origin.data()));
    out.direction =
        normalized(y_up(world.vector(down.data())), {0.F, -1.F, 0.F});
    out.color = {light.f("r", 0, 1.F), light.f("g", 0, 1.F),
                 light.f("b", 0, 1.F)};
    // Watts for point and spot, irradiance for sun, as the export script
    // passes them; 5.x adds an exposure in stops. 4.0 moved the energy to
    // energy_new, leaving `energy` behind for older readers.
    const auto energy =
        light.f(light.has("energy_new") ? "energy_new" : "energy", 0, 10.F);
    out.intensity =
        static_cast<float>(energy * std::exp2(light.f("exposure")));
    out.type = type == kLightSun    ? PreviewLightType::directional
               : type == kLightSpot ? PreviewLightType::spot
               : type == kLightArea ? PreviewLightType::area
                                    : PreviewLightType::point;
    if (type == kLightSpot) {
        // spotsize is the whole cone; blend eases the edge inwards.
        const double outer = light.f("spotsize", 0, 0.785F) * 0.5;
        const double inner = outer * (1.0 - light.f("spotblend", 0, 0.15F));
        out.outer_cos = static_cast<float>(std::cos(outer));
        out.inner_cos = static_cast<float>(std::cos(inner));
    }
    // A point or spot light's soft size, "radius" since 2.8 and area_size
    // before; a sun's angular diameter.
    out.radius =
        std::max(static_cast<float>(light.f(
                     light.has("radius") ? "radius" : "area_size", 0, 0.F)),
                 0.F);
    out.angle =
        std::max(static_cast<float>(light.f("sun_angle", 0, 0.F)), 0.F);
    if (type == kLightArea) {
        // Blender's shapes: square 0, rectangle 1, disk 4, ellipse 5. The
        // panel is sized in the object's space, so its scale stretches it.
        const auto shape = light.i("area_shape");
        out.shape = shape == 1   ? AreaShape::rectangle
                    : shape == 4 ? AreaShape::disk
                    : shape == 5 ? AreaShape::ellipse
                                 : AreaShape::square;
        const std::array<double, 3> x{1, 0, 0}, y{0, 1, 0};
        const auto wx = world.vector(x.data()), wy = world.vector(y.data());
        const auto length = [](const auto &v) {
            return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        };
        out.axis = normalized(y_up(wx), {1.F, 0.F, 0.F});
        const double size =
            static_cast<double>(light.f("area_size", 0, 0.25F));
        out.size = static_cast<float>(std::max(size * length(wx), 1e-6));
        const bool two = out.shape == AreaShape::rectangle ||
                         out.shape == AreaShape::ellipse;
        out.size_y = static_cast<float>(std::max(
            (two ? static_cast<double>(light.f("area_sizey", 0, 0.25F))
                 : size) *
                length(wy),
            1e-6));
        if (!two && std::abs(length(wx) - length(wy)) > 1e-6 * length(wx)) {
            // A square stretched by its object is a rectangle.
            out.shape = out.shape == AreaShape::square ? AreaShape::rectangle
                                                       : AreaShape::ellipse;
        }
    }
    if (type != kLightPoint && type != kLightSun && type != kLightSpot &&
        type != kLightArea)
        note(id_name(ob) + ": light type " + std::to_string(type) +
             " approximated as a point light");
    out_.lights.push_back(out);
}

void Importer::add_camera(const View &cam, const Mat4 &world) {
    PreviewCamera out;
    const std::array<double, 3> origin{0, 0, 0}, ahead{0, 0, -1}, up{0, 1, 0};
    out.position = y_up(world.point(origin.data()));
    out.direction =
        normalized(y_up(world.vector(ahead.data())), {0.F, 0.F, -1.F});
    out.up = normalized(y_up(world.vector(up.data())), {0.F, 1.F, 0.F});
    out.near_clip = cam.f("clipsta", 0, 0.1F);
    out.far_clip = cam.f("clipend", 0, 1000.F);
    out.orthographic = cam.i("type") == 1;
    // drawsize, scaled as Blender scales it: by the object's matrix.
    const std::array<double, 3> unit_x{1, 0, 0};
    const auto sx = world.vector(unit_x.data());
    out.display_size = static_cast<float>(
        cam.f("drawsize", 0, 1.F) *
        std::sqrt(sx[0] * sx[0] + sx[1] * sx[1] + sx[2] * sx[2]));
    if (!(out.display_size > 0.F))
        out.display_size = 1.F;
    const auto fit = cam.i("sensor_fit");
    // Which frame edge the sensor (or ortho scale) spans.
    const bool spans_height = fit == 2 || (fit == 0 && aspect_ < 1.0);
    if (out.orthographic) {
        const double scale = cam.f("ortho_scale", 0, 6.F);
        out.orthographic_scale =
            static_cast<float>(spans_height ? scale : scale / aspect_);
    } else {
        const double lens = std::max(1e-3F, cam.f("lens", 0, 50.F));
        const double sensor =
            fit == 2 ? cam.f("sensor_y", 0, 24.F) : cam.f("sensor_x", 0, 36.F);
        const double half = std::atan(sensor / (2.0 * lens));
        out.vertical_fov = static_cast<float>(
            spans_height ? 2.0 * half
                         : 2.0 * std::atan(std::tan(half) / aspect_));
    }
    read_depth_of_field(cam, world, out);
    out_.cameras.push_back(out);
}

// Blender 2.8's CameraDOFSettings. A focus object sets the distance as
// Cycles takes it: the object's origin projected on the view axis.
void Importer::read_depth_of_field(const View &cam, const Mat4 &world,
                                   PreviewCamera &out) {
    const auto dof = cam.sub("dof");
    if (!dof)
        return;
    constexpr std::int64_t kDofEnabled = 1;
    out.dof = (dof.i("flag") & kDofEnabled) != 0;
    out.fstop = std::max(dof.f("aperture_fstop", 0, 2.8F), 1e-3F);
    double distance = dof.f("focus_distance", 0, 10.F);
    if (const auto target = dof.deref("focus_object")) {
        const std::array<double, 3> origin{0, 0, 0}, ahead{0, 0, -1};
        const auto at = world_matrix(target).point(origin.data());
        const auto from = world.point(origin.data());
        const auto view = world.vector(ahead.data());
        const double length = std::sqrt(view[0] * view[0] + view[1] * view[1] +
                                        view[2] * view[2]);
        if (length > 0.0)
            distance = std::abs((at[0] - from[0]) * view[0] +
                                (at[1] - from[1]) * view[1] +
                                (at[2] - from[2]) * view[2]) /
                       length;
    }
    out.focus_distance = static_cast<float>(std::max(distance, 1e-4));
    // Cycles reads fewer than 3 blades as round.
    const auto blades = dof.i("aperture_blades");
    out.aperture_blades =
        blades >= 3
            ? static_cast<std::uint32_t>(std::min<std::int64_t>(blades, 64))
            : 0U;
    const double rotation = dof.f("aperture_rotation", 0, 0.F);
    out.aperture_rotation =
        std::isfinite(rotation) ? static_cast<float>(rotation) : 0.F;
    const double ratio = dof.f("aperture_ratio", 0, 1.F);
    out.aperture_ratio = std::isfinite(ratio) && ratio > 0.0
                             ? static_cast<float>(std::max(ratio, 0.01))
                             : 1.F;
    // The distance above is where the object was saved; the render follows
    // it from where it is (PreviewCamera::focus_object).
    if (const auto target = dof.ptr("focus_object"); target != 0)
        focus_links_.emplace_back(out_.cameras.size(), target);
}

void Importer::read_ambient(const View &scene) {
    const auto world = scene.deref("world");
    if (!world)
        return;
    std::array<double, 3> color{world.f("horr", 0, 0.05F),
                                world.f("horg", 0, 0.05F),
                                world.f("horb", 0, 0.05F)};
    if (const auto tree = world.deref("nodetree"))
        for (const auto &node : file_.list(tree, "nodes"))
            if (node.str("idname") == "ShaderNodeBackground") {
                const Feed background{node, {}, {tree, {}, {}}};
                const auto c = input(background, {"Color"});
                const double s = value(input(background, {"Strength"}), 0, 1);
                if (feed(c).node)
                    note("world " + id_name(world) +
                         ": background texture not read; used its colour");
                for (std::size_t k = 0; k < 3; ++k)
                    color[k] = value(c, k, color[k]) * s;
                break;
            }
    out_.ambient = {static_cast<float>(color[0]), static_cast<float>(color[1]),
                    static_cast<float>(color[2])};
}

} // namespace

PreviewScene import_blend(const std::filesystem::path &path,
                          const BlendImportOptions &options,
                          BlendImportReport *report) {
    BlendImportReport local;
    auto &r = report ? *report : local;
    if (options.progress)
        options.progress({"Reading and decompressing the file", 0, 0});
    const auto file = blend::BlendFile::open(path);
    r.blender_version = file.version();
    r.compressed = file.compressed();
    Importer importer(file, path.parent_path(), options, r);
    return importer.run();
}

bool is_blend_path(const std::filesystem::path &path) {
    auto ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return ext == ".blend";
}

} // namespace dcc
