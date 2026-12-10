#include "dcc/gltf_io.hpp"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wold-style-cast"
#elif defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include "cgltf.h"
#include "stb_image.h"
#include "stb_image_write.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <unordered_map>

namespace dcc {
namespace {

// The KHR_materials_* extensions a draw needs: those whose inputs differ
// from glTF's defaults.
bool needs_transmission(const BsdfInputs &b) { return b.transmission > 0.F; }
bool needs_ior(const BsdfInputs &b) { return b.ior != 1.5F; }
bool needs_clearcoat(const BsdfInputs &b) { return b.coat > 0.F; }
bool needs_sheen(const BsdfInputs &b) { return b.sheen > 0.F; }
bool needs_specular(const BsdfInputs &b) {
    return b.specular_level != 0.5F || b.specular_tint != Vec3{1.F, 1.F, 1.F};
}
// glTF's emissiveFactor stops at 1; past it the strength extension says
// how bright.
float emission_peak(const BsdfInputs &b, bool texture) {
    const float colour =
        texture ? 1.F
                : std::max({b.emission_color.x, b.emission_color.y,
                            b.emission_color.z});
    return colour * b.emission_strength;
}
bool needs_emissive_strength(const BsdfInputs &b, bool texture) {
    return emission_peak(b, texture) > 1.F;
}

std::vector<std::string_view>
gltf_extensions_used(const std::vector<PreviewDraw> &draws, bool lights) {
    std::vector<std::string_view> used;
    if (lights)
        used.emplace_back("KHR_lights_punctual");
    const auto any = [&](auto needs) {
        return std::any_of(draws.begin(), draws.end(),
                           [&](const auto &d) { return needs(d); });
    };
    if (any([](const PreviewDraw &d) { return needs_transmission(d.bsdf); }))
        used.emplace_back("KHR_materials_transmission");
    if (any([](const PreviewDraw &d) { return needs_ior(d.bsdf); }))
        used.emplace_back("KHR_materials_ior");
    if (any([](const PreviewDraw &d) { return needs_clearcoat(d.bsdf); }))
        used.emplace_back("KHR_materials_clearcoat");
    if (any([](const PreviewDraw &d) { return needs_sheen(d.bsdf); }))
        used.emplace_back("KHR_materials_sheen");
    if (any([](const PreviewDraw &d) { return needs_specular(d.bsdf); }))
        used.emplace_back("KHR_materials_specular");
    if (any([](const PreviewDraw &d) {
            return needs_emissive_strength(d.bsdf, d.textures[5] >= 0);
        }))
        used.emplace_back("KHR_materials_emissive_strength");
    return used;
}

// A material's emission, alpha mode and extensions, after its textures.
// NOLINTNEXTLINE(readability-function-size)
void write_gltf_bsdf(std::ostream &json, const BsdfInputs &b, bool texture) {
    const float peak = emission_peak(b, texture);
    if (peak > 0.F) {
        // The factor carries the colour (at most 1); the strength the rest.
        const float scale = peak > 1.F ? 1.F / peak : 1.F;
        const float s = b.emission_strength;
        const Vec3 f =
            texture ? Vec3{s, s, s}
                    : Vec3{b.emission_color.x * s, b.emission_color.y * s,
                           b.emission_color.z * s};
        json << ",\"emissiveFactor\":[" << f.x * scale << ',' << f.y * scale
             << ',' << f.z * scale << ']';
    }
    if (b.alpha_mode == AlphaMode::clip)
        json << ",\"alphaMode\":\"MASK\",\"alphaCutoff\":" << b.alpha_cutoff;
    else if (b.alpha_mode == AlphaMode::blend)
        json << ",\"alphaMode\":\"BLEND\"";
    std::vector<std::string> parts;
    const auto number = [](float v) {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(std::numeric_limits<float>::max_digits10)
            << v;
        return out.str();
    };
    if (needs_transmission(b))
        parts.push_back("\"KHR_materials_transmission\":{"
                        "\"transmissionFactor\":" +
                        number(b.transmission) + "}");
    if (needs_ior(b))
        parts.push_back("\"KHR_materials_ior\":{\"ior\":" + number(b.ior) +
                        "}");
    if (needs_clearcoat(b))
        parts.push_back("\"KHR_materials_clearcoat\":{\"clearcoatFactor\":" +
                        number(b.coat) + ",\"clearcoatRoughnessFactor\":" +
                        number(b.coat_roughness) + "}");
    if (needs_sheen(b))
        parts.push_back(
            "\"KHR_materials_sheen\":{\"sheenColorFactor\":[" +
            number(b.sheen_tint.x * b.sheen) + "," +
            number(b.sheen_tint.y * b.sheen) + "," +
            number(b.sheen_tint.z * b.sheen) +
            "],\"sheenRoughnessFactor\":" + number(b.sheen_roughness) + "}");
    if (needs_specular(b))
        parts.push_back(
            "\"KHR_materials_specular\":{\"specularFactor\":" +
            number(b.specular_level * 2.F) + ",\"specularColorFactor\":[" +
            number(b.specular_tint.x) + "," + number(b.specular_tint.y) + "," +
            number(b.specular_tint.z) + "]}");
    if (needs_emissive_strength(b, texture))
        parts.push_back("\"KHR_materials_emissive_strength\":{"
                        "\"emissiveStrength\":" +
                        number(peak) + "}");
    if (parts.empty())
        return;
    json << ",\"extensions\":{";
    for (std::size_t i = 0; i < parts.size(); ++i)
        json << (i != 0U ? "," : "") << parts[i];
    json << '}';
}

// cgltf trusts several sizes while loading and validating. Keep hostile
// documents from turning a tiny JSON file into an allocation or an undefined
// unaligned load before cgltf_validate gets a chance to reject it.
constexpr std::uint64_t kMaxGltfBytes = 512ULL * 1024ULL * 1024ULL;
constexpr cgltf_size kMaxAccessorElements = 64ULL * 1024ULL * 1024ULL;

// cgltf's own reader opens whatever a buffer URI names. An empty URI names
// the glTF's folder, which fopen opens on Linux and ftell sizes at 2^63, so
// the reader asked for an exabyte. This one reads regular files only, never
// past kMaxGltfBytes, and never a byteLength the file does not hold. It
// allocates with malloc, which cgltf's default release frees.
cgltf_result read_gltf_file(const cgltf_memory_options * /*memory*/,
                            const cgltf_file_options * /*file*/,
                            const char *path, cgltf_size *size, void **data) {
    std::error_code error;
    const std::filesystem::path file_path(path);
    if (!std::filesystem::is_regular_file(file_path, error))
        return cgltf_result_file_not_found;
    const auto on_disk = std::filesystem::file_size(file_path, error);
    if (error)
        return cgltf_result_io_error;
    const cgltf_size wanted = size != nullptr && *size != 0 ? *size : on_disk;
    if (wanted > on_disk || wanted > kMaxGltfBytes)
        return cgltf_result_io_error;
    std::FILE *file = std::fopen(path, "rb");
    if (file == nullptr)
        return cgltf_result_file_not_found;
    void *bytes = std::malloc(wanted == 0 ? 1 : wanted);
    if (bytes == nullptr) {
        std::fclose(file);
        return cgltf_result_out_of_memory;
    }
    const bool read_all = std::fread(bytes, 1, wanted, file) == wanted;
    std::fclose(file);
    if (!read_all) {
        std::free(bytes);
        return cgltf_result_io_error;
    }
    if (size != nullptr)
        *size = wanted;
    *data = bytes;
    return cgltf_result_success;
}

void preflight_gltf_file(const std::filesystem::path &path) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec)
        throw std::runtime_error("Cannot stat glTF: " + path.string());
    if (size > kMaxGltfBytes)
        throw std::runtime_error("glTF exceeds safety byte limit: " +
                                 path.string());

    // This is deliberately a narrow lexical check. cgltf owns full JSON
    // parsing, but it allocates a declared buffer's byteLength before
    // validation. Reject absurd byteLength values while the input is still
    // just text.
    std::ifstream in(path, std::ios::binary);
    std::string source((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
    constexpr std::string_view key = "\"byteLength\"";
    for (std::size_t at = source.find(key); at != std::string::npos;
         at = source.find(key, at + key.size())) {
        std::size_t cursor = at + key.size();
        while (cursor < source.size() &&
               std::isspace(static_cast<unsigned char>(source[cursor])))
            ++cursor;
        if (cursor >= source.size() || source[cursor++] != ':')
            continue;
        while (cursor < source.size() &&
               std::isspace(static_cast<unsigned char>(source[cursor])))
            ++cursor;
        const auto first = source.data() + cursor;
        const auto last = source.data() + source.size();
        std::uint64_t value = 0;
        const auto parsed = std::from_chars(first, last, value);
        if (parsed.ec == std::errc::result_out_of_range ||
            (parsed.ec == std::errc{} && value > kMaxGltfBytes))
            throw std::runtime_error("glTF byteLength exceeds safety limit: " +
                                     path.string());
        if (parsed.ec != std::errc{} || parsed.ptr == first ||
            (parsed.ptr < last &&
             !std::isspace(static_cast<unsigned char>(*parsed.ptr)) &&
             *parsed.ptr != ',' && *parsed.ptr != '}' && *parsed.ptr != ']'))
            throw std::runtime_error("invalid glTF byteLength: " +
                                     path.string());
    }
}

std::size_t component_bytes(cgltf_component_type type) {
    switch (type) {
    case cgltf_component_type_r_8:
    case cgltf_component_type_r_8u:
        return 1;
    case cgltf_component_type_r_16:
    case cgltf_component_type_r_16u:
        return 2;
    case cgltf_component_type_r_32u:
    case cgltf_component_type_r_32f:
        return 4;
    default:
        return 0;
    }
}

std::size_t type_components(cgltf_type type) {
    switch (type) {
    case cgltf_type_scalar:
        return 1;
    case cgltf_type_vec2:
        return 2;
    case cgltf_type_vec3:
        return 3;
    case cgltf_type_vec4:
        return 4;
    case cgltf_type_mat2:
        return 4;
    case cgltf_type_mat3:
        return 9;
    case cgltf_type_mat4:
        return 16;
    default:
        return 0;
    }
}

// NOLINTNEXTLINE
void preflight_gltf_accessors(const cgltf_data &data,
                              const std::string &path) {
    for (cgltf_size i = 0; i < data.buffers_count; ++i)
        if (data.buffers[i].size > kMaxGltfBytes)
            throw std::runtime_error("glTF buffer exceeds safety limit: " +
                                     path);
    for (cgltf_size i = 0; i < data.accessors_count; ++i) {
        const auto &accessor = data.accessors[i];
        if (accessor.count > kMaxAccessorElements)
            throw std::runtime_error(
                "glTF accessor element count exceeds safety limit: " + path);
        const auto bytes = component_bytes(accessor.component_type);
        const auto components = type_components(accessor.type);
        if (bytes == 0 || components == 0)
            continue;
        if (!accessor.buffer_view)
            continue;
        const auto &view = *accessor.buffer_view;
        const auto absolute = view.offset + accessor.offset;
        if (absolute < view.offset || absolute % bytes != 0 ||
            (accessor.stride != 0 && accessor.stride % bytes != 0))
            throw std::runtime_error(
                "glTF accessor has misaligned byte offset: " + path);
        const auto element = bytes * components;
        if (accessor.count > 0 &&
            accessor.count - 1 >
                (std::numeric_limits<cgltf_size>::max() - element) /
                    (accessor.stride ? accessor.stride : element))
            throw std::runtime_error("glTF accessor range overflows: " + path);
        const auto stride = accessor.stride ? accessor.stride : element;
        const auto needed =
            accessor.count == 0 ? 0 : (accessor.count - 1) * stride + element;
        if (accessor.offset > view.size ||
            needed > view.size - accessor.offset)
            throw std::runtime_error("glTF accessor exceeds bufferView: " +
                                     path);
    }
}

// Which scalar an imported image contributes. glTF's metallic-roughness
// texture carries two independent channels in one image, and the renderer
// binds one texture per channel, so the same image is imported twice under two
// roles.
enum class Extract : std::uint8_t { rgba, green, blue };

struct GltfDeleter {
    void operator()(cgltf_data *d) const noexcept {
        if (d)
            cgltf_free(d);
    }
};
using GltfPtr = std::unique_ptr<cgltf_data, GltfDeleter>;

std::string base64_encode(const std::vector<std::uint8_t> &bytes) {
    constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2U) / 3U * 4U);
    for (std::size_t i = 0; i < bytes.size(); i += 3U) {
        const std::size_t left = bytes.size() - i;
        const std::uint32_t value =
            (static_cast<std::uint32_t>(bytes[i]) << 16U) |
            (left > 1U ? static_cast<std::uint32_t>(bytes[i + 1U]) << 8U
                       : 0U) |
            (left > 2U ? static_cast<std::uint32_t>(bytes[i + 2U]) : 0U);
        out.push_back(alphabet[(value >> 18U) & 63U]);
        out.push_back(alphabet[(value >> 12U) & 63U]);
        out.push_back(left > 1U ? alphabet[(value >> 6U) & 63U] : '=');
        out.push_back(left > 2U ? alphabet[value & 63U] : '=');
    }
    return out;
}

std::string json_string(std::string_view value) {
    constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(value.size() + 2U);
    out.push_back('"');
    for (const char raw : value) {
        const auto c = static_cast<unsigned char>(raw);
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (c < 0x20U) {
                out += "\\u00";
                out.push_back(hex[c >> 4U]);
                out.push_back(hex[c & 0x0fU]);
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
    }
    out.push_back('"');
    return out;
}

std::vector<std::uint8_t> read_file(const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in)
        throw std::runtime_error("Cannot open " + path.string());
    const auto size = in.tellg();
    if (size < 0)
        throw std::runtime_error("Cannot size " + path.string());
    in.seekg(0);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    if (!bytes.empty() && !in.read(reinterpret_cast<char *>(bytes.data()),
                                   static_cast<std::streamsize>(bytes.size())))
        throw std::runtime_error("Cannot read " + path.string());
    return bytes;
}

// Area average rather than the nearest-neighbour drop the Blender path used,
// so a downscaled map loses resolution instead of gaining aliasing.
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

// glTF's UV origin is top-left, PreviewTexture stores bottom-left. Converting
// the image keeps UVs verbatim, which matters because those UVs are what the
// paint atlas and the seam derivation later work in.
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

void png_sink(void *context, void *data, int size) {
    if (!context || !data || size <= 0)
        return;
    auto &bytes = *static_cast<std::vector<std::uint8_t> *>(context);
    const auto *first = static_cast<const std::uint8_t *>(data);
    bytes.insert(bytes.end(), first, first + size);
}

std::vector<std::uint8_t> encode_preview_png(std::uint32_t width,
                                             std::uint32_t height,
                                             std::vector<std::uint8_t> rgba) {
    // Preview textures are bottom-left; PNG scanlines are top-left.
    flip_rows(rgba, width, height);
    std::vector<std::uint8_t> png;
    if (!stbi_write_png_to_func(png_sink, &png, static_cast<int>(width),
                                static_cast<int>(height), 4, rgba.data(),
                                static_cast<int>(width * 4U)) ||
        png.empty())
        throw std::runtime_error("could not encode glTF texture as PNG");
    return png;
}

std::array<float, 16> pose_matrix(Vec3 position, Vec3 direction, Vec3 up) {
    const auto normalize = [](Vec3 value, const char *what) {
        const float length = std::sqrt(value.x * value.x + value.y * value.y +
                                       value.z * value.z);
        if (!std::isfinite(length) || length <= 1.0e-6F)
            throw std::runtime_error(std::string("glTF export ") + what +
                                     " is degenerate");
        return Vec3{value.x / length, value.y / length, value.z / length};
    };
    const auto cross = [](Vec3 a, Vec3 b) {
        return Vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
                    a.x * b.y - a.y * b.x};
    };
    const auto forward = normalize(direction, "view direction");
    const auto right = normalize(cross(forward, up), "up vector");
    const auto actual_up = cross(right, forward);
    return {right.x,     right.y,     right.z,     0.F,
            actual_up.x, actual_up.y, actual_up.z, 0.F,
            -forward.x,  -forward.y,  -forward.z,  0.F,
            position.x,  position.y,  position.z,  1.F};
}

std::array<float, 16> light_pose_matrix(const PreviewLight &light) {
    if (light.type == PreviewLightType::point)
        return {1.F,
                0.F,
                0.F,
                0.F,
                0.F,
                1.F,
                0.F,
                0.F,
                0.F,
                0.F,
                1.F,
                0.F,
                light.position.x,
                light.position.y,
                light.position.z,
                1.F};
    const float vertical = std::abs(light.direction.y);
    return pose_matrix(light.position, light.direction,
                       vertical < 0.999F ? Vec3{0.F, 1.F, 0.F}
                                         : Vec3{1.F, 0.F, 0.F});
}

// Raw bytes for an image, wherever glTF put them: a GLB buffer view, a base64
// data URI, or a file beside the document.
// NOLINTNEXTLINE(readability-function-size)
auto image_source_bytes(const cgltf_image &image,
                        const std::filesystem::path &base_dir)
    -> std::vector<std::uint8_t> {
    if (image.buffer_view && image.buffer_view->buffer &&
        image.buffer_view->buffer->data) {
        const auto *start = static_cast<const std::uint8_t *>(
                                image.buffer_view->buffer->data) +
                            image.buffer_view->offset;
        return {start, start + image.buffer_view->size};
    }
    if (!image.uri)
        return {};
    const std::string uri = image.uri;
    if (uri.rfind("data:", 0) == 0) {
        const auto comma = uri.find(',');
        if (comma == std::string::npos ||
            uri.find(";base64") == std::string::npos)
            return {};
        const auto payload = uri.substr(comma + 1);
        if (payload.size() < 4 || payload.size() % 4 != 0)
            return {};
        // cgltf's `size` is the DECODED length: it reads exactly enough
        // characters to fill that many bytes, so the padding must be
        // subtracted or it runs off the end of the string.
        std::size_t pad = 0;
        if (payload.back() == '=')
            ++pad;
        if (payload.size() >= 2 && payload[payload.size() - 2] == '=')
            ++pad;
        const std::size_t decoded_size = payload.size() / 4 * 3 - pad;
        void *decoded = nullptr;
        cgltf_options options{};
        if (cgltf_load_buffer_base64(&options, decoded_size, payload.c_str(),
                                     &decoded) != cgltf_result_success ||
            decoded == nullptr)
            return {};
        std::vector<std::uint8_t> bytes(static_cast<std::uint8_t *>(decoded),
                                        static_cast<std::uint8_t *>(decoded) +
                                            decoded_size);
        free(decoded);
        return bytes;
    }
    std::string decoded_uri = uri;
    cgltf_decode_uri(decoded_uri.data());
    decoded_uri.resize(std::strlen(decoded_uri.c_str()));
    std::error_code ec;
    const auto file = base_dir / std::filesystem::path(decoded_uri);
    if (!std::filesystem::exists(file, ec))
        return {};
    return read_file(file);
}

Vec3 transform_point(const cgltf_float m[16], Vec3 p) {
    return {m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12],
            m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
            m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]};
}
Vec3 transform_vector(const cgltf_float m[16], Vec3 p) {
    const Vec3 out{m[0] * p.x + m[4] * p.y + m[8] * p.z,
                   m[1] * p.x + m[5] * p.y + m[9] * p.z,
                   m[2] * p.x + m[6] * p.y + m[10] * p.z};
    const float length =
        std::sqrt(out.x * out.x + out.y * out.y + out.z * out.z);
    return length > 0.F ? Vec3{out.x / length, out.y / length, out.z / length}
                        : Vec3{0.F, -1.F, 0.F};
}

// Inverse transpose of the upper 3x3, so non-uniform scale does not shear
// normals off the surface. Falls back to the plain basis when singular.
void normal_basis(const cgltf_float m[16], float out[9]) {
    const float a = m[0], b = m[4], c = m[8];
    const float d = m[1], e = m[5], f = m[9];
    const float g = m[2], h = m[6], i = m[10];
    const float det =
        a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (std::abs(det) < 1e-20F) {
        const float basis[9]{a, b, c, d, e, f, g, h, i};
        std::copy_n(basis, 9, out);
        return;
    }
    const float inv = 1.0F / det;
    // Transpose of the inverse, written out directly.
    out[0] = (e * i - f * h) * inv;
    out[1] = (f * g - d * i) * inv;
    out[2] = (d * h - e * g) * inv;
    out[3] = (c * h - b * i) * inv;
    out[4] = (a * i - c * g) * inv;
    out[5] = (b * g - a * h) * inv;
    out[6] = (b * f - c * e) * inv;
    out[7] = (c * d - a * f) * inv;
    out[8] = (a * e - b * d) * inv;
}

// `n` is row-major, as normal_basis writes it. (Read column-major, it
// turned imported normals the inverse way: a node rotated 30 degrees came
// in with its normals at -30.)
Vec3 transform_normal(const float n[9], Vec3 v) {
    Vec3 out{n[0] * v.x + n[1] * v.y + n[2] * v.z,
             n[3] * v.x + n[4] * v.y + n[5] * v.z,
             n[6] * v.x + n[7] * v.y + n[8] * v.z};
    const float len = std::sqrt(out.x * out.x + out.y * out.y + out.z * out.z);
    return len > 0.0F ? Vec3{out.x / len, out.y / len, out.z / len}
                      : Vec3{0.0F, 1.0F, 0.0F};
}

class Importer {
  public:
    Importer(const cgltf_data &data, std::filesystem::path base_dir,
             const GltfImportOptions &options, GltfImportReport &report)
        : data_(data), base_dir_(std::move(base_dir)), options_(options),
          report_(report) {}

    PreviewScene run() {
        // Nodes are walked from the roots of the default scene so parent
        // indices in the outliner match the file's own hierarchy.
        const cgltf_scene *scene =
            data_.scene ? data_.scene
                        : (data_.scenes_count ? &data_.scenes[0] : nullptr);
        if (scene)
            for (cgltf_size i = 0; i < scene->nodes_count; ++i)
                visit(*scene->nodes[i], -1);
        else
            for (cgltf_size i = 0; i < data_.nodes_count; ++i)
                if (!data_.nodes[i].parent)
                    visit(data_.nodes[i], -1);
        if (out_.vertices.empty())
            throw std::runtime_error("glTF contains no triangle geometry");
        return std::move(out_);
    }

  private:
    // NOLINTNEXTLINE(readability-function-size)
    void visit(const cgltf_node &node, std::int32_t parent) {
        const auto index = static_cast<std::int32_t>(out_.objects.size());
        PreviewObject object;
        object.name = node.name ? node.name : "Node";
        if (node.name)
            object.name.resize(cgltf_decode_string(object.name.data()));
        object.parent = parent;
        object.kind = PreviewNodeKind::object;
        object.type = node.mesh     ? PreviewObjectType::mesh
                      : node.light  ? PreviewObjectType::light
                      : node.camera ? PreviewObjectType::camera
                                    : PreviewObjectType::empty;
        object.first_draw = static_cast<std::uint32_t>(out_.draws.size());
        // The node's world matrix. Geometry below is baked through it; export
        // divides it back out, so the node and its mesh round-trip as they
        // were written instead of as an identity node over world vertices.
        {
            cgltf_float world[16];
            cgltf_node_transform_world(&node, world);
            for (std::size_t i = 0; i < 16; ++i)
                object.rest[i] = world[i];
        }
        out_.objects.push_back(object);

        if (node.light) {
            cgltf_float world[16];
            cgltf_node_transform_world(&node, world);
            PreviewLight light;
            light.type = node.light->type == cgltf_light_type_point
                             ? PreviewLightType::point
                         : node.light->type == cgltf_light_type_spot
                             ? PreviewLightType::spot
                             : PreviewLightType::directional;
            light.color = {node.light->color[0], node.light->color[1],
                           node.light->color[2]};
            light.intensity = node.light->intensity;
            light.position = transform_point(world, {});
            light.direction = transform_vector(world, {0.F, 0.F, -1.F});
            light.inner_cos = std::cos(node.light->spot_inner_cone_angle);
            light.outer_cos = std::cos(node.light->spot_outer_cone_angle);
            out_.lights.push_back(light);
        }
        if (node.camera) {
            PreviewCamera camera;
            camera.orthographic =
                node.camera->type == cgltf_camera_type_orthographic;
            if (camera.orthographic) {
                camera.orthographic_scale =
                    node.camera->data.orthographic.ymag;
                if (node.camera->data.orthographic.ymag > 0.F &&
                    node.camera->data.orthographic.xmag > 0.F)
                    camera.orthographic_aspect =
                        node.camera->data.orthographic.xmag /
                        node.camera->data.orthographic.ymag;
                camera.near_clip = node.camera->data.orthographic.znear;
                camera.far_clip = node.camera->data.orthographic.zfar;
            } else {
                camera.vertical_fov = node.camera->data.perspective.yfov;
                camera.near_clip = node.camera->data.perspective.znear;
                camera.far_clip = node.camera->data.perspective.has_zfar
                                      ? node.camera->data.perspective.zfar
                                      : 1000.F;
            }
            cgltf_float world[16];
            cgltf_node_transform_world(&node, world);
            camera.position = transform_point(world, {});
            camera.direction = transform_vector(world, {0.F, 0.F, -1.F});
            camera.up = transform_vector(world, {0.F, 1.F, 0.F});
            out_.cameras.push_back(camera);
        }

        if (node.mesh) {
            cgltf_float world[16];
            cgltf_node_transform_world(&node, world);
            float basis[9];
            normal_basis(world, basis);
            ++report_.meshes;
            for (cgltf_size p = 0; p < node.mesh->primitives_count; ++p)
                add_primitive(node.mesh->primitives[p], world, basis,
                              object.name);
        }
        out_.objects[static_cast<std::size_t>(index)].draw_count =
            static_cast<std::uint32_t>(out_.draws.size()) -
            out_.objects[static_cast<std::size_t>(index)].first_draw;

        for (cgltf_size i = 0; i < node.children_count; ++i)
            visit(*node.children[i], index);
    }

    // NOLINTNEXTLINE
    void add_primitive(const cgltf_primitive &prim,
                       const cgltf_float world[16], const float basis[9],
                       const std::string &owner) {
        ++report_.primitives;
        if (prim.type != cgltf_primitive_type_triangles) {
            ++report_.skipped_primitives;
            report_.warnings.push_back(owner +
                                       ": skipped a non-triangle primitive");
            return;
        }
        const cgltf_accessor *pos = nullptr;
        const cgltf_accessor *nrm = nullptr;
        const cgltf_accessor *uv = nullptr;
        for (cgltf_size a = 0; a < prim.attributes_count; ++a) {
            const auto &attr = prim.attributes[a];
            if (attr.type == cgltf_attribute_type_position)
                pos = attr.data;
            else if (attr.type == cgltf_attribute_type_normal)
                nrm = attr.data;
            else if (attr.type == cgltf_attribute_type_texcoord &&
                     attr.index == 0)
                uv = attr.data;
        }
        if (!pos || pos->count == 0) {
            ++report_.skipped_primitives;
            report_.warnings.push_back(owner + ": primitive has no POSITION");
            return;
        }
        if (!uv)
            report_.warnings.push_back(owner +
                                       ": no TEXCOORD_0, UVs default to zero");
        if (!nrm && !options_.generate_missing_normals)
            throw std::runtime_error(owner + ": primitive has no NORMAL");

        const auto base = static_cast<std::uint32_t>(out_.vertices.size());
        const auto first_index =
            static_cast<std::uint32_t>(out_.indices.size());
        out_.vertices.reserve(out_.vertices.size() + pos->count);
        for (cgltf_size v = 0; v < pos->count; ++v) {
            PreviewVertex vertex{};
            float tmp[4]{};
            cgltf_accessor_read_float(pos, v, tmp, 3);
            vertex.position =
                transform_point(world, Vec3{tmp[0], tmp[1], tmp[2]});
            if (nrm) {
                cgltf_accessor_read_float(nrm, v, tmp, 3);
                vertex.normal =
                    transform_normal(basis, Vec3{tmp[0], tmp[1], tmp[2]});
            }
            if (uv) {
                cgltf_accessor_read_float(uv, v, tmp, 2);
                vertex.u = tmp[0];
                vertex.v = tmp[1];
            }
            out_.vertices.push_back(vertex);
        }

        if (prim.indices) {
            out_.indices.reserve(out_.indices.size() + prim.indices->count);
            for (cgltf_size i = 0; i < prim.indices->count; ++i)
                out_.indices.push_back(
                    base + static_cast<std::uint32_t>(
                               cgltf_accessor_read_index(prim.indices, i)));
        } else {
            for (cgltf_size i = 0; i < pos->count; ++i)
                out_.indices.push_back(base + static_cast<std::uint32_t>(i));
        }
        // glTF does not require UVs in the unit square, and real assets
        // exercise that: DamagedHelmet stores v in [1.0006, 1.9987]. Sampling
        // wraps, so the mesh shades correctly either way -- but every UV-space
        // pass rasterises a_uv * 2 - 1 into clip space, so an offset atlas
        // lands entirely off-screen and painting, undo coverage and the seam
        // skirt all silently do nothing. Shifting by a whole number of tiles
        // is invisible to REPEAT sampling and puts the atlas back where those
        // passes can see it.
        normalize_primitive_uvs(base, owner);
        const auto added =
            static_cast<std::uint32_t>(out_.indices.size()) - first_index;
        if (added == 0 || added % 3 != 0) {
            out_.indices.resize(first_index);
            out_.vertices.resize(base);
            ++report_.skipped_primitives;
            report_.warnings.push_back(
                owner + ": primitive index count is not triangulated");
            return;
        }
        if (!nrm)
            generate_normals(base, first_index, added);

        PreviewDraw draw;
        draw.first_index = first_index;
        draw.index_count = added;
        apply_material(prim.material, draw);
        draw.material = material_id(prim.material, draw);
        out_.draws.push_back(draw);
    }

    // One named material per glTF material, however many primitives use it.
    std::int32_t material_id(const cgltf_material *material,
                             const PreviewDraw &draw) {
        if (!material)
            return -1;
        if (const auto it = material_ids_.find(material);
            it != material_ids_.end())
            return it->second;
        const std::string_view name =
            material->name != nullptr ? material->name : "Material";
        out_.materials.push_back(
            material_from_draw(draw, unique_material_name(out_, name)));
        const auto id = static_cast<std::int32_t>(out_.materials.size() - 1);
        material_ids_.emplace(material, id);
        return id;
    }

    // Face normals accumulated per vertex. Only reached when the file omits
    // NORMAL, where glTF's own rule is flat shading; averaging is kinder and
    // the seams a painter cares about come from UVs, not from this.
    void generate_normals(std::uint32_t base, std::uint32_t first_index,
                          std::uint32_t count) {
        for (std::uint32_t i = 0; i < count; i += 3) {
            const auto ia = out_.indices[first_index + i],
                       ib = out_.indices[first_index + i + 1],
                       ic = out_.indices[first_index + i + 2];
            const auto &a = out_.vertices[ia].position;
            const auto &b = out_.vertices[ib].position;
            const auto &c = out_.vertices[ic].position;
            const Vec3 u{b.x - a.x, b.y - a.y, b.z - a.z},
                v{c.x - a.x, c.y - a.y, c.z - a.z};
            const Vec3 n{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z,
                         u.x * v.y - u.y * v.x};
            for (const auto index : {ia, ib, ic}) {
                out_.vertices[index].normal.x += n.x;
                out_.vertices[index].normal.y += n.y;
                out_.vertices[index].normal.z += n.z;
            }
        }
        for (std::size_t i = base; i < out_.vertices.size(); ++i) {
            auto &n = out_.vertices[i].normal;
            const float len = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
            n = len > 0.0F ? Vec3{n.x / len, n.y / len, n.z / len}
                           : Vec3{0.0F, 1.0F, 0.0F};
        }
    }

    // Only whole-tile offsets are removed. A primitive whose UVs genuinely
    // span more than one tile is tiling deliberately; collapsing that would
    // corrupt the shading, so it is reported instead -- painting such a mesh
    // needs an atlas per tile, which this document model has no way to
    // express.
    void normalize_primitive_uvs(std::uint32_t base,
                                 const std::string &owner) {
        if (base >= out_.vertices.size())
            return;
        float min_u = out_.vertices[base].u, min_v = out_.vertices[base].v;
        float max_u = min_u, max_v = min_v;
        for (std::size_t i = base; i < out_.vertices.size(); ++i) {
            min_u = std::min(min_u, out_.vertices[i].u);
            max_u = std::max(max_u, out_.vertices[i].u);
            min_v = std::min(min_v, out_.vertices[i].v);
            max_v = std::max(max_v, out_.vertices[i].v);
        }
        if (max_u - min_u > 1.0F || max_v - min_v > 1.0F)
            report_.warnings.push_back(owner +
                                       ": UVs span more than one tile, so "
                                       "painting covers only the unit square");
        const float shift_u = std::floor(min_u), shift_v = std::floor(min_v);
        if (shift_u == 0.0F && shift_v == 0.0F)
            return;
        for (std::size_t i = base; i < out_.vertices.size(); ++i) {
            out_.vertices[i].u -= shift_u;
            out_.vertices[i].v -= shift_v;
        }
        report_.warnings.push_back(
            owner + ": UVs offset by (" + std::to_string(shift_u) + ", " +
            std::to_string(shift_v) + ") tiles, shifted into the unit square");
    }

    void apply_material(const cgltf_material *material, PreviewDraw &draw) {
        if (!material)
            return;
        if (material->has_pbr_metallic_roughness) {
            const auto &pbr = material->pbr_metallic_roughness;
            draw.base_color = {pbr.base_color_factor[0],
                               pbr.base_color_factor[1],
                               pbr.base_color_factor[2]};
            draw.roughness = pbr.roughness_factor;
            draw.metallic = pbr.metallic_factor;
            draw.textures[0] =
                texture_for(pbr.base_color_texture.texture, Extract::rgba);
            // One image, two channels: G is roughness and B is metallic per
            // the spec.
            const auto *mr = pbr.metallic_roughness_texture.texture;
            draw.textures[1] = texture_for(mr, Extract::green);
            draw.textures[2] = texture_for(mr, Extract::blue);
        }
        draw.textures[3] =
            texture_for(material->normal_texture.texture, Extract::rgba);
        draw.textures[5] =
            texture_for(material->emissive_texture.texture, Extract::rgba);
        apply_bsdf(*material, draw);
    }

    // Emission, alpha and the KHR_materials_* lobes. glTF's emission is
    // factor times texture times strength; a map here stands for the
    // colour, so a texture's factor folds into the strength.
    static void apply_bsdf(const cgltf_material &m, PreviewDraw &draw) {
        auto &b = draw.bsdf;
        const Vec3 factor{m.emissive_factor[0], m.emissive_factor[1],
                          m.emissive_factor[2]};
        const float strength = m.has_emissive_strength
                                   ? m.emissive_strength.emissive_strength
                                   : 1.F;
        if (draw.textures[5] >= 0) {
            b.emission_strength =
                strength * std::max({factor.x, factor.y, factor.z});
        } else {
            b.emission_color = factor;
            b.emission_strength = strength;
        }
        if (m.has_pbr_metallic_roughness)
            b.alpha = std::clamp(m.pbr_metallic_roughness.base_color_factor[3],
                                 0.F, 1.F);
        b.alpha_mode = m.alpha_mode == cgltf_alpha_mode_mask ? AlphaMode::clip
                       : m.alpha_mode == cgltf_alpha_mode_blend
                           ? AlphaMode::blend
                           : AlphaMode::opaque;
        b.alpha_cutoff = std::clamp(m.alpha_cutoff, 0.F, 1.F);
        if (m.has_transmission)
            b.transmission =
                std::clamp(m.transmission.transmission_factor, 0.F, 1.F);
        if (m.has_ior)
            b.ior = std::max(m.ior.ior, 1.F);
        if (m.has_clearcoat) {
            b.coat = std::clamp(m.clearcoat.clearcoat_factor, 0.F, 1.F);
            b.coat_roughness =
                std::clamp(m.clearcoat.clearcoat_roughness_factor, 0.F, 1.F);
        }
        if (m.has_sheen) {
            // glTF's sheen is a colour; here it is a weight and a tint.
            const auto &c = m.sheen.sheen_color_factor;
            const float weight =
                std::clamp(std::max({c[0], c[1], c[2]}), 0.F, 1.F);
            b.sheen = weight;
            if (weight > 0.F)
                b.sheen_tint = {c[0] / weight, c[1] / weight, c[2] / weight};
            b.sheen_roughness =
                std::clamp(m.sheen.sheen_roughness_factor, 0.F, 1.F);
        }
        if (m.has_specular) {
            // glTF's F0 is the IOR's times specularFactor and its colour;
            // Blender's level 0.5 is the IOR's, so the level is half.
            b.specular_level =
                std::max(m.specular.specular_factor, 0.F) * 0.5F;
            const auto &c = m.specular.specular_color_factor;
            b.specular_tint = {std::max(c[0], 0.F), std::max(c[1], 0.F),
                               std::max(c[2], 0.F)};
        }
    }

    // Height has no glTF counterpart in the core spec, so slot 4 stays empty
    // and the painter supplies it. Occlusion is deliberately dropped: the
    // renderer has no AO channel and folding it into base colour would bake a
    // light into the albedo a painter then cannot remove.
    // NOLINTNEXTLINE(readability-function-size)
    std::int32_t texture_for(const cgltf_texture *texture, Extract extract) {
        if (!texture || !texture->image)
            return -1;
        const auto image_index =
            static_cast<std::size_t>(texture->image - data_.images);
        // A glTF texture is an image plus a sampler, so one image can come
        // back as two textures that tile or filter differently.
        PreviewSampler sampler;
        if (const auto *source = texture->sampler) {
            sampler.wrap_s = static_cast<std::uint16_t>(source->wrap_s);
            sampler.wrap_t = static_cast<std::uint16_t>(source->wrap_t);
            sampler.mag_filter =
                static_cast<std::uint16_t>(source->mag_filter);
            sampler.min_filter =
                static_cast<std::uint16_t>(source->min_filter);
            const auto wrap_ok = [](std::uint16_t mode) {
                return mode == 33071U || mode == 33648U || mode == 10497U;
            };
            const auto filter_ok = [](std::uint16_t mode, bool minifying) {
                return mode == 0U || mode == 9728U || mode == 9729U ||
                       (minifying && mode >= 9984U && mode <= 9987U);
            };
            if (!wrap_ok(sampler.wrap_s) || !wrap_ok(sampler.wrap_t) ||
                !filter_ok(sampler.mag_filter, false) ||
                !filter_ok(sampler.min_filter, true)) {
                report_.warnings.push_back(
                    "a texture sampler names an undefined mode; using the "
                    "glTF defaults");
                sampler = PreviewSampler{};
            }
        }
        const auto key = std::tuple{image_index,        extract,
                                    sampler.wrap_s,     sampler.wrap_t,
                                    sampler.mag_filter, sampler.min_filter};
        if (const auto it = cache_.find(key); it != cache_.end())
            return it->second;

        auto bytes = image_source_bytes(*texture->image, base_dir_);
        if (bytes.empty()) {
            report_.warnings.push_back(
                std::string("image ") +
                (texture->image->uri ? texture->image->uri : "<embedded>") +
                " could not be read");
            cache_.emplace(key, -1);
            return -1;
        }
        int w = 0, h = 0, channels = 0;
        std::uint8_t *decoded =
            stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()),
                                  &w, &h, &channels, 4);
        if (!decoded || w <= 0 || h <= 0) {
            if (decoded)
                stbi_image_free(decoded);
            report_.warnings.push_back(
                std::string("image ") +
                (texture->image->uri ? texture->image->uri : "<embedded>") +
                " failed to decode");
            cache_.emplace(key, -1);
            return -1;
        }
        auto width = static_cast<std::uint32_t>(w),
             height = static_cast<std::uint32_t>(h);
        std::vector<std::uint8_t> rgba(
            decoded, decoded + static_cast<std::size_t>(width) * height * 4U);
        stbi_image_free(decoded);

        if (extract != Extract::rgba) {
            // Splatting the single channel across RGB keeps one sampling path
            // in the shader, which reads .r for the scalar maps.
            const std::size_t offset = extract == Extract::green ? 1U : 2U;
            for (std::size_t i = 0; i < rgba.size(); i += 4U) {
                const auto value = rgba[i + offset];
                rgba[i] = rgba[i + 1] = rgba[i + 2] = value;
                rgba[i + 3] = 255U;
            }
        }
        box_downsample(rgba, width, height, options_.max_texture_dim);
        flip_rows(rgba, width, height);

        const auto index = static_cast<std::int32_t>(out_.textures.size());
        out_.textures.push_back(
            PreviewTexture{width, height, std::move(rgba), sampler});
        ++report_.textures;
        report_.texture_bytes +=
            static_cast<std::uint64_t>(width) * height * 4ULL;
        cache_.emplace(key, index);
        return index;
    }

    const cgltf_data &data_;
    std::filesystem::path base_dir_;
    GltfImportOptions options_;
    GltfImportReport &report_;
    PreviewScene out_;
    std::unordered_map<const cgltf_material *, std::int32_t> material_ids_;
    std::map<std::tuple<std::size_t, Extract, std::uint16_t, std::uint16_t,
                        std::uint16_t, std::uint16_t>,
             std::int32_t>
        cache_;
};

} // namespace

// NOLINTNEXTLINE
namespace {

// Column-major 4x4 affine transforms, in double: a node's local matrix is the
// quotient of two products of float matrices, and single precision would
// visibly drift over a deep hierarchy.
using Affine = std::array<double, 16>;

Affine affine_of(const std::array<float, 16> &m) {
    Affine out{};
    for (std::size_t i = 0; i < 16; ++i)
        out[i] = m[i];
    return out;
}

Affine identity_affine() {
    Affine out{};
    out[0] = out[5] = out[10] = out[15] = 1.0;
    return out;
}

Affine multiply(const Affine &a, const Affine &b) {
    Affine out{};
    for (std::size_t column = 0; column < 4; ++column)
        for (std::size_t row = 0; row < 4; ++row) {
            double sum = 0.0;
            for (std::size_t k = 0; k < 4; ++k)
                sum += a[k * 4 + row] * b[column * 4 + k];
            out[column * 4 + row] = sum;
        }
    return out;
}

Affine inverse(const Affine &m) {
    // Rows of the linear part, read out of the column-major layout.
    const double a = m[0], b = m[4], c = m[8];
    const double d = m[1], e = m[5], f = m[9];
    const double g = m[2], h = m[6], i = m[10];
    const double det =
        a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (!std::isfinite(det) || std::abs(det) < 1.0e-18)
        throw std::runtime_error(
            "glTF export transform is singular (a zero scale?)");
    const double r = 1.0 / det;
    Affine out{};
    out[0] = (e * i - f * h) * r;
    out[4] = (c * h - b * i) * r;
    out[8] = (b * f - c * e) * r;
    out[1] = (f * g - d * i) * r;
    out[5] = (a * i - c * g) * r;
    out[9] = (c * d - a * f) * r;
    out[2] = (d * h - e * g) * r;
    out[6] = (b * g - a * h) * r;
    out[10] = (a * e - b * d) * r;
    for (std::size_t row = 0; row < 3; ++row)
        out[12 + row] =
            -(out[row] * m[12] + out[4 + row] * m[13] + out[8 + row] * m[14]);
    out[15] = 1.0;
    return out;
}

Vec3 apply_point(const Affine &m, Vec3 p) {
    return {static_cast<float>(m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12]),
            static_cast<float>(m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13]),
            static_cast<float>(m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14])};
}

Vec3 apply_linear(const Affine &m, Vec3 v) {
    return {static_cast<float>(m[0] * v.x + m[4] * v.y + m[8] * v.z),
            static_cast<float>(m[1] * v.x + m[5] * v.y + m[9] * v.z),
            static_cast<float>(m[2] * v.x + m[6] * v.y + m[10] * v.z)};
}

// n' = (A^-1)^T n for a vertex map with linear part A^-1: that is A^T n.
Vec3 local_normal(const Affine &rest, Vec3 n) {
    const Vec3 out{
        static_cast<float>(rest[0] * n.x + rest[1] * n.y + rest[2] * n.z),
        static_cast<float>(rest[4] * n.x + rest[5] * n.y + rest[6] * n.z),
        static_cast<float>(rest[8] * n.x + rest[9] * n.y + rest[10] * n.z)};
    const float length =
        std::sqrt(out.x * out.x + out.y * out.y + out.z * out.z);
    return length > 0.F ? Vec3{out.x / length, out.y / length, out.z / length}
                        : Vec3{0.F, 1.F, 0.F};
}

// Scene units to the source file's: p * unit_scale + unit_origin.
Affine units_of(const PreviewScene &scene) {
    Affine out{};
    out[0] = out[5] = out[10] = scene.unit_scale;
    out[12] = scene.unit_origin.x;
    out[13] = scene.unit_origin.y;
    out[14] = scene.unit_origin.z;
    out[15] = 1.0;
    return out;
}

bool is_identity(const Affine &m) {
    const auto id = identity_affine();
    for (std::size_t i = 0; i < 16; ++i)
        if (std::abs(m[i] - id[i]) > 1.0e-9)
            return false;
    return true;
}

// What export writes, rather than what the viewport holds: only the objects
// that were not deleted, each with its node matrix relative to its kept
// parent, and each mesh's vertices in one contiguous block in its own local
// space, with indices relative to that block.
struct ExportPlan {
    std::vector<PreviewObject> objects;
    std::vector<Affine> node_local;
    std::vector<std::uint32_t> vertex_first, vertex_count;
    std::vector<PreviewVertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<PreviewDraw> draws;
    std::vector<PreviewLight> lights;
    std::vector<PreviewCamera> cameras;
    std::vector<std::int32_t> light_for_object, camera_for_object;
    // Each draw's material's name, or empty for a draw without one.
    std::vector<std::string> material_names;
};

// NOLINTNEXTLINE(readability-function-size)
ExportPlan plan_export(const PreviewScene &scene,
                       const std::vector<PreviewObject> &objects,
                       const std::vector<std::int32_t> &light_for_object,
                       const std::vector<std::int32_t> &camera_for_object,
                       const GltfExportOptions &options) {
    const auto authored = scene.objects.size();
    if (!options.object_models.empty() &&
        options.object_models.size() != authored)
        throw std::invalid_argument(
            "glTF export needs one model matrix per object");
    if (!options.excluded.empty() && options.excluded.size() != authored)
        throw std::invalid_argument(
            "glTF export needs one exclusion flag per object");
    const auto excluded = [&](std::size_t i) {
        return i < options.excluded.size() && options.excluded[i] != 0U;
    };
    const auto model_of = [&](std::size_t i) {
        return i < options.object_models.size()
                   ? affine_of(options.object_models[i])
                   : identity_affine();
    };
    const auto units = units_of(scene);

    // The node frame each object stands in, in file units.
    std::vector<Affine> world(objects.size(), identity_affine());
    for (std::size_t i = 0; i < objects.size(); ++i) {
        const auto model = model_of(i);
        if (light_for_object[i] >= 0 || camera_for_object[i] >= 0) {
            // A light or camera is posed by its own data, which the fixture
            // panel edits; the model moves that pose like any other.
            Vec3 position{}, direction{}, up{0.F, 1.F, 0.F};
            if (camera_for_object[i] >= 0) {
                const auto &camera = scene.cameras[static_cast<std::size_t>(
                    camera_for_object[i])];
                position = camera.position;
                direction = camera.direction;
                up = camera.up;
            } else {
                const auto &light =
                    scene
                        .lights[static_cast<std::size_t>(light_for_object[i])];
                position = light.position;
                direction = light.direction;
                up = std::abs(light.direction.y) < 0.999F
                         ? Vec3{0.F, 1.F, 0.F}
                         : Vec3{1.F, 0.F, 0.F};
            }
            const auto pose = pose_matrix(
                apply_point(units, apply_point(model, position)),
                apply_linear(model, direction), apply_linear(model, up));
            world[i] = affine_of(pose);
            // The pose says where the node is and which way it faces, not how
            // it is scaled: a camera under a scaled parent inherits that scale
            // in the file, and dropping it would rescale the node on export.
            // Its rest matrix still knows the scale.
            const auto rest_world =
                multiply(units, multiply(model, affine_of(objects[i].rest)));
            for (std::size_t column = 0; column < 3; ++column) {
                const auto base = column * 4;
                const double length =
                    std::sqrt(rest_world[base] * rest_world[base] +
                              rest_world[base + 1] * rest_world[base + 1] +
                              rest_world[base + 2] * rest_world[base + 2]);
                if (length > 0.0 && std::isfinite(length))
                    for (std::size_t row = 0; row < 3; ++row)
                        world[i][base + row] *= length;
            }
        } else {
            world[i] =
                multiply(units, multiply(model, affine_of(objects[i].rest)));
        }
    }

    ExportPlan plan;
    for (const auto &m : scene.materials)
        plan.material_names.push_back(m.name);
    std::vector<std::int32_t> kept_index(objects.size(), -1);
    for (std::size_t i = 0; i < objects.size(); ++i)
        if (!excluded(i)) {
            kept_index[i] = static_cast<std::int32_t>(plan.objects.size());
            plan.objects.push_back(objects[i]);
        }
    if (plan.objects.empty())
        throw std::runtime_error("glTF export has no objects left to write");
    plan.node_local.resize(plan.objects.size());
    plan.vertex_first.assign(plan.objects.size(), 0U);
    plan.vertex_count.assign(plan.objects.size(), 0U);
    plan.light_for_object.assign(plan.objects.size(), -1);
    plan.camera_for_object.assign(plan.objects.size(), -1);

    for (std::size_t i = 0; i < objects.size(); ++i) {
        if (kept_index[i] < 0)
            continue;
        const auto out = static_cast<std::size_t>(kept_index[i]);
        auto parent = objects[i].parent;
        while (parent >= 0 && kept_index[static_cast<std::size_t>(parent)] < 0)
            parent = objects[static_cast<std::size_t>(parent)].parent;
        plan.objects[out].parent =
            parent >= 0 ? kept_index[static_cast<std::size_t>(parent)] : -1;
        plan.node_local[out] =
            parent >= 0
                ? multiply(inverse(world[static_cast<std::size_t>(parent)]),
                           world[i])
                : world[i];

        if (light_for_object[i] >= 0) {
            auto light =
                scene.lights[static_cast<std::size_t>(light_for_object[i])];
            // Framing divided point and spot intensity by the square of the
            // scale, to keep their falloff; multiply it back.
            if (light.type != PreviewLightType::directional)
                light.intensity *= scene.unit_scale * scene.unit_scale;
            plan.light_for_object[out] =
                static_cast<std::int32_t>(plan.lights.size());
            plan.lights.push_back(light);
        }
        if (camera_for_object[i] >= 0) {
            auto camera =
                scene.cameras[static_cast<std::size_t>(camera_for_object[i])];
            camera.orthographic_scale *= scene.unit_scale;
            plan.camera_for_object[out] =
                static_cast<std::int32_t>(plan.cameras.size());
            plan.cameras.push_back(camera);
        }

        // The mesh, un-baked out of world space into its node's.
        const auto &object = objects[i];
        plan.objects[out].first_draw =
            static_cast<std::uint32_t>(plan.draws.size());
        if (object.draw_count == 0U)
            continue;
        const auto rest = affine_of(object.rest);
        const auto to_local = inverse(rest);
        const auto first_vertex =
            static_cast<std::uint32_t>(plan.vertices.size());
        std::map<std::uint32_t, std::uint32_t> remap;
        for (std::uint32_t d = 0; d < object.draw_count; ++d) {
            auto draw = scene.draws[object.first_draw + d];
            const auto first_index = draw.first_index;
            draw.first_index = static_cast<std::uint32_t>(plan.indices.size());
            for (std::uint32_t k = 0; k < draw.index_count; ++k) {
                const auto source = scene.indices[first_index + k];
                auto [found, inserted] = remap.try_emplace(
                    source, static_cast<std::uint32_t>(plan.vertices.size()) -
                                first_vertex);
                if (inserted) {
                    auto vertex = scene.vertices[source];
                    vertex.position = apply_point(to_local, vertex.position);
                    vertex.normal = local_normal(rest, vertex.normal);
                    plan.vertices.push_back(vertex);
                }
                plan.indices.push_back(found->second);
            }
            plan.draws.push_back(draw);
        }
        plan.vertex_first[out] = first_vertex;
        plan.vertex_count[out] =
            static_cast<std::uint32_t>(plan.vertices.size()) - first_vertex;
    }
    return plan;
}

bool default_sampler(const PreviewSampler &sampler) {
    return sampler == PreviewSampler{};
}

} // namespace

void export_gltf(const std::filesystem::path &path, const PreviewScene &scene,
                 const GltfExportOptions &options) {
    if (path.empty())
        throw std::invalid_argument("empty glTF path");
    auto extension = path.extension().string();
    std::transform(
        extension.begin(), extension.end(), extension.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension != ".gltf" && extension != ".glb")
        throw std::invalid_argument(
            "glTF export path must end in .gltf or .glb");
    const bool binary = extension == ".glb";
    if (scene.vertices.empty() || scene.indices.empty() || scene.draws.empty())
        throw std::runtime_error("cannot export an empty scene as glTF");

    auto objects = scene.objects;
    if (objects.empty())
        objects.push_back(
            {"Scene", 0, static_cast<std::uint32_t>(scene.draws.size())});
    std::size_t object_lights = 0, object_cameras = 0;
    for (const auto &object : objects) {
        if (object.type == PreviewObjectType::light)
            ++object_lights;
        if (object.type == PreviewObjectType::camera)
            ++object_cameras;
    }
    if (object_lights > scene.lights.size())
        throw std::runtime_error("glTF export light object has no light data");
    if (object_cameras > scene.cameras.size())
        throw std::runtime_error(
            "glTF export camera object has no camera data");
    while (object_lights < scene.lights.size()) {
        objects.push_back({"Light " + std::to_string(object_lights + 1U), 0, 0,
                           -1, PreviewNodeKind::object,
                           PreviewObjectType::light});
        ++object_lights;
    }
    while (object_cameras < scene.cameras.size()) {
        objects.push_back({"Camera " + std::to_string(object_cameras + 1U), 0,
                           0, -1, PreviewNodeKind::object,
                           PreviewObjectType::camera});
        ++object_cameras;
    }

    std::vector<std::int32_t> light_for_object(objects.size(), -1);
    std::vector<std::int32_t> camera_for_object(objects.size(), -1);
    std::int32_t next_light = 0, next_camera = 0;
    for (std::size_t i = 0; i < objects.size(); ++i) {
        if (objects[i].type == PreviewObjectType::light)
            light_for_object[i] = next_light++;
        if (objects[i].type == PreviewObjectType::camera)
            camera_for_object[i] = next_camera++;
    }

    std::vector<std::int32_t> draw_owner(scene.draws.size(), -1);
    std::vector<bool> covered_indices(scene.indices.size(), false);
    for (std::size_t oi = 0; oi < objects.size(); ++oi) {
        const auto &object = objects[oi];
        if (object.name.empty())
            throw std::runtime_error("glTF export object name is empty");
        if (object.parent < -1 ||
            object.parent >= static_cast<std::int32_t>(objects.size()) ||
            object.parent == static_cast<std::int32_t>(oi))
            throw std::runtime_error("glTF export object parent is invalid");
        std::size_t hops = 0;
        for (auto parent = object.parent; parent >= 0;
             parent = objects[static_cast<std::size_t>(parent)].parent)
            if (++hops > objects.size())
                throw std::runtime_error(
                    "glTF export object hierarchy has a cycle");
        const auto draw_end =
            static_cast<std::uint64_t>(object.first_draw) + object.draw_count;
        if (draw_end > scene.draws.size())
            throw std::runtime_error(
                "glTF export object draw range is invalid");
        if (object.kind == PreviewNodeKind::collection &&
            object.draw_count != 0U)
            throw std::runtime_error("glTF export collection owns geometry");
        if (object.draw_count != 0U && object.type != PreviewObjectType::mesh)
            throw std::runtime_error(
                "glTF export non-mesh object owns geometry");
        for (std::uint32_t d = 0; d < object.draw_count; ++d) {
            const auto draw_index =
                static_cast<std::size_t>(object.first_draw + d);
            if (draw_owner[draw_index] >= 0)
                throw std::runtime_error(
                    "glTF export draw has multiple owners");
            draw_owner[draw_index] = static_cast<std::int32_t>(oi);
        }
    }
    if (std::find(draw_owner.begin(), draw_owner.end(), -1) !=
        draw_owner.end())
        throw std::runtime_error("glTF export draw has no object owner");

    const auto finite = [](float value) { return std::isfinite(value); };
    for (const auto &vertex : scene.vertices)
        if (!finite(vertex.position.x) || !finite(vertex.position.y) ||
            !finite(vertex.position.z) || !finite(vertex.normal.x) ||
            !finite(vertex.normal.y) || !finite(vertex.normal.z) ||
            !finite(vertex.u) || !finite(vertex.v))
            throw std::runtime_error("glTF export vertex is not finite");
    for (const auto &draw : scene.draws) {
        const auto end =
            static_cast<std::uint64_t>(draw.first_index) + draw.index_count;
        if (end > scene.indices.size() || draw.index_count == 0U ||
            draw.index_count % 3U != 0U)
            throw std::runtime_error("invalid draw range in glTF export");
        if (!finite(draw.base_color.x) || !finite(draw.base_color.y) ||
            !finite(draw.base_color.z) || !finite(draw.metallic) ||
            !finite(draw.roughness))
            throw std::runtime_error("glTF export material is not finite");
        auto referenced = std::vector<std::int32_t>(draw.textures.begin(),
                                                    draw.textures.end());
        referenced.push_back(draw.occlusion_texture);
        for (const auto texture : referenced)
            if (texture < -1 ||
                texture >= static_cast<std::int32_t>(scene.textures.size()))
                throw std::runtime_error(
                    "glTF export texture index " + std::to_string(texture) +
                    " is invalid for " +
                    std::to_string(scene.textures.size()) + " textures");
        if (draw.textures[4] >= 0)
            throw std::runtime_error(
                "glTF core has no height texture channel");
        for (std::uint64_t i = draw.first_index; i < end; ++i) {
            if (covered_indices[static_cast<std::size_t>(i)])
                throw std::runtime_error("glTF export draw ranges overlap");
            covered_indices[static_cast<std::size_t>(i)] = true;
            if (scene.indices[static_cast<std::size_t>(i)] >=
                scene.vertices.size())
                throw std::runtime_error("index out of range in glTF export");
        }
    }
    if (std::find(covered_indices.begin(), covered_indices.end(), false) !=
        covered_indices.end())
        throw std::runtime_error(
            "glTF export indices are not owned by a draw");
    for (const auto &light : scene.lights) {
        if (static_cast<std::uint8_t>(light.type) > 3U)
            throw std::runtime_error("glTF export light type is invalid");
        for (const auto value :
             {light.color.x, light.color.y, light.color.z, light.intensity,
              light.position.x, light.position.y, light.position.z,
              light.direction.x, light.direction.y, light.direction.z,
              light.inner_cos, light.outer_cos})
            if (!finite(value))
                throw std::runtime_error("glTF export light is not finite");
        if (light.intensity < 0.F || light.color.x < 0.F ||
            light.color.y < 0.F || light.color.z < 0.F)
            throw std::runtime_error(
                "glTF export light color or intensity is negative");
        if (light.type == PreviewLightType::spot &&
            (light.outer_cos < 0.F || light.inner_cos < light.outer_cos ||
             light.inner_cos > 1.F))
            throw std::runtime_error("glTF export spot cone is invalid");
        (void)light_pose_matrix(light);
    }
    for (const auto &camera : scene.cameras) {
        for (const auto value :
             {camera.vertical_fov, camera.orthographic_scale, camera.near_clip,
              camera.far_clip, camera.position.x, camera.position.y,
              camera.position.z, camera.direction.x, camera.direction.y,
              camera.direction.z, camera.up.x, camera.up.y, camera.up.z})
            if (!finite(value))
                throw std::runtime_error("glTF export camera is not finite");
        if (camera.vertical_fov <= 0.F ||
            camera.vertical_fov >= 3.14159265358979323846F ||
            camera.orthographic_scale <= 0.F || camera.near_clip <= 0.F ||
            camera.far_clip <= camera.near_clip)
            throw std::runtime_error(
                "glTF export camera projection is invalid");
        (void)pose_matrix(camera.position, camera.direction, camera.up);
    }

    const auto plan = plan_export(scene, objects, light_for_object,
                                  camera_for_object, options);
    if (plan.draws.empty())
        throw std::runtime_error("glTF export has no geometry left to write");

    std::vector<std::uint8_t> buffer;
    buffer.reserve(plan.vertices.size() * 32U +
                   plan.indices.size() * sizeof(std::uint32_t));
    const auto append_bytes = [&buffer](const void *data, std::size_t size) {
        const auto *first = static_cast<const std::uint8_t *>(data);
        buffer.insert(buffer.end(), first, first + size);
    };
    for (const auto &vertex : plan.vertices) {
        const float values[8]{vertex.position.x, vertex.position.y,
                              vertex.position.z, vertex.normal.x,
                              vertex.normal.y,   vertex.normal.z,
                              vertex.u,          vertex.v};
        append_bytes(values, sizeof(values));
    }
    const auto index_offset = buffer.size();
    append_bytes(plan.indices.data(),
                 plan.indices.size() * sizeof(std::uint32_t));

    struct ExportImage {
        std::uint32_t width{}, height{};
        std::vector<std::uint8_t> png;
        std::size_t buffer_offset{};
        PreviewSampler sampler{};
    };
    struct MaterialTextures {
        std::int32_t base{-1}, metallic_roughness{-1}, normal{-1},
            emissive{-1}, occlusion{-1};
    };
    std::vector<ExportImage> images;
    std::vector<MaterialTextures> material_textures(plan.draws.size());
    std::map<std::tuple<int, std::int32_t, std::int32_t, std::int32_t>,
             std::int32_t>
        image_cache;
    std::uint64_t expanded_image_bytes = 0;
    const auto validate_texture =
        [&](std::int32_t index) -> const PreviewTexture & {
        const auto &texture = scene.textures[static_cast<std::size_t>(index)];
        if (texture.width == 0U || texture.height == 0U ||
            texture.width > 4096U || texture.height > 4096U)
            throw std::runtime_error(
                "glTF export texture dimensions are invalid");
        const auto expected =
            static_cast<std::uint64_t>(texture.width) * texture.height * 4ULL;
        if (texture.rgba.size() != expected)
            throw std::runtime_error(
                "glTF export texture payload size is invalid");
        return texture;
    };
    const auto add_direct_image = [&](std::int32_t source) {
        if (source < 0)
            return std::int32_t{-1};
        const auto key =
            std::tuple{0, source, std::int32_t{-1}, std::int32_t{-1}};
        if (const auto found = image_cache.find(key);
            found != image_cache.end())
            return found->second;
        const auto &texture = validate_texture(source);
        expanded_image_bytes += texture.rgba.size();
        if (expanded_image_bytes > 512ULL * 1024ULL * 1024ULL)
            throw std::runtime_error("glTF export textures exceed 512MiB");
        const auto index = static_cast<std::int32_t>(images.size());
        images.push_back(
            {texture.width, texture.height,
             encode_preview_png(texture.width, texture.height, texture.rgba),
             0U, texture.sampler});
        image_cache.emplace(key, index);
        return index;
    };
    // glTF's ORM layout: occlusion in red, roughness green, metalness blue,
    // one image the occlusion and metallic-roughness slots share.
    const auto add_metallic_roughness_image = [&](std::int32_t roughness,
                                                  std::int32_t metallic,
                                                  std::int32_t occlusion) {
        if (roughness < 0 && metallic < 0 && occlusion < 0)
            return std::int32_t{-1};
        const auto key = std::tuple{1, roughness, metallic, occlusion};
        if (const auto found = image_cache.find(key);
            found != image_cache.end())
            return found->second;
        const PreviewTexture *rough =
            roughness >= 0 ? &validate_texture(roughness) : nullptr;
        const PreviewTexture *metal =
            metallic >= 0 ? &validate_texture(metallic) : nullptr;
        const PreviewTexture *ao =
            occlusion >= 0 ? &validate_texture(occlusion) : nullptr;
        const auto *first = rough ? rough : metal ? metal : ao;
        const auto width = first->width;
        const auto height = first->height;
        for (const auto *t : {rough, metal, ao})
            if (t && (t->width != width || t->height != height))
                throw std::runtime_error(
                    "glTF roughness, metallic and occlusion textures "
                    "have different dimensions");
        std::vector<std::uint8_t> packed(
            static_cast<std::size_t>(width) * height * 4U, 255U);
        for (std::size_t pixel = 0; pixel < packed.size() / 4U; ++pixel) {
            packed[pixel * 4U] = ao ? ao->rgba[pixel * 4U] : 255U;
            packed[pixel * 4U + 1U] = rough ? rough->rgba[pixel * 4U] : 255U;
            packed[pixel * 4U + 2U] = metal ? metal->rgba[pixel * 4U] : 255U;
        }
        expanded_image_bytes += packed.size();
        if (expanded_image_bytes > 512ULL * 1024ULL * 1024ULL)
            throw std::runtime_error("glTF export textures exceed 512MiB");
        const auto index = static_cast<std::int32_t>(images.size());
        images.push_back({width, height,
                          encode_preview_png(width, height, std::move(packed)),
                          0U, first->sampler});
        image_cache.emplace(key, index);
        return index;
    };
    for (std::size_t i = 0; i < plan.draws.size(); ++i) {
        const auto &slots = plan.draws[i].textures;
        auto &refs = material_textures[i];
        refs.base = add_direct_image(slots[0]);
        refs.metallic_roughness = add_metallic_roughness_image(
            slots[1], slots[2], plan.draws[i].occlusion_texture);
        refs.occlusion = plan.draws[i].occlusion_texture >= 0
                             ? refs.metallic_roughness
                             : -1;
        refs.normal = add_direct_image(slots[3]);
        refs.emissive = add_direct_image(slots[5]);
    }
    if (binary) {
        for (auto &image : images) {
            while (buffer.size() % 4U != 0U)
                buffer.push_back(0U);
            image.buffer_offset = buffer.size();
            buffer.insert(buffer.end(), image.png.begin(), image.png.end());
        }
    }

    const auto &nodes = plan.objects;
    std::vector<std::int32_t> mesh_for_object(nodes.size(), -1);
    std::size_t mesh_count = 0;
    for (std::size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].draw_count != 0U)
            mesh_for_object[i] = static_cast<std::int32_t>(mesh_count++);
    // Accessors: POSITION, NORMAL and TEXCOORD_0 for each mesh, then one
    // index accessor per draw. Buffer views: the vertex block, one per draw,
    // then (GLB) one per image.
    const auto draw_accessor = [&](std::size_t draw) {
        return mesh_count * 3U + draw;
    };

    std::ostringstream json;
    json.imbue(std::locale::classic());
    json << std::setprecision(std::numeric_limits<float>::max_digits10);
    json << "{\"asset\":{\"version\":\"2.0\",\"generator\":\"formwright\"}";
    if (!options.extras.empty())
        json << ",\"extras\":" << options.extras;
    const auto used = gltf_extensions_used(plan.draws, !plan.lights.empty());
    if (!used.empty()) {
        json << ",\"extensionsUsed\":[";
        for (std::size_t i = 0; i < used.size(); ++i)
            json << (i != 0U ? "," : "") << '"' << used[i] << '"';
        json << ']';
    }
    if (!plan.lights.empty()) {
        json << ",\"extensions\":{\"KHR_lights_punctual\":{\"lights\":[";
        for (std::size_t i = 0; i < plan.lights.size(); ++i) {
            if (i != 0U)
                json << ',';
            const auto &light = plan.lights[i];
            // KHR_lights_punctual has no area light: one goes out as a
            // point of the same power.
            const char *type =
                light.type == PreviewLightType::directional ? "directional"
                : light.type == PreviewLightType::spot      ? "spot"
                                                            : "point";
            json << "{\"type\":\"" << type << "\",\"color\":[" << light.color.x
                 << ',' << light.color.y << ',' << light.color.z
                 << "],\"intensity\":" << light.intensity;
            if (light.type == PreviewLightType::spot)
                json << ",\"spot\":{\"innerConeAngle\":"
                     << std::acos(light.inner_cos)
                     << ",\"outerConeAngle\":" << std::acos(light.outer_cos)
                     << '}';
            json << '}';
        }
        json << "]}}";
    }
    json << ",\"scene\":0,\"scenes\":[{\"nodes\":[";
    bool first = true;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].parent >= 0)
            continue;
        if (!first)
            json << ',';
        first = false;
        json << i;
    }
    json << "]}],\"nodes\":[";
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (i != 0U)
            json << ',';
        json << "{\"name\":" << json_string(nodes[i].name);
        if (mesh_for_object[i] >= 0)
            json << ",\"mesh\":" << mesh_for_object[i];
        if (plan.camera_for_object[i] >= 0)
            json << ",\"camera\":" << plan.camera_for_object[i];
        if (plan.light_for_object[i] >= 0)
            json << ",\"extensions\":{\"KHR_lights_punctual\":{\"light\":"
                 << plan.light_for_object[i] << "}}";
        // The node's own transform, relative to its parent. An identity is
        // left out, as glTF's default.
        if (!is_identity(plan.node_local[i])) {
            json << ",\"matrix\":[";
            for (std::size_t element = 0; element < 16U; ++element) {
                if (element != 0U)
                    json << ',';
                json << static_cast<float>(plan.node_local[i][element]);
            }
            json << ']';
        }
        bool has_child = false;
        for (const auto &candidate : nodes)
            if (candidate.parent == static_cast<std::int32_t>(i)) {
                has_child = true;
                break;
            }
        if (has_child) {
            json << ",\"children\":[";
            bool first_child = true;
            for (std::size_t child = 0; child < nodes.size(); ++child) {
                if (nodes[child].parent != static_cast<std::int32_t>(i))
                    continue;
                if (!first_child)
                    json << ',';
                first_child = false;
                json << child;
            }
            json << ']';
        }
        json << '}';
    }
    // Draws showing one named material, with the same maps, share one glTF
    // material, so the material comes back shared.
    std::vector<std::size_t> gltf_material(plan.draws.size());
    std::vector<std::size_t> written;
    for (std::size_t i = 0; i < plan.draws.size(); ++i) {
        const auto &d = plan.draws[i];
        const auto same = [&](std::size_t j) {
            const auto &e = plan.draws[j];
            const auto &a = material_textures[i], &b = material_textures[j];
            return d.material >= 0 && e.material == d.material &&
                   e.base_color == d.base_color &&
                   e.roughness == d.roughness && e.metallic == d.metallic &&
                   e.bsdf == d.bsdf && a.base == b.base &&
                   a.metallic_roughness == b.metallic_roughness &&
                   a.normal == b.normal && a.emissive == b.emissive;
        };
        const auto found = std::find_if(written.begin(), written.end(), same);
        gltf_material[i] = static_cast<std::size_t>(found - written.begin());
        if (found == written.end())
            written.push_back(i);
    }
    json << "],\"meshes\":[";
    first = true;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const auto &object = nodes[i];
        if (mesh_for_object[i] < 0)
            continue;
        if (!first)
            json << ',';
        first = false;
        const auto mesh = static_cast<std::size_t>(mesh_for_object[i]);
        json << "{\"name\":" << json_string(object.name)
             << ",\"primitives\":[";
        for (std::uint32_t d = 0; d < object.draw_count; ++d) {
            if (d != 0U)
                json << ',';
            const auto draw_index =
                static_cast<std::size_t>(object.first_draw + d);
            json << "{\"attributes\":{\"POSITION\":" << (mesh * 3U)
                 << ",\"NORMAL\":" << (mesh * 3U + 1U)
                 << ",\"TEXCOORD_0\":" << (mesh * 3U + 2U) << "},"
                 << "\"indices\":" << draw_accessor(draw_index)
                 << ",\"material\":" << gltf_material[draw_index] << '}';
        }
        json << "]}";
    }
    json << ']';
    if (!plan.cameras.empty()) {
        json << ",\"cameras\":[";
        for (std::size_t i = 0; i < plan.cameras.size(); ++i) {
            if (i != 0U)
                json << ',';
            const auto &camera = plan.cameras[i];
            if (camera.orthographic)
                json
                    << "{\"type\":\"orthographic\",\"orthographic\":{\"xmag\":"
                    << camera.orthographic_scale * camera.orthographic_aspect
                    << ",\"ymag\":" << camera.orthographic_scale
                    << ",\"znear\":" << camera.near_clip
                    << ",\"zfar\":" << camera.far_clip << "}}";
            else
                json << "{\"type\":\"perspective\",\"perspective\":{\"yfov\":"
                     << camera.vertical_fov
                     << ",\"znear\":" << camera.near_clip
                     << ",\"zfar\":" << camera.far_clip << "}}";
        }
        json << ']';
    }
    json << ",\"materials\":[";
    for (std::size_t w = 0; w < written.size(); ++w) {
        if (w != 0U)
            json << ',';
        const auto i = written[w];
        const auto &draw = plan.draws[i];
        const auto &refs = material_textures[i];
        json << '{';
        if (draw.material >= 0 && static_cast<std::size_t>(draw.material) <
                                      plan.material_names.size())
            json << "\"name\":"
                 << json_string(plan.material_names[static_cast<std::size_t>(
                        draw.material)])
                 << ',';
        json << "\"pbrMetallicRoughness\":{\"baseColorFactor\":["
             << draw.base_color.x << ',' << draw.base_color.y << ','
             << draw.base_color.z << ',' << draw.bsdf.alpha << "],"
             << "\"metallicFactor\":" << draw.metallic
             << ",\"roughnessFactor\":" << draw.roughness;
        if (refs.base >= 0)
            json << ",\"baseColorTexture\":{\"index\":" << refs.base << '}';
        // Without roughness or metallic maps the packed image still carries
        // the factors' neutral 255, which leaves them as they are.
        if (refs.metallic_roughness >= 0)
            json << ",\"metallicRoughnessTexture\":{\"index\":"
                 << refs.metallic_roughness << '}';
        json << '}';
        if (refs.occlusion >= 0)
            json << ",\"occlusionTexture\":{\"index\":" << refs.occlusion
                 << '}';
        if (refs.normal >= 0)
            json << ",\"normalTexture\":{\"index\":" << refs.normal << '}';
        if (refs.emissive >= 0)
            json << ",\"emissiveTexture\":{\"index\":" << refs.emissive << '}';
        write_gltf_bsdf(json, draw.bsdf, refs.emissive >= 0);
        json << '}';
    }
    json << "],\"buffers\":[{\"byteLength\":" << buffer.size();
    if (!binary)
        json << ",\"uri\":\"data:application/octet-stream;base64,"
             << base64_encode(buffer) << "\"";
    json << "}],"
         << "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":"
         << index_offset << ",\"byteStride\":32,\"target\":34962}";
    for (std::size_t i = 0; i < plan.draws.size(); ++i) {
        const auto &draw = plan.draws[i];
        json << ",{\"buffer\":0,\"byteOffset\":"
             << (index_offset + static_cast<std::size_t>(draw.first_index) *
                                    sizeof(std::uint32_t))
             << ",\"byteLength\":"
             << (static_cast<std::size_t>(draw.index_count) *
                 sizeof(std::uint32_t))
             << ",\"target\":34963}";
    }
    if (binary)
        for (std::size_t i = 0; i < images.size(); ++i)
            json << ",{\"buffer\":0,\"byteOffset\":" << images[i].buffer_offset
                 << ",\"byteLength\":" << images[i].png.size() << '}';
    json << ']';
    if (!images.empty()) {
        json << ",\"images\":[";
        for (std::size_t i = 0; i < images.size(); ++i) {
            if (i != 0U)
                json << ',';
            if (binary)
                json << "{\"bufferView\":" << (1U + plan.draws.size() + i)
                     << ",\"mimeType\":\"image/png\"}";
            else
                json << "{\"uri\":\"data:image/png;base64,"
                     << base64_encode(images[i].png) << "\"}";
        }
        // One sampler per distinct non-default state; a texture with glTF's
        // default sampling names none, as before samplers were carried.
        std::vector<PreviewSampler> samplers;
        std::vector<std::int32_t> sampler_for_image(images.size(), -1);
        for (std::size_t i = 0; i < images.size(); ++i) {
            if (default_sampler(images[i].sampler))
                continue;
            const auto found =
                std::find(samplers.begin(), samplers.end(), images[i].sampler);
            sampler_for_image[i] =
                static_cast<std::int32_t>(found - samplers.begin());
            if (found == samplers.end())
                samplers.push_back(images[i].sampler);
        }
        json << "],\"textures\":[";
        for (std::size_t i = 0; i < images.size(); ++i) {
            if (i != 0U)
                json << ',';
            json << "{\"source\":" << i;
            if (sampler_for_image[i] >= 0)
                json << ",\"sampler\":" << sampler_for_image[i];
            json << '}';
        }
        json << ']';
        if (!samplers.empty()) {
            json << ",\"samplers\":[";
            for (std::size_t i = 0; i < samplers.size(); ++i) {
                if (i != 0U)
                    json << ',';
                const auto &sampler = samplers[i];
                json << "{\"wrapS\":" << sampler.wrap_s
                     << ",\"wrapT\":" << sampler.wrap_t;
                if (sampler.mag_filter != 0U)
                    json << ",\"magFilter\":" << sampler.mag_filter;
                if (sampler.min_filter != 0U)
                    json << ",\"minFilter\":" << sampler.min_filter;
                json << '}';
            }
            json << ']';
        }
    }
    // Per mesh: its vertex block, with the POSITION bounds glTF requires.
    json << ",\"accessors\":[";
    bool first_accessor = true;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (mesh_for_object[i] < 0)
            continue;
        const auto first_vertex = plan.vertex_first[i];
        const auto count = plan.vertex_count[i];
        Vec3 low = plan.vertices[first_vertex].position, high = low;
        for (std::uint32_t v = 0; v < count; ++v) {
            const auto &p = plan.vertices[first_vertex + v].position;
            low = {std::min(low.x, p.x), std::min(low.y, p.y),
                   std::min(low.z, p.z)};
            high = {std::max(high.x, p.x), std::max(high.y, p.y),
                    std::max(high.z, p.z)};
        }
        const auto offset = static_cast<std::size_t>(first_vertex) * 32U;
        if (!first_accessor)
            json << ',';
        first_accessor = false;
        json << "{\"bufferView\":0,\"componentType\":5126,\"count\":" << count
             << ",\"type\":\"VEC3\",\"byteOffset\":" << offset << ",\"min\":["
             << low.x << ',' << low.y << ',' << low.z << "],\"max\":["
             << high.x << ',' << high.y << ',' << high.z << "]},"
             << "{\"bufferView\":0,\"componentType\":5126,\"count\":" << count
             << ",\"type\":\"VEC3\",\"byteOffset\":" << (offset + 12U) << "},"
             << "{\"bufferView\":0,\"componentType\":5126,\"count\":" << count
             << ",\"type\":\"VEC2\",\"byteOffset\":" << (offset + 24U) << '}';
    }
    for (std::size_t i = 0; i < plan.draws.size(); ++i)
        json << ",{\"bufferView\":" << (i + 1U)
             << ",\"componentType\":5125,\"count\":"
             << plan.draws[i].index_count << ",\"type\":\"SCALAR\"}";
    json << "]}";

    const auto json_text = json.str();
    if (!binary) {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out || !(out << json_text) || !out.flush())
            throw std::runtime_error("cannot write glTF: " + path.string());
        return;
    }

    // GLB consists of a 12-byte header followed by a JSON chunk and a BIN
    // chunk. Both chunks are four-byte aligned; JSON is padded with spaces and
    // binary data with zeroes as required by the glTF 2.0 container format.
    std::vector<std::uint8_t> json_chunk(json_text.begin(), json_text.end());
    while (json_chunk.size() % 4U != 0U)
        json_chunk.push_back(static_cast<std::uint8_t>(' '));
    while (buffer.size() % 4U != 0U)
        buffer.push_back(0);
    const auto total_size = 12U + 8U + json_chunk.size() + 8U + buffer.size();
    const auto write_u32 = [](std::ofstream &out, std::uint32_t value) {
        const std::uint8_t bytes[4]{static_cast<std::uint8_t>(value),
                                    static_cast<std::uint8_t>(value >> 8U),
                                    static_cast<std::uint8_t>(value >> 16U),
                                    static_cast<std::uint8_t>(value >> 24U)};
        out.write(reinterpret_cast<const char *>(bytes), sizeof(bytes));
    };
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
        throw std::runtime_error("cannot write glTF: " + path.string());
    write_u32(out, 0x46546C67U); // "glTF"
    write_u32(out, 2U);
    write_u32(out, static_cast<std::uint32_t>(total_size));
    write_u32(out, static_cast<std::uint32_t>(json_chunk.size()));
    write_u32(out, 0x4E4F534AU); // "JSON"
    out.write(reinterpret_cast<const char *>(json_chunk.data()),
              static_cast<std::streamsize>(json_chunk.size()));
    write_u32(out, static_cast<std::uint32_t>(buffer.size()));
    write_u32(out, 0x004E4942U); // "BIN\0"
    out.write(reinterpret_cast<const char *>(buffer.data()),
              static_cast<std::streamsize>(buffer.size()));
    if (!out || !out.flush())
        throw std::runtime_error("cannot write glTF: " + path.string());
}

bool is_gltf_path(const std::filesystem::path &path) {
    auto ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return ext == ".gltf" || ext == ".glb";
}

PreviewScene import_gltf(const std::filesystem::path &path,
                         const GltfImportOptions &options,
                         GltfImportReport *report) {
    GltfImportReport local;
    GltfImportReport &out_report = report ? *report : local;

    cgltf_options parse_options{};
    parse_options.file.read = read_gltf_file;
    cgltf_data *raw = nullptr;
    const auto path_string = path.string();
    preflight_gltf_file(path);
    if (cgltf_parse_file(&parse_options, path_string.c_str(), &raw) !=
        cgltf_result_success)
        throw std::runtime_error("Not a readable glTF file: " + path_string);
    GltfPtr data(raw);
    // This must precede both buffer loading and cgltf_validate: the vendored
    // validator itself performs unaligned index reads for malformed documents.
    preflight_gltf_accessors(*data, path_string);
    if (cgltf_load_buffers(&parse_options, data.get(), path_string.c_str()) !=
        cgltf_result_success)
        throw std::runtime_error("glTF buffers missing or unreadable: " +
                                 path_string);
    if (cgltf_validate(data.get()) != cgltf_result_success)
        throw std::runtime_error("glTF failed validation: " + path_string);

    auto base_dir = path.parent_path();
    if (base_dir.empty())
        base_dir = ".";
    Importer importer(*data, std::move(base_dir), options, out_report);
    auto scene = importer.run();
    frame_preview_scene(scene);
    return scene;
}

} // namespace dcc
