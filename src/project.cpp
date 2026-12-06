#include "dcc/project.hpp"
#include "dcc/layer_filter.hpp"
#include "dcc/layer_folders.hpp"
#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <fstream>
#include <functional>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <fcntl.h>
#include <io.h>
#include <share.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

// The vendored decoders and the PNG writer, for the painted-texture export at
// the end of this file. Declarations only -- the implementations live alone in
// third_party_impl.cpp -- but they still do not clear this project's warnings.
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wold-style-cast"
#elif defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include "stb_image.h"
#include "stb_image_write.h"
#include "zstd.h"
extern "C" unsigned char *stbi_zlib_compress(unsigned char *data, int data_len,
                                             int *out_len, int quality);
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif
namespace dcc {
namespace {
using Bytes = std::vector<std::uint8_t>;
// Package fields are intentionally bounded independently of the host's
// allocation limits.  This keeps a corrupt project from turning a four-byte
// dimension or count into an unexpectedly huge allocation during recovery.
constexpr std::uint32_t kMaxCollectionEntries = 100000U;
constexpr std::uint32_t kMaxPaintedDimension = 16384U;
constexpr std::uint32_t kMaxPaintedLayers = 4096U;
// A 512 MiB cap turned away real scenes: a 7M-triangle Blender import needs
// ~600 MiB, and its Impasto paint stacks 1.6 GB more. Payloads past one
// chunk are compressed as independent chunks (zlib in v14, zstd from v15),
// which lifts zlib's int sizes off the whole; the cap is only a sanity bound.
constexpr std::uint64_t kMaxProjectPayload = 16ULL << 30U;
constexpr std::uint64_t kMaxZlibPayload =
    static_cast<std::uint64_t>(std::numeric_limits<int>::max());
constexpr std::size_t kProjectChunk = 64U << 20U;
// zstd's fast end: a 2 GB import compresses in about a second on 16 cores,
// where zlib took eight.
constexpr int kProjectZstdLevel = 1;
static_assert(std::endian::native == std::endian::little,
              "project mesh blobs are stored in host byte order");
static_assert(sizeof(Vertex) == 6 * sizeof(float), "packed project vertices");
void u32(Bytes &o, std::uint32_t v) {
    for (int i = 0; i < 4; ++i)
        o.push_back(static_cast<std::uint8_t>(v >> (i * 8)));
}
void u64(Bytes &o, std::uint64_t v) {
    for (int i = 0; i < 8; ++i)
        o.push_back(static_cast<std::uint8_t>(v >> (i * 8)));
}
// An empty span's data() is null, and vector::insert of an empty range
// forwards that straight to memmove, which is declared never-null: UBSan flags
// it and a hardened runtime is entitled to do worse. Group layers carry
// cleared pixel arrays, so this is reached on any project holding one.
void raw(Bytes &o, std::span<const std::uint8_t> v) {
    if (v.size() > UINT32_MAX)
        throw std::length_error("project field too large");
    u32(o, static_cast<std::uint32_t>(v.size()));
    if (!v.empty())
        o.insert(o.end(), v.begin(), v.end());
}
void text(Bytes &o, std::string_view v) {
    raw(o, {reinterpret_cast<const std::uint8_t *>(v.data()), v.size()});
}
// Runs body(i) for every chunk on threads of its own. The shared pool runs
// a call inline when another caller holds it, and the viewport's workers
// often do: a save then compressed gigabytes on one thread for minutes.
void for_each_chunk(std::size_t count,
                    const std::function<void(std::size_t)> &body) {
    const auto threads = std::min<std::size_t>(
        count, std::clamp(std::thread::hardware_concurrency(), 1U, 16U));
    std::atomic<std::size_t> next{0};
    std::exception_ptr error;
    std::mutex error_mutex;
    const auto work = [&] {
        for (auto i = next++; i < count; i = next++) {
            try {
                body(i);
            } catch (...) {
                const std::lock_guard lock(error_mutex);
                if (!error)
                    error = std::current_exception();
            }
        }
    };
    std::vector<std::thread> pool;
    for (std::size_t t = 1; t < threads; ++t)
        pool.emplace_back(work);
    work();
    for (auto &thread : pool)
        thread.join();
    if (error)
        std::rethrow_exception(error);
}
std::uint64_t hash(std::span<const std::uint8_t> x) {
    std::uint64_t h = 1469598103934665603ULL;
    for (auto b : x) {
        h ^= b;
        h *= 1099511628211ULL;
    }
    return h;
}
struct Reader {
    std::span<const std::uint8_t> b;
    std::size_t p{};
    std::uint32_t u32() {
        if (p + 4 > b.size())
            throw std::runtime_error("truncated project");
        std::uint32_t v{};
        for (int i = 0; i < 4; ++i)
            v |= static_cast<std::uint32_t>(b[p++]) << (i * 8);
        return v;
    }
    std::uint64_t u64() {
        if (p + 8 > b.size())
            throw std::runtime_error("truncated project");
        std::uint64_t v{};
        for (int i = 0; i < 8; ++i)
            v |= static_cast<std::uint64_t>(b[p++]) << (i * 8);
        return v;
    }
    // A field's bytes in place, valid while the buffer read is.
    std::span<const std::uint8_t> view(std::uint32_t limit = 268435456U) {
        auto n = u32();
        if (n > limit || p + n > b.size())
            throw std::runtime_error("invalid project field");
        const auto v = b.subspan(p, n);
        p += n;
        return v;
    }
    Bytes raw(std::uint32_t limit = 268435456U) {
        auto n = u32();
        if (n > limit || p + n > b.size())
            throw std::runtime_error("invalid project field");
        Bytes v(b.begin() + static_cast<std::ptrdiff_t>(p),
                b.begin() + static_cast<std::ptrdiff_t>(p + n));
        p += n;
        return v;
    }
    std::string text() {
        auto v = raw();
        return {v.begin(), v.end()};
    }
};
// Blobs are referenced, not copied, when they live in the Project being
// encoded: a scene with paint stacks holds gigabytes of them.
struct BlobBuilder {
    struct Blob {
        Bytes owned;
        std::span<const std::uint8_t> bytes;
    };
    std::map<std::string, Blob> values;
    // Addresses worked out ahead, by where the bytes lie.
    std::map<std::pair<const std::uint8_t *, std::size_t>, std::string> known;
    // Hashing is the slow part of a save, gigabytes a byte at a time, and
    // each blob's hash is independent: so all at once, on every core.
    void prehash(const std::vector<std::span<const std::uint8_t>> &spans) {
        std::vector<std::string> addresses(spans.size());
        for_each_chunk(spans.size(), [&](std::size_t i) {
            addresses[i] = content_address(spans[i]);
        });
        for (std::size_t i = 0; i < spans.size(); ++i)
            known.emplace(std::pair{spans[i].data(), spans[i].size()},
                          std::move(addresses[i]));
    }
    std::string add(std::span<const std::uint8_t> bytes) {
        const auto found = known.find({bytes.data(), bytes.size()});
        auto address =
            found != known.end() ? found->second : content_address(bytes);
        auto [it, inserted] = values.emplace(address, Blob{{}, bytes});
        if (!inserted && !std::ranges::equal(bytes, it->second.bytes))
            throw std::runtime_error("content address collision");
        return address;
    }
    std::string add_owned(Bytes bytes) {
        auto address = add(bytes);
        auto &blob = values.at(address);
        if (blob.owned.empty() && blob.bytes.data() == bytes.data()) {
            blob.owned = std::move(bytes);
            blob.bytes = blob.owned;
        }
        return address;
    }
};
// Blobs are read in place from the decoded payload, so each is copied once,
// into whatever it becomes, rather than out to this table and again.
using BlobTable = std::map<std::string, std::span<const std::uint8_t>>;
std::span<const std::uint8_t> blob_view(Reader &r, const BlobTable &blobs) {
    auto address = r.text();
    auto found = blobs.find(address);
    if (found == blobs.end())
        throw std::runtime_error("missing project blob");
    return found->second;
}
Bytes blob_ref(Reader &r, const BlobTable &blobs) {
    const auto v = blob_view(r, blobs);
    return {v.begin(), v.end()};
}
void f32(Bytes &o, float v) { u32(o, std::bit_cast<std::uint32_t>(v)); }
float f32(Reader &r) {
    const auto v = std::bit_cast<float>(r.u32());
    if (!std::isfinite(v))
        throw std::runtime_error("nonfinite preview value");
    return v;
}
// The "paint.subchannels" extension block: per painted set, in order, its
// object and layer count, then per layer each subchannel's size, authored
// flag, 8-bit blob, optional 16-bit blob, on flag and influence. Empty when
// no layer holds a subchannel, so such projects stay as they were.
constexpr std::string_view kSubchannelKey = "paint.subchannels";
Bytes encode_subchannels(const Project &p, BlobBuilder &blobs) {
    // Unpainted is absent, or a 1x1 transparent constant.
    const auto trivial = [](const PaintedChannel &ch) {
        return !ch.authored &&
               (ch.width == 0 ||
                (ch.width == 1 && ch.height == 1 &&
                 std::ranges::all_of(ch.rgba, [](auto v) { return v == 0; })));
    };
    bool any = false;
    for (const auto &set : p.painted)
        for (const auto &l : set.layers)
            for (std::size_t c = painted_core_channel_count;
                 c < painted_channel_count; ++c)
                any = any || !trivial(l.channels[c]);
    Bytes o;
    if (!any)
        return o;
    u32(o, 1U); // block version
    u32(o, static_cast<std::uint32_t>(p.painted.size()));
    for (const auto &set : p.painted) {
        text(o, set.object);
        u32(o, static_cast<std::uint32_t>(set.layers.size()));
        for (const auto &l : set.layers)
            for (std::size_t c = painted_core_channel_count;
                 c < painted_channel_count; ++c) {
                const auto &ch = l.channels[c];
                const bool empty =
                    ch.width == 0 ||
                    ch.rgba.size() != std::size_t{ch.width} * ch.height * 4;
                u32(o, empty ? 0U : ch.width);
                u32(o, empty ? 0U : ch.height);
                u32(o, ch.authored && !empty ? 1U : 0U);
                if (!empty) {
                    text(o, blobs.add(ch.rgba));
                    u32(o, ch.rgba16.empty() ? 0U : 1U);
                    if (!ch.rgba16.empty())
                        text(o,
                             blobs.add(
                                 {reinterpret_cast<const std::uint8_t *>(
                                      ch.rgba16.data()),
                                  ch.rgba16.size() * sizeof(std::uint16_t)}));
                }
                u32(o, l.channel_on[c] ? 1U : 0U);
                f32(o, l.influence[c]);
            }
    }
    return o;
}
// The "paint.seed" extension block: the sets that keep a Base seed, each
// by object name with its channels' sizes and 8-bit blobs.
constexpr std::string_view kSeedKey = "paint.seed";
Bytes encode_seeds(const Project &p, BlobBuilder &blobs) {
    Bytes o;
    std::uint32_t count = 0;
    for (const auto &set : p.painted)
        count += set.seed.empty() ? 0U : 1U;
    if (count == 0)
        return o;
    u32(o, 1U); // block version
    u32(o, count);
    for (const auto &set : p.painted) {
        if (set.seed.empty())
            continue;
        text(o, set.object);
        u32(o, static_cast<std::uint32_t>(set.seed.size()));
        for (const auto &ch : set.seed) {
            const bool ok =
                ch.width != 0 &&
                ch.rgba.size() == std::size_t{ch.width} * ch.height * 4;
            u32(o, ok ? ch.width : 0U);
            u32(o, ok ? ch.height : 0U);
            if (ok)
                text(o, blobs.add(ch.rgba));
        }
    }
    return o;
}
void decode_seeds(std::span<const std::uint8_t> bytes, const BlobTable &blobs,
                  Project &p) {
    Reader r{bytes};
    if (r.u32() != 1U)
        throw std::runtime_error("unknown seed block");
    const auto count = r.u32();
    for (std::uint32_t s = 0; s < count; ++s) {
        const auto object = r.text();
        const auto channels = r.u32();
        if (channels > painted_channel_count)
            throw std::runtime_error("invalid seed block");
        std::vector<PaintedChannel> seed(channels);
        for (auto &ch : seed) {
            ch.width = r.u32();
            ch.height = r.u32();
            if (ch.width > kMaxPaintedDimension ||
                ch.height > kMaxPaintedDimension ||
                (ch.width == 0) != (ch.height == 0))
                throw std::runtime_error("invalid seed dimensions");
            if (ch.width != 0) {
                ch.rgba = blob_ref(r, blobs);
                if (ch.rgba.size() != std::size_t{ch.width} * ch.height * 4)
                    throw std::runtime_error("seed size mismatch");
            }
        }
        for (auto &set : p.painted)
            if (set.object == object)
                set.seed = seed;
    }
}
void decode_subchannels(std::span<const std::uint8_t> bytes,
                        const BlobTable &blobs, Project &p) {
    Reader r{bytes};
    if (r.u32() != 1U)
        throw std::runtime_error("unknown subchannel block");
    if (r.u32() != p.painted.size())
        throw std::runtime_error("subchannel block does not fit");
    for (auto &set : p.painted) {
        if (r.text() != set.object || r.u32() != set.layers.size())
            throw std::runtime_error("subchannel block does not fit");
        for (auto &l : set.layers)
            for (std::size_t c = painted_core_channel_count;
                 c < painted_channel_count; ++c) {
                auto &ch = l.channels[c];
                ch = PaintedChannel{};
                ch.width = r.u32();
                ch.height = r.u32();
                ch.authored = r.u32() != 0U;
                if (ch.width > kMaxPaintedDimension ||
                    ch.height > kMaxPaintedDimension ||
                    (ch.width == 0) != (ch.height == 0))
                    throw std::runtime_error(
                        "invalid painted channel dimensions");
                if (ch.width != 0) {
                    const auto texels = std::size_t{ch.width} * ch.height;
                    ch.rgba = blob_ref(r, blobs);
                    if (ch.rgba.size() != texels * 4)
                        throw std::runtime_error(
                            "painted channel size mismatch");
                    if (r.u32() != 0U) {
                        const auto wide = blob_view(r, blobs);
                        if (wide.size() != texels * 8)
                            throw std::runtime_error(
                                "painted channel size mismatch");
                        ch.rgba16.resize(texels * 4);
                        std::memcpy(ch.rgba16.data(), wide.data(),
                                    wide.size());
                    }
                }
                l.channel_on[c] = r.u32() != 0U;
                const float w = f32(r);
                if (!(w >= 0.F && w <= 1.F))
                    throw std::runtime_error("invalid layer influence");
                l.influence[c] = w;
            }
    }
    if (r.p != r.b.size())
        throw std::runtime_error("trailing subchannel data");
}
void vec3(Bytes &o, Vec3 v) {
    f32(o, v.x);
    f32(o, v.y);
    f32(o, v.z);
}
Vec3 vec3(Reader &r) { return {f32(r), f32(r), f32(r)}; }
// The counts decode_preview accepts. Saving checks them too: a project that
// saved but could not load used to reopen its .bak without a word.
constexpr std::uint32_t kMaxPreviewVertices = 20000000U,
                        kMaxPreviewIndices = 120000000U,
                        kMaxPreviewEntries = 100000U,
                        kMaxPreviewTextures = 65536U;
void check_preview_counts(std::uint64_t nv, std::uint64_t ni, std::uint64_t nd,
                          std::uint64_t nt, std::uint64_t nl, std::uint64_t no,
                          std::uint64_t nc) {
    if (nv > kMaxPreviewVertices || ni > kMaxPreviewIndices ||
        nd > kMaxPreviewEntries || nt > kMaxPreviewTextures ||
        nl > kMaxPreviewEntries || no > kMaxPreviewEntries ||
        nc > kMaxPreviewEntries)
        throw std::runtime_error("invalid packaged preview counts (limit: 20M "
                                 "vertices, 40M triangles)");
}
void encode_bsdf(Bytes &o, const BsdfInputs &b) {
    vec3(o, b.emission_color);
    f32(o, b.emission_strength);
    f32(o, b.alpha);
    u32(o, static_cast<std::uint32_t>(b.alpha_mode));
    f32(o, b.alpha_cutoff);
    f32(o, b.transmission);
    f32(o, b.ior);
    f32(o, b.coat);
    f32(o, b.coat_roughness);
    f32(o, b.sheen);
    f32(o, b.sheen_roughness);
    vec3(o, b.sheen_tint);
    f32(o, b.specular_level);
    vec3(o, b.specular_tint);
}
void encode_volume(Bytes &o, const VolumeInputs &v) {
    f32(o, v.density);
    vec3(o, v.color);
    vec3(o, v.absorption_color);
    f32(o, v.anisotropy);
    vec3(o, v.emission_color);
    f32(o, v.emission_strength);
    u32(o, v.surface ? 1U : 0U);
}
VolumeInputs decode_volume(Reader &r) {
    VolumeInputs v;
    v.density = f32(r);
    v.color = vec3(r);
    v.absorption_color = vec3(r);
    v.anisotropy = f32(r);
    v.emission_color = vec3(r);
    v.emission_strength = f32(r);
    const auto surface = r.u32();
    if (surface > 1U)
        throw std::runtime_error("invalid packaged volume surface flag");
    v.surface = surface == 1U;
    validate_volume_inputs(v);
    return v;
}
BsdfInputs decode_bsdf(Reader &r) {
    BsdfInputs b;
    b.emission_color = vec3(r);
    b.emission_strength = f32(r);
    b.alpha = f32(r);
    const auto mode = r.u32();
    if (mode > static_cast<std::uint32_t>(AlphaMode::blend))
        throw std::runtime_error("invalid packaged alpha mode");
    b.alpha_mode = static_cast<AlphaMode>(mode);
    b.alpha_cutoff = f32(r);
    b.transmission = f32(r);
    b.ior = f32(r);
    b.coat = f32(r);
    b.coat_roughness = f32(r);
    b.sheen = f32(r);
    b.sheen_roughness = f32(r);
    b.sheen_tint = vec3(r);
    b.specular_level = f32(r);
    b.specular_tint = vec3(r);
    validate_bsdf_inputs(b);
    return b;
}
void decode_materials(Reader &r, PreviewScene &s) {
    const auto count = r.u32();
    if (count > kMaxPreviewEntries)
        throw std::runtime_error("too many packaged materials");
    s.materials.resize(count);
    for (auto &m : s.materials) {
        m.name = r.text();
        m.base_color = vec3(r);
        m.roughness = f32(r);
        m.metallic = f32(r);
        for (auto &t : m.textures) {
            t = std::bit_cast<std::int32_t>(r.u32());
            if (t < -1 || t >= static_cast<std::int32_t>(s.textures.size()))
                throw std::runtime_error("invalid packaged material map");
        }
        m.subsurface = f32(r);
        m.subsurface_radius = vec3(r);
        m.bsdf = decode_bsdf(r);
    }
    for (auto &d : s.draws) {
        d.material = std::bit_cast<std::int32_t>(r.u32());
        if (d.material < -1 || d.material >= static_cast<std::int32_t>(count))
            throw std::runtime_error("invalid packaged draw material");
    }
}
Bytes encode_preview(const PreviewScene &s, BlobBuilder *blobs = nullptr) {
    check_preview_counts(s.vertices.size(), s.indices.size(), s.draws.size(),
                         s.textures.size(), s.lights.size(), s.objects.size(),
                         s.cameras.size());
    Bytes o;
    u32(o, static_cast<std::uint32_t>(s.vertices.size()));
    u32(o, static_cast<std::uint32_t>(s.indices.size()));
    u32(o, static_cast<std::uint32_t>(s.draws.size()));
    u32(o, static_cast<std::uint32_t>(s.textures.size()));
    u32(o, static_cast<std::uint32_t>(s.lights.size()));
    u32(o, static_cast<std::uint32_t>(s.objects.size()));
    u32(o, static_cast<std::uint32_t>(s.cameras.size()));
    vec3(o, s.ambient);
    for (const auto &v : s.vertices) {
        vec3(o, v.position);
        vec3(o, v.normal);
        f32(o, v.u);
        f32(o, v.v);
    }
    for (auto i : s.indices)
        u32(o, i);
    for (const auto &d : s.draws) {
        u32(o, d.first_index);
        u32(o, d.index_count);
        vec3(o, d.base_color);
        f32(o, d.roughness);
        f32(o, d.metallic);
        for (auto t : d.textures)
            u32(o, std::bit_cast<std::uint32_t>(t));
        f32(o, d.subsurface);
        vec3(o, d.subsurface_radius);
    }
    for (const auto &t : s.textures) {
        u32(o, t.width);
        u32(o, t.height);
        if (blobs)
            text(o, blobs->add(t.rgba));
        else
            raw(o, t.rgba);
    }
    for (const auto &l : s.lights) {
        u32(o, static_cast<std::uint32_t>(l.type));
        vec3(o, l.color);
        f32(o, l.intensity);
        vec3(o, l.position);
        vec3(o, l.direction);
        f32(o, l.inner_cos);
        f32(o, l.outer_cos);
    }
    for (const auto &c : s.cameras) {
        u32(o, c.orthographic ? 1U : 0U);
        f32(o, c.vertical_fov);
        f32(o, c.orthographic_scale);
        f32(o, c.near_clip);
        f32(o, c.far_clip);
        vec3(o, c.position);
        vec3(o, c.direction);
        vec3(o, c.up);
        f32(o, c.display_size);
    }
    for (const auto &n : s.objects) {
        text(o, n.name);
        u32(o, n.first_draw);
        u32(o, n.draw_count);
        u32(o, std::bit_cast<std::uint32_t>(n.parent));
        u32(o, static_cast<std::uint32_t>(n.kind));
        u32(o, static_cast<std::uint32_t>(n.type));
        u32(o, (n.hide_viewport ? 1U : 0U) | (n.hide_render ? 2U : 0U));
        u64(o, n.persistent_id);
        u32(o, std::bit_cast<std::uint32_t>(n.sibling_order));
    }
    u32(o, static_cast<std::uint32_t>(s.seams.size()));
    for (const auto &e : s.seams) {
        vec3(o, e.p0);
        vec3(o, e.p1);
    }
    // Format 19: what an interchange round trip needs.
    for (const auto &n : s.objects)
        for (const auto value : n.rest)
            f32(o, value);
    f32(o, s.unit_scale);
    vec3(o, s.unit_origin);
    for (const auto &c : s.cameras)
        f32(o, c.orthographic_aspect);
    for (const auto &t : s.textures) {
        u32(o, t.sampler.wrap_s);
        u32(o, t.sampler.wrap_t);
        u32(o, t.sampler.mag_filter);
        u32(o, t.sampler.min_filter);
    }
    // Format 20: surface sculpt face sets and hidden triangles per draw;
    // format 28, the triangles sculpted by hand.
    for (const auto &d : s.draws) {
        u32(o, static_cast<std::uint32_t>(d.face_sets.size()));
        for (const auto set : d.face_sets)
            u32(o, set);
        raw(o, d.hidden);
        raw(o, d.hand);
    }
    // Format 29: depth of field.
    for (const auto &c : s.cameras) {
        u32(o, c.dof ? 1U : 0U);
        f32(o, c.fstop);
        f32(o, c.focus_distance);
    }
    // Format 30: the Principled BSDF's other inputs.
    for (const auto &d : s.draws)
        encode_bsdf(o, d.bsdf);
    // Format 31: named materials, and which each draw shows.
    u32(o, static_cast<std::uint32_t>(s.materials.size()));
    for (const auto &m : s.materials) {
        text(o, m.name);
        vec3(o, m.base_color);
        f32(o, m.roughness);
        f32(o, m.metallic);
        for (auto t : m.textures)
            u32(o, std::bit_cast<std::uint32_t>(t));
        f32(o, m.subsurface);
        vec3(o, m.subsurface_radius);
        encode_bsdf(o, m.bsdf);
    }
    for (const auto &d : s.draws)
        u32(o, std::bit_cast<std::uint32_t>(d.material));
    // Format 32: soft and area lights.
    for (const auto &l : s.lights) {
        f32(o, l.radius);
        f32(o, l.angle);
        u32(o, static_cast<std::uint32_t>(l.shape));
        f32(o, l.size);
        f32(o, l.size_y);
        vec3(o, l.axis);
    }
    // Format 33: the Outliner's flags.
    for (const auto &n : s.objects) {
        u32(o, (n.exclude ? 1U : 0U) | (n.hide_select ? 2U : 0U) |
                   (n.holdout ? 4U : 0U) | (n.indirect_only ? 8U : 0U) |
                   (n.shadow_catcher ? 16U : 0U) |
                   (n.flat_shading ? 32U : 0U));
        u32(o, n.color_tag);
    }
    // Format 34: links and instances.
    for (const auto &n : s.objects) {
        u32(o, static_cast<std::uint32_t>(n.collections.size()));
        for (const auto link : n.collections)
            u32(o, std::bit_cast<std::uint32_t>(link));
        u32(o, std::bit_cast<std::uint32_t>(n.instance_of));
    }
    // Format 35: per-ray object visibility.
    for (const auto &n : s.objects) {
        if ((n.ray_visibility & ~kRayAll) != 0)
            throw std::runtime_error("invalid ray visibility");
        u32(o, n.ray_visibility);
    }
    // Format 36: material volumes, draws' then materials'.
    for (const auto &d : s.draws)
        encode_volume(o, d.volume);
    for (const auto &m : s.materials)
        encode_volume(o, m.volume);
    // Format 37: emission sampling, draws' then materials', and each
    // camera's aperture shape and focus object.
    for (const auto &d : s.draws)
        u32(o, static_cast<std::uint32_t>(d.bsdf.emission_sampling));
    for (const auto &m : s.materials)
        u32(o, static_cast<std::uint32_t>(m.bsdf.emission_sampling));
    for (const auto &c : s.cameras) {
        u32(o, c.aperture_blades);
        f32(o, c.aperture_rotation);
        f32(o, c.aperture_ratio);
        u32(o, std::bit_cast<std::uint32_t>(c.focus_object));
    }
    // Format 40: quad pairs per draw. Flags that no longer match the draw's
    // triangles (an edit since rewrote them) are dropped, not saved.
    for (const auto &d : s.draws) {
        const bool fits = d.quad_second.size() == d.index_count / 3U;
        static const std::vector<std::uint8_t> none;
        raw(o, fits ? d.quad_second : none);
    }
    return o;
}
// What each format version added to the preview payload is read only from
// that version on; earlier payloads keep the struct defaults.
PreviewScene decode_preview(std::span<const std::uint8_t> b,
                            const BlobTable *blobs, std::uint32_t version) {
    const bool sibling_order = version >= 7, display_size = version >= 10,
               subsurface = version >= 17, round_trip = version >= 19,
               regions = version >= 20, hand = version >= 28,
               dof = version >= 29, bsdf = version >= 30,
               materials = version >= 31, soft_lights = version >= 32,
               outliner_flags = version >= 33, outliner_links = version >= 34;
    Reader r{b};
    PreviewScene s;
    const auto nv = r.u32(), ni = r.u32(), nd = r.u32(), nt = r.u32(),
               nl = r.u32(), no = r.u32(), nc = r.u32();
    check_preview_counts(nv, ni, nd, nt, nl, no, nc);
    s.ambient = vec3(r);
    s.vertices.resize(nv);
    for (auto &v : s.vertices) {
        v.position = vec3(r);
        v.normal = vec3(r);
        v.u = f32(r);
        v.v = f32(r);
    }
    s.indices.resize(ni);
    for (auto &i : s.indices)
        i = r.u32();
    s.draws.resize(nd);
    for (auto &d : s.draws) {
        d.first_index = r.u32();
        d.index_count = r.u32();
        d.base_color = vec3(r);
        d.roughness = f32(r);
        d.metallic = f32(r);
        for (auto &t : d.textures)
            t = std::bit_cast<std::int32_t>(r.u32());
        if (subsurface) {
            d.subsurface = f32(r);
            d.subsurface_radius = vec3(r);
            if (d.subsurface < 0.F || d.subsurface > 1.F ||
                d.subsurface_radius.x < 0.F || d.subsurface_radius.y < 0.F ||
                d.subsurface_radius.z < 0.F)
                throw std::runtime_error("invalid packaged subsurface");
        }
    }
    s.textures.resize(nt);
    for (auto &t : s.textures) {
        t.width = r.u32();
        t.height = r.u32();
        t.rgba = blobs ? blob_ref(r, *blobs) : r.raw();
        if (t.width == 0 || t.height == 0 ||
            t.rgba.size() != static_cast<std::size_t>(t.width) * t.height * 4U)
            throw std::runtime_error("invalid packaged preview texture");
    }
    s.lights.resize(nl);
    for (auto &l : s.lights) {
        const auto type = r.u32();
        if (type > (soft_lights ? 3U : 2U))
            throw std::runtime_error("invalid packaged light");
        l.type = static_cast<PreviewLightType>(type);
        l.color = vec3(r);
        l.intensity = f32(r);
        l.position = vec3(r);
        l.direction = vec3(r);
        l.inner_cos = f32(r);
        l.outer_cos = f32(r);
    }
    s.cameras.resize(nc);
    for (auto &c : s.cameras) {
        c.orthographic = r.u32() != 0U;
        c.vertical_fov = f32(r);
        c.orthographic_scale = f32(r);
        c.near_clip = f32(r);
        c.far_clip = f32(r);
        c.position = vec3(r);
        c.direction = vec3(r);
        c.up = vec3(r);
        if (display_size)
            c.display_size = f32(r);
        if (!(c.near_clip > 0.F) || !(c.far_clip > c.near_clip) ||
            !(c.display_size > 0.F))
            throw std::runtime_error("invalid packaged camera");
    }
    s.objects.resize(no);
    for (auto &n : s.objects) {
        n.name = r.text();
        n.first_draw = r.u32();
        n.draw_count = r.u32();
        n.parent = std::bit_cast<std::int32_t>(r.u32());
        n.kind = static_cast<PreviewNodeKind>(r.u32());
        n.type = static_cast<PreviewObjectType>(r.u32());
        const auto vis = r.u32();
        n.hide_viewport = (vis & 1U) != 0;
        n.hide_render = (vis & 2U) != 0;
        n.persistent_id = r.u64();
        if (sibling_order)
            n.sibling_order = std::bit_cast<std::int32_t>(r.u32());
    }
    const auto ns = r.u32();
    if (ns > 120000000U)
        throw std::runtime_error("too many packaged seams");
    s.seams.resize(ns);
    for (auto &e : s.seams) {
        e.p0 = vec3(r);
        e.p1 = vec3(r);
    }
    if (round_trip) {
        for (auto &n : s.objects)
            for (auto &value : n.rest)
                value = f32(r);
        s.unit_scale = f32(r);
        s.unit_origin = vec3(r);
        for (auto &c : s.cameras)
            c.orthographic_aspect = f32(r);
        const auto sampler_value = [&r] {
            const auto value = r.u32();
            if (value > 0xFFFFU)
                throw std::runtime_error("invalid packaged sampler");
            return static_cast<std::uint16_t>(value);
        };
        for (auto &t : s.textures) {
            t.sampler.wrap_s = sampler_value();
            t.sampler.wrap_t = sampler_value();
            t.sampler.mag_filter = sampler_value();
            t.sampler.min_filter = sampler_value();
        }
        validate_round_trip_data(s);
    }
    if (regions)
        for (auto &d : s.draws) {
            const auto sets = r.u32();
            if (sets != 0U && sets != d.index_count / 3U)
                throw std::runtime_error("invalid packaged face sets");
            d.face_sets.resize(sets);
            for (auto &set : d.face_sets)
                if ((set = r.u32()) > 0x3FFFFFFFU)
                    throw std::runtime_error("invalid packaged face set");
            d.hidden = r.raw(kMaxPreviewIndices / 3U);
            if (!d.hidden.empty() && d.hidden.size() != d.index_count / 3U)
                throw std::runtime_error("invalid packaged hidden flags");
            for (const auto flag : d.hidden)
                if (flag > 1U)
                    throw std::runtime_error("invalid packaged hidden flag");
            if (!hand)
                continue;
            d.hand = r.raw(kMaxPreviewIndices / 3U);
            if (!d.hand.empty() && d.hand.size() != d.index_count / 3U)
                throw std::runtime_error("invalid packaged hand flags");
            for (const auto flag : d.hand)
                if (flag > 1U)
                    throw std::runtime_error("invalid packaged hand flag");
        }
    if (dof)
        for (auto &c : s.cameras) {
            const auto on = r.u32();
            c.fstop = f32(r);
            c.focus_distance = f32(r);
            if (on > 1U || !(c.fstop > 0.F) || !std::isfinite(c.fstop) ||
                !(c.focus_distance > 0.F) || !std::isfinite(c.focus_distance))
                throw std::runtime_error("invalid packaged depth of field");
            c.dof = on != 0U;
        }
    if (bsdf)
        for (auto &d : s.draws)
            d.bsdf = decode_bsdf(r);
    if (materials)
        decode_materials(r, s);
    if (soft_lights)
        for (auto &l : s.lights) {
            l.radius = f32(r);
            l.angle = f32(r);
            const auto shape = r.u32();
            l.size = f32(r);
            l.size_y = f32(r);
            l.axis = vec3(r);
            if (shape > 3U || !(l.radius >= 0.F) || !(l.angle >= 0.F) ||
                !(l.size > 0.F) || !(l.size_y > 0.F) ||
                !std::isfinite(l.radius) || !std::isfinite(l.size) ||
                !std::isfinite(l.size_y))
                throw std::runtime_error("invalid packaged light size");
            l.shape = static_cast<AreaShape>(shape);
        }
    if (outliner_flags)
        for (auto &n : s.objects) {
            const auto flags = r.u32();
            const auto tag = r.u32();
            if (tag > 8U)
                throw std::runtime_error("invalid packaged colour tag");
            n.exclude = (flags & 1U) != 0;
            n.hide_select = (flags & 2U) != 0;
            n.holdout = (flags & 4U) != 0;
            n.indirect_only = (flags & 8U) != 0;
            // 16 is the shadow catcher; projects before it never set it.
            n.shadow_catcher = (flags & 16U) != 0;
            // 32 is Shade Flat (format 38); projects before it never set it.
            n.flat_shading = (flags & 32U) != 0;
            n.color_tag = static_cast<std::uint8_t>(tag);
        }
    if (outliner_links)
        for (auto &n : s.objects) {
            const auto links = r.u32();
            if (links > no)
                throw std::runtime_error("too many packaged collection links");
            n.collections.resize(links);
            for (auto &link : n.collections) {
                link = std::bit_cast<std::int32_t>(r.u32());
                if (link < 0 || static_cast<std::uint32_t>(link) >= no)
                    throw std::runtime_error(
                        "invalid packaged collection link");
            }
            n.instance_of = std::bit_cast<std::int32_t>(r.u32());
            if (n.instance_of < -1 ||
                n.instance_of >= static_cast<std::int64_t>(no))
                throw std::runtime_error(
                    "invalid packaged collection instance");
        }
    if (version >= 35)
        for (auto &n : s.objects) {
            n.ray_visibility = r.u32();
            if ((n.ray_visibility & ~kRayAll) != 0)
                throw std::runtime_error("invalid ray visibility");
        }
    if (version >= 36) {
        for (auto &d : s.draws)
            d.volume = decode_volume(r);
        for (auto &m : s.materials)
            m.volume = decode_volume(r);
    }
    if (version >= 37) {
        const auto sampling = [&r] {
            const auto v = r.u32();
            if (v > static_cast<std::uint32_t>(EmissionSampling::both))
                throw std::runtime_error("invalid emission sampling");
            return static_cast<EmissionSampling>(v);
        };
        for (auto &d : s.draws)
            d.bsdf.emission_sampling = sampling();
        for (auto &m : s.materials)
            m.bsdf.emission_sampling = sampling();
        for (auto &c : s.cameras) {
            c.aperture_blades = r.u32();
            c.aperture_rotation = f32(r);
            c.aperture_ratio = f32(r);
            c.focus_object = std::bit_cast<std::int32_t>(r.u32());
            if (c.aperture_blades > 64U ||
                !std::isfinite(c.aperture_rotation) ||
                !(c.aperture_ratio > 0.F) ||
                !std::isfinite(c.aperture_ratio) || c.focus_object < -1 ||
                c.focus_object >= static_cast<std::int64_t>(s.objects.size()))
                throw std::runtime_error("invalid packaged camera lens");
        }
    }
    if (version >= 40)
        for (auto &d : s.draws) {
            d.quad_second = r.raw(kMaxPreviewIndices / 3U);
            if (!d.quad_second.empty() &&
                d.quad_second.size() != d.index_count / 3U)
                throw std::runtime_error("invalid packaged quad flags");
            for (const auto flag : d.quad_second)
                if (flag > 1U)
                    throw std::runtime_error("invalid packaged quad flag");
        }
    if (r.p != r.b.size())
        throw std::runtime_error("trailing packaged preview data");
    for (auto i : s.indices)
        if (i >= s.vertices.size())
            throw std::runtime_error("packaged preview index out of range");
    repair_unbound_channel_slots(s);
    return s;
}
Bytes encode(const Project &p) {
    Bytes payload;
    BlobBuilder blobs;
    {
        // The large blobs, hashed together up front; encode_preview's and the
        // small ones are hashed as they are added.
        std::vector<std::span<const std::uint8_t>> large;
        const auto want = [&](std::span<const std::uint8_t> bytes) {
            if (bytes.size() >= (1U << 16U))
                large.push_back(bytes);
        };
        for (const auto &[id, v] : p.scene.meshes()) {
            want({reinterpret_cast<const std::uint8_t *>(v.vertices.data()),
                  v.vertices.size() * sizeof(Vertex)});
            want({reinterpret_cast<const std::uint8_t *>(v.indices.data()),
                  v.indices.size() * sizeof(std::uint32_t)});
        }
        for (const auto &[id, d] : p.material_documents)
            for (const auto &l : d.layers()) {
                want({reinterpret_cast<const std::uint8_t *>(l.mask.data()),
                      l.mask.size() * sizeof(float)});
                for (const auto &x : l.pixels)
                    want({reinterpret_cast<const std::uint8_t *>(x.data()),
                          x.size() * sizeof(float)});
            }
        for (const auto &[name, data] : p.volumes)
            want(data);
        for (const auto &set : p.painted)
            for (const auto &l : set.layers)
                for (const auto &ch : l.channels)
                    want(ch.rgba);
        if (p.preview_scene)
            for (const auto &t : p.preview_scene->textures)
                want(t.rgba);
        blobs.prehash(large);
    }
    Transaction scene;
    // v11: mesh geometry is binary blobs. The transaction's text form spent
    // ~66 bytes a vertex, which alone overran the payload cap on large scenes.
    u32(payload, static_cast<std::uint32_t>(p.scene.meshes().size()));
    for (auto &[id, v] : p.scene.meshes()) {
        u64(payload, id.value);
        text(payload, v.name);
        text(payload, blobs.add({reinterpret_cast<const std::uint8_t *>(
                                     v.vertices.data()),
                                 v.vertices.size() * sizeof(Vertex)}));
        text(payload, blobs.add({reinterpret_cast<const std::uint8_t *>(
                                     v.indices.data()),
                                 v.indices.size() * sizeof(std::uint32_t)}));
    }
    for (auto &[id, v] : p.scene.materials())
        scene.commands.emplace_back(CreateMaterial{v});
    for (auto &[id, v] : p.scene.images())
        scene.commands.emplace_back(CreateImage{v});
    for (auto &[id, v] : p.scene.objects())
        scene.commands.emplace_back(CreateObject{v});
    text(payload, serialize(scene));
    u32(payload, static_cast<std::uint32_t>(p.material_documents.size()));
    for (auto &[id, d] : p.material_documents) {
        u64(payload, id.value);
        u32(payload, d.width());
        u32(payload, d.height());
        u32(payload, static_cast<std::uint32_t>(d.layers().size()));
        for (auto &l : d.layers()) {
            u64(payload, l.id);
            text(payload, l.name);
            u32(payload, l.group ? 1U : 0U);
            u64(payload, l.parent.value_or(0));
            u32(payload, static_cast<std::uint32_t>(l.blend));
            u32(payload, std::bit_cast<std::uint32_t>(l.opacity));
            std::uint32_t vis{};
            for (std::size_t i = 0; i < l.visible.size(); ++i)
                if (l.visible[i])
                    vis |= 1U << i;
            u32(payload, vis);
            text(payload, blobs.add({reinterpret_cast<const std::uint8_t *>(
                                         l.mask.data()),
                                     l.mask.size() * sizeof(float)}));
            for (auto &x : l.pixels)
                text(payload,
                     blobs.add(
                         {reinterpret_cast<const std::uint8_t *>(x.data()),
                          x.size() * sizeof(float)}));
        }
    }
    u32(payload, static_cast<std::uint32_t>(p.volumes.size()));
    for (auto &[name, data] : p.volumes) {
        text(payload, name);
        text(payload, blobs.add(data));
    }
    text(payload, blobs.add(p.journal));
    u32(payload, static_cast<std::uint32_t>(p.painted.size()));
    for (auto &set : p.painted) {
        text(payload, set.object);
        u32(payload, set.resolution);
        u32(payload, static_cast<std::uint32_t>(set.layers.size()));
        // Stacks built outside the viewport (importers, scripts, tests) leave
        // every id at 0; those are numbered in stack order, which is what
        // load gives a pre-v25 stack. Unique ids are kept as they are.
        std::vector<std::uint32_t> ids;
        for (const auto &l : set.layers)
            ids.push_back(l.id);
        std::ranges::sort(ids);
        const bool unique_ids = std::ranges::adjacent_find(ids) == ids.end();
        std::uint32_t position = 0;
        for (auto &l : set.layers) {
            const auto id = unique_ids ? l.id : position;
            ++position;
            text(payload, l.name);
            u32(payload, l.visible ? 1U : 0U);
            u32(payload, std::bit_cast<std::uint32_t>(l.opacity));
            u32(payload, static_cast<std::uint32_t>(l.blend));
            for (std::size_t ci = 0; ci < painted_core_channel_count; ++ci) {
                const auto &ch = l.channels[ci];
                u32(payload, ch.width);
                u32(payload, ch.height);
                u32(payload, ch.authored ? 1U : 0U);
                text(payload, blobs.add(ch.rgba));
                u32(payload, ch.rgba16.empty() ? 0U : 1U);
                if (!ch.rgba16.empty())
                    text(
                        payload,
                        blobs.add({reinterpret_cast<const std::uint8_t *>(
                                       ch.rgba16.data()),
                                   ch.rgba16.size() * sizeof(std::uint16_t)}));
            }
            u32(payload, l.mask.width);
            u32(payload, l.mask.height);
            if (l.mask.width != 0)
                text(payload, blobs.add(l.mask.rgba));
            u32(payload, l.mask_enabled ? 1U : 0U);
            text(payload, l.fill);
            f32(payload, l.fill_scale);
            text(payload, l.mask_stack);
            u32(payload, l.mask_paint.width);
            u32(payload, l.mask_paint.height);
            if (l.mask_paint.width != 0)
                text(payload, blobs.add(l.mask_paint.rgba));
            text(payload, l.filter);
            u32(payload, id);
            u32(payload, static_cast<std::uint32_t>(l.fill_projection));
            f32(payload, l.fill_sharpness);
            u32(payload, l.folder ? 1U : 0U);
            // Renumbered ids would leave the parents naming nothing.
            u32(payload, unique_ids ? l.parent : 0U);
        }
    }
    u32(payload, static_cast<std::uint32_t>(p.seams.size()));
    for (const auto &seam : p.seams)
        for (auto point : {seam.p0, seam.p1})
            for (float value : {point.x, point.y, point.z})
                u32(payload, std::bit_cast<std::uint32_t>(value));
    text(payload, p.seam_source);
    u32(payload, p.preview_scene ? 1U : 0U);
    if (p.preview_scene) {
        auto preview = encode_preview(*p.preview_scene, &blobs);
        text(payload, blobs.add_owned(std::move(preview)));
    }
    u32(payload, p.world ? 1U : 0U);
    if (p.world) {
        u32(payload, p.world->source);
        text(payload, p.world->hdri);
        f32(payload, p.world->strength);
        f32(payload, p.world->rotation);
        u32(payload, p.world->background ? 1U : 0U);
    }
    for (const auto &set : p.painted) {
        u32(payload, static_cast<std::uint32_t>(set.shared.size()));
        for (const auto &name : set.shared)
            text(payload, name);
    }
    u32(payload, p.outliner_expanded ? 1U : 0U);
    if (p.outliner_expanded) {
        u32(payload, static_cast<std::uint32_t>(p.outliner_expanded->size()));
        for (const auto id : *p.outliner_expanded)
            u64(payload, id);
    }
    u32(payload, p.painted_bound ? 1U : 0U);
    for (const auto &set : p.painted)
        text(payload, set.bake_source);
    for (const auto &set : p.painted)
        for (const auto &l : set.layers) {
            std::uint32_t on{};
            for (std::size_t c = 0; c < painted_core_channel_count; ++c)
                if (l.channel_on[c])
                    on |= 1U << c;
            u32(payload, on);
            for (std::size_t c = 0; c < painted_core_channel_count; ++c)
                u32(payload, std::bit_cast<std::uint32_t>(l.influence[c]));
        }
    // Last, always: the extension blocks (format 42). The subchannel block
    // is made from the layers, replacing any copy an older build kept.
    // So is the seed block, from the stacks' seeds.
    const auto subchannels = encode_subchannels(p, blobs);
    const auto seeds = encode_seeds(p, blobs);
    const auto generated = [](std::string_view key) {
        return key == kSubchannelKey || key == kSeedKey;
    };
    std::uint32_t blocks = 0;
    for (const auto &[key, bytes] : p.extensions)
        blocks += generated(key) ? 0U : 1U;
    blocks += (subchannels.empty() ? 0U : 1U) + (seeds.empty() ? 0U : 1U);
    u32(payload, blocks);
    for (const auto &[key, bytes] : p.extensions) {
        if (generated(key))
            continue;
        text(payload, key);
        raw(payload, bytes);
    }
    if (!subchannels.empty()) {
        text(payload, kSubchannelKey);
        raw(payload, subchannels);
    }
    if (!seeds.empty()) {
        text(payload, kSeedKey);
        raw(payload, seeds);
    }
    // The payload is the blob table, then the logical record. Small ones are
    // assembled and framed whole (codec 0 raw, 1 zlib). A large one is never
    // assembled: its pieces -- framing, each blob where it lies, the record --
    // are cut into chunks and compressed in parallel with zstd (codec 3).
    std::deque<Bytes> owned;
    std::vector<std::span<const std::uint8_t>> segments;
    {
        Bytes head;
        u32(head, static_cast<std::uint32_t>(blobs.values.size()));
        for (const auto &[address, blob] : blobs.values) {
            text(head, address);
            if (blob.bytes.size() > UINT32_MAX)
                throw std::length_error("project field too large");
            u32(head, static_cast<std::uint32_t>(blob.bytes.size()));
            segments.push_back(owned.emplace_back(std::move(head)));
            head.clear();
            if (!blob.bytes.empty())
                segments.push_back(blob.bytes);
        }
        segments.push_back(owned.emplace_back(std::move(head)));
    }
    segments.push_back(payload);
    std::size_t expanded = 0;
    for (const auto segment : segments)
        expanded += segment.size();
    if (expanded > kMaxProjectPayload)
        throw std::length_error("project payload exceeds 16 GiB");
    Bytes out{'A', 'N', 'D', 'C', 'C', 'P', 'R', 'J'};
    u32(out, project_format_version);
    u64(out, 0);
    u64(out, 0);
    if (expanded > kProjectChunk) {
        // Pieces under 1 MiB are gathered into one buffer; larger ones are
        // compressed in place, cut at the chunk size.
        std::vector<std::span<const std::uint8_t>> sources;
        Bytes gathered;
        const auto flush = [&] {
            if (gathered.empty())
                return;
            sources.push_back(owned.emplace_back(std::move(gathered)));
            gathered.clear();
        };
        for (const auto segment : segments) {
            if (segment.size() < (1U << 20U)) {
                gathered.insert(gathered.end(), segment.begin(),
                                segment.end());
                if (gathered.size() >= kProjectChunk)
                    flush();
                continue;
            }
            flush();
            for (std::size_t at = 0; at < segment.size(); at += kProjectChunk)
                sources.push_back(segment.subspan(
                    at, std::min(kProjectChunk, segment.size() - at)));
        }
        flush();
        std::vector<Bytes> chunks(sources.size());
        for_each_chunk(sources.size(), [&](std::size_t i) {
            chunks[i].resize(ZSTD_compressBound(sources[i].size()));
            const auto size = ZSTD_compress(
                chunks[i].data(), chunks[i].size(), sources[i].data(),
                sources[i].size(), kProjectZstdLevel);
            if (ZSTD_isError(size))
                throw std::runtime_error("cannot compress project");
            chunks[i].resize(size);
        });
        u32(out, 3);
        u64(out, expanded);
        u32(out, static_cast<std::uint32_t>(chunks.size()));
        for (std::size_t i = 0; i < chunks.size(); ++i) {
            u32(out, static_cast<std::uint32_t>(sources[i].size()));
            raw(out, chunks[i]);
            Bytes().swap(chunks[i]);
        }
    } else {
        Bytes whole;
        whole.reserve(expanded);
        for (const auto segment : segments)
            whole.insert(whole.end(), segment.begin(), segment.end());
        std::uint32_t codec = 0;
        Bytes compressed;
        if (whole.size() >= 4096U) {
            int size{};
            auto *data = stbi_zlib_compress(
                whole.data(), static_cast<int>(whole.size()), &size, 8);
            if (data && size > 0 &&
                static_cast<std::size_t>(size) < whole.size()) {
                compressed.assign(data, data + size);
                codec = 1;
            }
            std::free(data);
        }
        u32(out, codec);
        u64(out, whole.size());
        raw(out, codec == 1 ? compressed : whole);
    }
    const auto frame = std::span(out).subspan(28);
    const auto size = static_cast<std::uint64_t>(frame.size()),
               sum = hash(frame);
    for (int i = 0; i < 8; ++i) {
        out[12U + static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>(size >> (i * 8));
        out[20U + static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>(sum >> (i * 8));
    }
    return out;
}
Project decode(std::span<const std::uint8_t> all, std::uint32_t &version) {
    if (all.size() < 28 ||
        std::string_view(reinterpret_cast<const char *>(all.data()), 8) !=
            "ANDCCPRJ")
        throw std::runtime_error("not an ANDCC project");
    Reader h{all.subspan(8)};
    version = h.u32();
    if (version < 1 || version > project_format_version)
        throw std::runtime_error("unsupported project version");
    auto size = h.u64(), expected = h.u64();
    if (size != all.size() - 28)
        throw std::runtime_error("project size mismatch");
    auto stored_payload = all.subspan(28);
    if (hash(stored_payload) != expected)
        throw std::runtime_error("project checksum mismatch");
    Bytes expanded_payload;
    std::span<const std::uint8_t> payload = stored_payload;
    if (version >= 8) {
        Reader frame{stored_payload};
        const auto codec = frame.u32();
        const auto expanded_size = frame.u64();
        if (expanded_size == 0 || expanded_size > kMaxProjectPayload ||
            (codec < 2 && expanded_size > kMaxZlibPayload))
            throw std::runtime_error("invalid expanded project size");
        const auto inflate = [](std::span<const std::uint8_t> in,
                                std::span<std::uint8_t> out) {
            const auto decoded = stbi_zlib_decode_buffer(
                reinterpret_cast<char *>(out.data()),
                static_cast<int>(out.size()),
                reinterpret_cast<const char *>(in.data()),
                static_cast<int>(in.size()));
            if (decoded != static_cast<int>(out.size()))
                throw std::runtime_error("invalid compressed project payload");
        };
        if (codec == 3) {
            // zstd chunks of up to 64 MiB, in payload order.
            const auto count = frame.u32();
            if (count == 0 || count > kMaxCollectionEntries)
                throw std::runtime_error("invalid project chunk count");
            std::vector<Bytes> chunks(count);
            std::vector<std::uint64_t> offsets(count + 1, 0);
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto chunk_size = frame.u32();
                if (chunk_size == 0 || chunk_size > kProjectChunk)
                    throw std::runtime_error("invalid project chunk size");
                offsets[i + 1] = offsets[i] + chunk_size;
                chunks[i] =
                    frame.raw(static_cast<std::uint32_t>(kMaxZlibPayload));
            }
            if (frame.p != frame.b.size())
                throw std::runtime_error("trailing project frame data");
            if (offsets[count] != expanded_size)
                throw std::runtime_error("project chunk sizes mismatch");
            expanded_payload.resize(static_cast<std::size_t>(expanded_size));
            for_each_chunk(count, [&](std::size_t i) {
                const auto chunk_size =
                    static_cast<std::size_t>(offsets[i + 1] - offsets[i]);
                const auto got = ZSTD_decompress(
                    expanded_payload.data() + offsets[i], chunk_size,
                    chunks[i].data(), chunks[i].size());
                if (ZSTD_isError(got) || got != chunk_size)
                    throw std::runtime_error(
                        "invalid compressed project payload");
            });
        } else if (codec == 2) {
            const auto count = frame.u32();
            if (count != (expanded_size + kProjectChunk - 1) / kProjectChunk)
                throw std::runtime_error("invalid project chunk count");
            std::vector<Bytes> chunks(count);
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto expect = std::min<std::uint64_t>(
                    kProjectChunk,
                    expanded_size - std::uint64_t{i} * kProjectChunk);
                if (frame.u32() != expect)
                    throw std::runtime_error("invalid project chunk size");
                chunks[i] =
                    frame.raw(static_cast<std::uint32_t>(kMaxZlibPayload));
            }
            if (frame.p != frame.b.size())
                throw std::runtime_error("trailing project frame data");
            expanded_payload.resize(static_cast<std::size_t>(expanded_size));
            for_each_chunk(count, [&](std::size_t i) {
                const auto at = i * kProjectChunk;
                inflate(chunks[i],
                        std::span(expanded_payload)
                            .subspan(at, std::min<std::size_t>(
                                             kProjectChunk,
                                             expanded_payload.size() - at)));
            });
        } else {
            auto stored =
                frame.raw(static_cast<std::uint32_t>(kMaxZlibPayload));
            if (frame.p != frame.b.size())
                throw std::runtime_error("trailing project frame data");
            if (codec == 0) {
                if (stored.size() != expanded_size)
                    throw std::runtime_error("raw project size mismatch");
                expanded_payload = std::move(stored);
            } else if (codec == 1) {
                expanded_payload.resize(
                    static_cast<std::size_t>(expanded_size));
                inflate(stored, expanded_payload);
            } else {
                throw std::runtime_error(
                    "unsupported project compression codec");
            }
        }
        payload = expanded_payload;
    }
    Reader r{payload};
    BlobTable blobs;
    if (version >= 9) {
        const auto count = r.u32();
        if (count > kMaxCollectionEntries)
            throw std::runtime_error("too many project blobs");
        for (std::uint32_t i = 0; i < count; ++i) {
            auto address = r.text();
            // One blob can be the whole preview: up to ~1.1 GB at the vertex
            // and triangle limits, past the 256 MiB default for a field.
            const auto data =
                r.view(std::numeric_limits<std::uint32_t>::max());
            if (!blobs.emplace(std::move(address), data).second)
                throw std::runtime_error("duplicate project blob address");
        }
        // Blobs are not rehashed against their addresses: the checksum over
        // the whole stored payload has passed, so they are the bytes the
        // save wrote, and rehashing gigabytes of paint took seconds a load.
    }
    Project p;
    Transaction transaction;
    if (version >= 11) {
        const auto nm = r.u32();
        if (nm > kMaxCollectionEntries)
            throw std::runtime_error("too many packaged meshes");
        for (std::uint32_t i = 0; i < nm; ++i) {
            // Separate statements: MSVC does not keep a braced
            // constructor call's arguments in order.
            const MeshId id{r.u64()};
            auto name = r.text();
            Mesh m{id, std::move(name)};
            const auto vb = blob_view(r, blobs);
            const auto ib = blob_view(r, blobs);
            if (vb.size() % sizeof(Vertex) != 0 ||
                ib.size() % sizeof(std::uint32_t) != 0)
                throw std::runtime_error("invalid packaged mesh");
            m.vertices.resize(vb.size() / sizeof(Vertex));
            m.indices.resize(ib.size() / sizeof(std::uint32_t));
            if (!vb.empty())
                std::memcpy(m.vertices.data(), vb.data(), vb.size());
            if (!ib.empty())
                std::memcpy(m.indices.data(), ib.data(), ib.size());
            transaction.commands.emplace_back(CreateMesh{std::move(m)});
        }
    }
    for (auto &command : deserialize(r.text()).commands)
        transaction.commands.push_back(std::move(command));
    if (auto e = p.scene.apply(transaction))
        throw std::runtime_error("invalid packaged scene: " + e->message);
    if (version >= 2) {
        auto nd = r.u32();
        if (nd > kMaxCollectionEntries)
            throw std::runtime_error("too many material documents");
        for (std::uint32_t i = 0; i < nd; ++i) {
            MaterialId id{r.u64()};
            PbrMaterialDocument d(r.u32(), r.u32());
            auto nl = r.u32();
            if (nl > kMaxCollectionEntries)
                throw std::runtime_error("too many material layers");
            for (std::uint32_t j = 0; j < nl; ++j) {
                auto stored = r.u64();
                auto name = r.text();
                bool group = r.u32() != 0;
                auto parent_raw = r.u64();
                auto created =
                    group
                        ? d.add_group(std::move(name),
                                      parent_raw
                                          ? std::optional<LayerId>{parent_raw}
                                          : std::nullopt)
                        : d.add_layer(std::move(name),
                                      parent_raw
                                          ? std::optional<LayerId>{parent_raw}
                                          : std::nullopt);
                if (created != stored)
                    throw std::runtime_error("noncanonical layer IDs");
                auto &l = d.layers().back();
                l.blend = static_cast<LayerBlend>(r.u32());
                l.opacity = std::bit_cast<float>(r.u32());
                auto vis = r.u32();
                for (std::size_t k = 0; k < l.visible.size(); ++k)
                    l.visible[k] = (vis & (1U << k)) != 0;
                auto mask = version >= 9 ? blob_ref(r, blobs) : r.raw();
                if (mask.size() != l.mask.size() * sizeof(float))
                    throw std::runtime_error("mask size mismatch");
                if (!mask.empty())
                    std::memcpy(l.mask.data(), mask.data(), mask.size());
                for (std::size_t pi = 0;
                     pi < (version >= 5 ? l.pixels.size() : 7U); ++pi) {
                    auto &x = l.pixels[pi];
                    auto data = version >= 9 ? blob_ref(r, blobs) : r.raw();
                    if (data.size() != x.size() * sizeof(float))
                        throw std::runtime_error("layer size mismatch");
                    if (!data.empty())
                        std::memcpy(x.data(), data.data(), data.size());
                }
            }
            p.material_documents.emplace(id, std::move(d));
        }
        auto nv = r.u32();
        if (nv > kMaxCollectionEntries)
            throw std::runtime_error("too many volumes");
        for (std::uint32_t i = 0; i < nv; ++i) {
            auto name = r.text();
            auto data = version >= 9 ? blob_ref(r, blobs) : r.raw();
            p.volumes.emplace(std::move(name), std::move(data));
        }
        p.journal = version >= 9 ? blob_ref(r, blobs) : r.raw();
    }
    if (version >= 3) {
        auto nsets = r.u32();
        if (nsets > kMaxCollectionEntries)
            throw std::runtime_error("too many painted sets");
        for (std::uint32_t i = 0; i < nsets; ++i) {
            PaintedTextureSet set;
            set.object = r.text();
            set.resolution = r.u32();
            if (set.resolution == 0 || set.resolution > kMaxPaintedDimension)
                throw std::runtime_error("invalid painted texture resolution");
            auto nl = r.u32();
            if (nl > kMaxPaintedLayers)
                throw std::runtime_error("too many painted layers");
            for (std::uint32_t j = 0; j < nl; ++j) {
                PaintedLayer l;
                l.name = r.text();
                l.visible = r.u32() != 0;
                l.opacity = std::bit_cast<float>(r.u32());
                auto blend = r.u32();
                if (blend > static_cast<std::uint32_t>(
                                version >= 21 ? LayerBlend::subtract
                                              : LayerBlend::screen))
                    throw std::runtime_error("unknown layer blend");
                l.blend = static_cast<LayerBlend>(blend);
                for (std::size_t ci = 0;
                     ci < (version >= 5 ? painted_core_channel_count : 6U);
                     ++ci) {
                    auto &ch = l.channels[ci];
                    ch.width = r.u32();
                    ch.height = r.u32();
                    if (ch.width == 0 || ch.height == 0 ||
                        ch.width > kMaxPaintedDimension ||
                        ch.height > kMaxPaintedDimension)
                        throw std::runtime_error(
                            "invalid painted channel dimensions");
                    if (version >= 4)
                        ch.authored = r.u32() != 0;
                    auto data = version >= 9 ? blob_ref(r, blobs) : r.raw();
                    if (data.size() !=
                        static_cast<std::size_t>(ch.width) * ch.height * 4)
                        throw std::runtime_error(
                            "painted channel size mismatch");
                    ch.rgba = std::move(data);
                    if (version >= 23 && r.u32() != 0) {
                        const auto wide = blob_ref(r, blobs);
                        if (wide.size() !=
                            static_cast<std::size_t>(ch.width) * ch.height * 8)
                            throw std::runtime_error(
                                "painted 16-bit channel size mismatch");
                        ch.rgba16.resize(wide.size() / 2);
                        std::memcpy(ch.rgba16.data(), wide.data(),
                                    wide.size());
                    }
                }
                if (version >= 21) {
                    l.mask.width = r.u32();
                    l.mask.height = r.u32();
                    if (l.mask.width > kMaxPaintedDimension ||
                        l.mask.height > kMaxPaintedDimension ||
                        (l.mask.width == 0) != (l.mask.height == 0))
                        throw std::runtime_error("invalid layer mask size");
                    if (l.mask.width != 0) {
                        l.mask.rgba = blob_ref(r, blobs);
                        if (l.mask.rgba.size() !=
                            static_cast<std::size_t>(l.mask.width) *
                                l.mask.height * 4)
                            throw std::runtime_error(
                                "layer mask size mismatch");
                    }
                    l.mask_enabled = r.u32() != 0;
                    l.fill = r.text();
                    l.fill_scale = f32(r);
                    if (!std::isfinite(l.fill_scale) || l.fill_scale <= 0.F)
                        throw std::runtime_error("invalid fill scale");
                }
                if (version >= 22) {
                    l.mask_stack = r.text();
                    l.mask_paint.width = r.u32();
                    l.mask_paint.height = r.u32();
                    if (l.mask_paint.width > kMaxPaintedDimension ||
                        l.mask_paint.height > kMaxPaintedDimension ||
                        (l.mask_paint.width == 0) !=
                            (l.mask_paint.height == 0))
                        throw std::runtime_error("invalid mask paint size");
                    if (l.mask_paint.width != 0) {
                        l.mask_paint.rgba = blob_ref(r, blobs);
                        if (l.mask_paint.rgba.size() !=
                            static_cast<std::size_t>(l.mask_paint.width) *
                                l.mask_paint.height * 4)
                            throw std::runtime_error(
                                "mask paint size mismatch");
                    }
                }
                if (version >= 24) {
                    l.filter = r.text();
                    // Checked here, so every reader after load can trust it.
                    if (!l.filter.empty())
                        try {
                            static_cast<void>(
                                layer_filter_from_json(l.filter));
                        } catch (const std::invalid_argument &error) {
                            throw std::runtime_error(
                                std::string("invalid layer filter: ") +
                                error.what());
                        }
                }
                l.id = version >= 25
                           ? r.u32()
                           : static_cast<std::uint32_t>(set.layers.size());
                for (const auto &other : set.layers)
                    if (other.id == l.id)
                        throw std::runtime_error("duplicate painted layer id");
                if (version >= 26) {
                    const auto projection = r.u32();
                    if (projection > 1)
                        throw std::runtime_error("invalid fill projection");
                    l.fill_projection =
                        static_cast<FillProjection>(projection);
                    l.fill_sharpness = f32(r);
                    if (!(l.fill_sharpness >= kMinTriplanarSharpness &&
                          l.fill_sharpness <= kMaxTriplanarSharpness))
                        throw std::runtime_error("invalid fill sharpness");
                }
                if (version >= 27) {
                    const auto folder = r.u32();
                    if (folder > 1)
                        throw std::runtime_error("invalid layer folder flag");
                    l.folder = folder == 1;
                    l.parent = r.u32();
                }
                set.layers.push_back(std::move(l));
            }
            // A member sits below its folder, and the folder is one.
            for (std::size_t li = 0; li < set.layers.size(); ++li) {
                const auto parent = set.layers[li].parent;
                if (parent == 0)
                    continue;
                const auto holder =
                    std::ranges::find(set.layers, parent, &PaintedLayer::id);
                if (holder == set.layers.end() || !holder->folder ||
                    holder - set.layers.begin() <=
                        static_cast<std::ptrdiff_t>(li))
                    throw std::runtime_error("invalid painted layer folder");
            }
            p.painted.push_back(std::move(set));
        }
    }
    if (version >= 5) {
        auto n = r.u32();
        if (n > kMaxCollectionEntries)
            throw std::runtime_error("too many seam marks");
        for (std::uint32_t i = 0; i < n; ++i) {
            PreviewSeam seam;
            for (auto *point : {&seam.p0, &seam.p1}) {
                point->x = std::bit_cast<float>(r.u32());
                point->y = std::bit_cast<float>(r.u32());
                point->z = std::bit_cast<float>(r.u32());
                if (!std::isfinite(point->x) || !std::isfinite(point->y) ||
                    !std::isfinite(point->z))
                    throw std::runtime_error("invalid seam point");
            }
            p.seams.push_back(seam);
        }
        p.seam_source = r.text();
    }
    if (version >= 6) {
        const auto has_preview = r.u32();
        if (has_preview > 1U)
            throw std::runtime_error("invalid packaged preview flag");
        if (has_preview != 0U) {
            const auto preview = version >= 9 ? blob_view(r, blobs) : r.view();
            p.preview_scene = decode_preview(
                preview, version >= 9 ? &blobs : nullptr, version);
        }
    }
    if (version >= 12 && r.u32() != 0U) {
        ProjectWorld w;
        w.source = r.u32();
        w.hdri = r.text();
        w.strength = f32(r);
        w.rotation = f32(r);
        w.background = r.u32() != 0U;
        if (w.source > 4U || !std::isfinite(w.strength) || w.strength < 0.F ||
            !std::isfinite(w.rotation))
            throw std::runtime_error("invalid packaged world");
        p.world = std::move(w);
    }
    if (version >= 13)
        for (auto &set : p.painted) {
            const auto n = r.u32();
            if (n > kMaxCollectionEntries)
                throw std::runtime_error("too many shared objects");
            for (std::uint32_t i = 0; i < n; ++i)
                set.shared.push_back(r.text());
        }
    if (version >= 16 && r.u32() != 0U) {
        const auto n = r.u32();
        if (n > kMaxCollectionEntries)
            throw std::runtime_error("too many outliner rows");
        std::vector<std::uint64_t> ids(n);
        for (auto &id : ids)
            id = r.u64();
        p.outliner_expanded = std::move(ids);
    }
    if (version >= 18) {
        const auto bound = r.u32();
        if (bound > 1U)
            throw std::runtime_error("invalid painted binding flag");
        p.painted_bound = bound != 0U;
    }
    if (version >= 39)
        for (auto &set : p.painted)
            set.bake_source = r.text();
    if (version >= 41)
        for (auto &set : p.painted)
            for (auto &l : set.layers) {
                const auto on = r.u32();
                if (on >> painted_core_channel_count != 0U)
                    throw std::runtime_error("invalid layer channel flags");
                for (std::size_t c = 0; c < painted_core_channel_count; ++c)
                    l.channel_on[c] = (on & (1U << c)) != 0U;
                for (std::size_t c = 0; c < painted_core_channel_count; ++c) {
                    auto &w = l.influence[c];
                    w = std::bit_cast<float>(r.u32());
                    if (!(w >= 0.F && w <= 1.F))
                        throw std::runtime_error("invalid layer influence");
                }
            }
    if (version >= 42) {
        // Every block is kept, known or not, so a save writes back what a
        // newer build put there.
        const auto count = r.u32();
        if (count > 4096U)
            throw std::runtime_error("invalid extension count");
        for (std::uint32_t i = 0; i < count; ++i) {
            auto key = r.text();
            if (key.empty() || p.extensions.contains(key))
                throw std::runtime_error("invalid extension key");
            p.extensions.emplace(std::move(key), r.raw());
        }
    }
    if (r.p != r.b.size())
        throw std::runtime_error("trailing project data");
    // Every supported source version enters this one consecutive migration
    // ladder. Fields introduced after the source version are already
    // default-constructed; only migrations that require derived data do work.
    switch (version) {
    case 1: // v2 collections default empty
        [[fallthrough]];
    case 2: // v3 painted stacks default empty
        [[fallthrough]];
    case 3: // v4 authored flags default false
        [[fallthrough]];
    case 4:
        // v5 added subsurface. Older six-channel layers inherit dimensions
        // from base color and a transparent, unauthored payload.
        for (auto &set : p.painted)
            for (auto &layer : set.layers) {
                auto &channel = layer.channels[6];
                channel.width = layer.channels[0].width;
                channel.height = layer.channels[0].height;
                channel.rgba.assign(static_cast<std::size_t>(channel.width) *
                                        channel.height * 4U,
                                    0U);
            }
        [[fallthrough]];
    case 5: // v6 preview snapshot defaults absent
        [[fallthrough]];
    case 6: // v7 sibling order defaults to zero
        [[fallthrough]];
    case 7: // v8 changes framing, not the in-memory model
        [[fallthrough]];
    case 8: // v9 changes storage ownership, not the in-memory model
        [[fallthrough]];
    case 9: // v10 camera display size defaults to one unit
        [[fallthrough]];
    case 10: // v11 changes mesh storage, not the in-memory model
        [[fallthrough]];
    case 11: // v12 world settings default absent
        [[fallthrough]];
    case 12: // v13 painted stacks default to one object each
        [[fallthrough]];
    case 13: // v14 chunked compression, no payload change
        [[fallthrough]];
    case 14: // v15 zstd chunks, no payload change
        [[fallthrough]];
    case 15: // v16 outliner state defaults absent
        [[fallthrough]];
    case 16: // v17 subsurface defaults to none, the old global radius
        [[fallthrough]];
    case 17: // v18 painted stacks not recorded as bound: opening binds them
        [[fallthrough]];
    case 18: // v19 rest matrices default to identity, units to none, ortho
             // aspect to square, samplers to glTF's defaults
        [[fallthrough]];
    case 19: // v20 draws carry no face sets or hidden triangles
        [[fallthrough]];
    case 20: // v21 painted layers have no mask and are not fills
        [[fallthrough]];
    case 21: // v22 masks carry no stack: one paint effect covering everything
        [[fallthrough]];
    case 22: // v23 channels carry no 16-bit texels: 8 bits is all there was
        [[fallthrough]];
    case 23: // v24 no layer is a filter layer
        [[fallthrough]];
    case 24: // v25 layers are numbered in stack order, as load assigned them
        [[fallthrough]];
    case 25: // v26 fills are UV-mapped
        [[fallthrough]];
    case 26: // v27 no layer is a folder or in one
        [[fallthrough]];
    case 27: // v28 no triangle was sculpted by hand
        [[fallthrough]];
    case 28: // v29 cameras have depth of field off
        [[fallthrough]];
    case 29: // v30 draws have no emission colour, alpha, coat or sheen
        [[fallthrough]];
    case 30: // v31 no material is named; draws keep their own values
        [[fallthrough]];
    case 31: // v32 lights are points: no radius, angle or area
        [[fallthrough]];
    case 32: // v33 no row is excluded, a holdout, indirect only or tagged
        [[fallthrough]];
    case 33: // v34 no object is linked further; no Empty instances anything
        [[fallthrough]];
    case 34: // v35 objects are visible to every ray type
        [[fallthrough]];
    case 35: // v36 no material has a volume; every one has a surface
        [[fallthrough]];
    case 36: // v37 emission sampling is automatic; apertures are round and
             // no camera follows a focus object
        [[fallthrough]];
    case 37: // v38 every object is smooth shaded
        [[fallthrough]];
    case 38: // v39 paint stacks have no remembered bake source
        [[fallthrough]];
    case 39: // v40 no draw has quads
        [[fallthrough]];
    case 40: // v41 every paint layer uses every channel fully
        [[fallthrough]];
    case 41: // v42 no extension blocks
        [[fallthrough]];
    case 42:
        break;
    default:
        throw std::runtime_error("missing project migration");
    }
    // The subchannels: from their block when it still fits the stacks (an
    // older build may have changed a stack and kept the block as it was),
    // else transparent and unpainted.
    // The Base seeds: a block that no longer fits leaves the stacks without
    // (a refresh then compares against the copy's maps, as before seeds).
    if (const auto found = p.extensions.find(kSeedKey);
        found != p.extensions.end()) {
        try {
            decode_seeds(found->second, blobs, p);
        } catch (const std::exception &) {
            for (auto &set : p.painted)
                set.seed.clear();
        }
        p.extensions.erase(found);
    }
    if (const auto found = p.extensions.find(kSubchannelKey);
        found != p.extensions.end()) {
        try {
            decode_subchannels(found->second, blobs, p);
        } catch (const std::exception &) {
            for (auto &set : p.painted)
                for (auto &layer : set.layers)
                    for (std::size_t c = painted_core_channel_count;
                         c < painted_channel_count; ++c)
                        layer.channels[c] = PaintedChannel{};
        }
        p.extensions.erase(found);
    }
    for (auto &set : p.painted)
        for (auto &layer : set.layers)
            for (std::size_t c = painted_core_channel_count;
                 c < painted_channel_count; ++c)
                if (layer.channels[c].width == 0) {
                    layer.channels[c] = PaintedChannel{};
                    layer.channels[c].width = layer.channels[c].height = 1;
                    layer.channels[c].rgba.assign(4, 0);
                }
    return p;
}
Bytes read(const std::filesystem::path &path) {
    std::ifstream f(path, std::ios::binary);
    if (!f)
        throw std::runtime_error("cannot open project");
    f.seekg(0, std::ios::end);
    auto n = f.tellg();
    if (n < 0 || static_cast<std::uint64_t>(n) > kMaxProjectPayload + 64U)
        throw std::runtime_error("invalid project size");
    f.seekg(0);
    Bytes b(static_cast<std::size_t>(n));
    if (!b.empty() && !f.read(reinterpret_cast<char *>(b.data()), n))
        throw std::runtime_error("cannot read project");
    return b;
}
#ifndef _WIN32
void sync_file(const std::filesystem::path &path) {
    const auto fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0 || ::fsync(fd) != 0) {
        if (fd >= 0)
            ::close(fd);
        throw std::runtime_error("cannot durably write project");
    }
    if (::close(fd) != 0)
        throw std::runtime_error("cannot close project");
}
void sync_directory(const std::filesystem::path &path) {
    const auto fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY);
    if (fd < 0 || ::fsync(fd) != 0) {
        if (fd >= 0)
            ::close(fd);
        throw std::runtime_error("cannot durably install project");
    }
    if (::close(fd) != 0)
        throw std::runtime_error("cannot close project directory");
}
#else
void sync_file(const std::filesystem::path &path) {
    int fd = -1;
    const auto path_string = path.string();
    // Write access, not read. _commit is FlushFileBuffers, which requires a
    // handle opened for writing; POSIX fsync is happy on a read-only
    // descriptor and that is the shape this was written in. Opened read-only
    // it failed every time, so every save threw "cannot durably write project"
    // out of main -- which MSVC reports as exit 3 in Debug and 0xC0000409 in
    // Release, with no message, and is why the Windows test run crashed while
    // Linux passed.
    const auto open_error = ::_sopen_s(&fd, path_string.c_str(),
                                       _O_WRONLY | _O_BINARY, _SH_DENYNO, 0);
    if (open_error != 0)
        fd = -1;
    if (fd < 0 || ::_commit(fd) != 0) {
        if (fd >= 0)
            ::_close(fd);
        throw std::runtime_error("cannot durably write project");
    }
    if (::_close(fd) != 0)
        throw std::runtime_error("cannot close project");
}
#endif
} // namespace
std::string content_address(std::span<const std::uint8_t> bytes) noexcept {
    std::uint64_t value = hash(bytes);
    static constexpr char digits[] = "0123456789abcdef";
    std::string result = "fnv64:";
    result.resize(result.size() + 16U, '0');
    for (int i = 15; i >= 0; --i) {
        result[7U + static_cast<std::size_t>(i)] = digits[value & 0xFU];
        value >>= 4U;
    }
    return result;
}
void save_project_atomic(const std::filesystem::path &path, const Project &p) {
    if (path.empty())
        throw std::invalid_argument("empty project path");
    const auto data = encode(p);
    const auto parent = path.parent_path().empty() ? std::filesystem::path(".")
                                                   : path.parent_path();
    std::filesystem::create_directories(parent);
    auto temp = path;
    temp += ".tmp";
    auto backup = path;
    backup += ".bak";
    try {
        {
            std::ofstream f(temp, std::ios::binary | std::ios::trunc);
            if (!f ||
                !f.write(reinterpret_cast<const char *>(data.data()),
                         static_cast<std::streamsize>(data.size())) ||
                !f.flush())
                throw std::runtime_error("cannot write project");
        }
        // The bytes must reach stable storage before the name is made visible.
        sync_file(temp);
        std::error_code ec;
        // The previous version becomes the backup by rename, not by copying
        // hundreds of megabytes. Should the install below fail after it, the
        // project name is briefly absent, and load_project falls back to the
        // backup, which is the last good save.
        if (std::filesystem::exists(path)) {
            // Only a project file is set aside: renaming would carry off a
            // directory, or whatever else sits at the name, as happily.
            if (!std::filesystem::is_regular_file(path))
                throw std::runtime_error(
                    "cannot install project over a non-file");
#ifdef _WIN32
            if (!::MoveFileExW(path.c_str(), backup.c_str(),
                               MOVEFILE_REPLACE_EXISTING |
                                   MOVEFILE_WRITE_THROUGH))
                throw std::runtime_error("cannot create project backup");
#else
            std::filesystem::rename(path, backup, ec);
            if (ec)
                throw std::runtime_error("cannot create project backup");
#endif
        }
#ifdef _WIN32
        // MoveFileEx provides replace-and-flush semantics on Windows. Keep the
        // standard rename fallback for unusual filesystems where it is
        // unavailable.
        if (!::MoveFileExW(temp.c_str(), path.c_str(),
                           MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("cannot atomically install project");
#else
        std::filesystem::rename(temp, path, ec);
        if (ec)
            throw std::runtime_error("cannot atomically install project");
        sync_directory(parent);
#endif
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temp, ignored);
        throw;
    }
}
ProjectLoadResult load_project(const std::filesystem::path &path) {
    const auto load = [&](const std::filesystem::path &source, bool backup) {
        std::uint32_t version{};
        auto project = decode(read(source), version);
        return ProjectLoadResult{std::move(project), backup, version};
    };
    try {
        return load(path, false);
    } catch (const std::exception &primary) {
        auto backup = path;
        backup += ".bak";
        try {
            return load(backup, true);
        } catch (const std::exception &) {
            throw std::runtime_error(
                std::string("project and backup unavailable/corrupt: ") +
                primary.what());
        }
    }
}

// --- painted texture export -------------------------------------------------
namespace {
// The composite works in premultiplied 0..1 floats and lands back in 8 bits,
// so a layer's contribution is the same number the GPU pass computes.
struct Rgba {
    float r{}, g{}, b{}, a{};
};
constexpr float kByte = 1.F / 255.F;
[[nodiscard]] std::uint8_t to_byte(float v) {
    // lround's result without its call, which dominated compositing: for a
    // float x in [0, 255], x + 0.5 is exact in double, so truncating it rounds
    // half away from zero exactly as lround(x) does.
    const float x = std::clamp(v, 0.F, 1.F) * 255.F;
    return static_cast<std::uint8_t>(
        static_cast<int>(static_cast<double>(x) + 0.5));
}
// One texel of `src` over `dst` in the blend mode, exactly as the GPU
// composite computes it.
float to_unit16(float v) {
    return static_cast<float>(static_cast<int>(
               static_cast<double>(std::clamp(v, 0.F, 1.F)) * 65535.0 + 0.5)) /
           65535.F;
}
void blend_over(Rgba &dst, const Rgba &src, LayerBlend mode,
                bool wide = false) {
    const auto out = blend_premultiplied({dst.r, dst.g, dst.b, dst.a},
                                         {src.r, src.g, src.b, src.a}, mode);
    dst = {out.r, out.g, out.b, out.a};
    // The GPU composite target is RGBA8 (RGBA16 for the wide channels).
    // Quantize after every layer so later blend modes observe the same
    // rounded values as the viewport.
    if (wide) {
        dst = {to_unit16(dst.r), to_unit16(dst.g), to_unit16(dst.b),
               to_unit16(dst.a)};
        return;
    }
    dst.r = static_cast<float>(to_byte(dst.r)) * kByte;
    dst.g = static_cast<float>(to_byte(dst.g)) * kByte;
    dst.b = static_cast<float>(to_byte(dst.b)) * kByte;
    dst.a = static_cast<float>(to_byte(dst.a)) * kByte;
}
// Whitespace and path separators out, everything else through: the name is a
// user's object name and it has to survive into a file name recognisably.
[[nodiscard]] std::string file_safe(std::string_view name) {
    std::string out;
    out.reserve(name.size());
    for (const char c : name) {
        const auto u = static_cast<unsigned char>(c);
        const bool keep = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') ||
                          (u >= '0' && u <= '9') || c == '-' || c == '.';
        out.push_back(keep ? c : '_');
    }
    // A leading dot would hide the file; an empty name would collapse the
    // stem.
    while (!out.empty() && out.front() == '.')
        out.front() = '_';
    return out.empty() ? std::string("object") : out;
}
} // namespace

PaintedChannel composite_painted_channel(const PaintedTextureSet &set,
                                         std::size_t channel) {
    PaintedChannel out;
    if (channel >= painted_channel_count)
        throw std::out_of_range("painted channel index");
    // The stack's size is its largest channel; a 1x1 channel is a constant
    // spread over it, and any other size that disagrees is skipped rather
    // than read out of bounds.
    for (const auto &layer : set.layers) {
        const auto &source = layer.channels[channel];
        if (source.width * source.height > out.width * out.height) {
            out.width = source.width;
            out.height = source.height;
        }
    }
    if (out.width == 0 || out.height == 0)
        return out;
    const auto texels = static_cast<std::size_t>(out.width) * out.height;
    struct Source {
        const PaintedChannel *channel;
        bool constant;
        float alpha;
        LayerBlend blend;
        // Red of a mask the stack's size, or null.
        const PaintedChannel *mask;
        // A filter layer's filter, or null; `channel` is then unused.
        const LayerFilter *filter;
    };
    // Parsed once, and kept where `sources` can point at them.
    std::vector<LayerFilter> filters;
    filters.reserve(set.layers.size());
    std::vector<Source> sources;
    for (std::size_t index = 0; index < set.layers.size(); ++index) {
        const auto &layer = set.layers[index];
        const float opacity =
            std::clamp(folder_opacity(std::span(set.layers), index), 0.F,
                       1.F) *
            layer.channel_weight(channel);
        if (layer.folder || !(opacity > 0.F))
            continue;
        const bool masked = layer.mask_enabled &&
                            layer.mask.width == out.width &&
                            layer.mask.height == out.height &&
                            layer.mask.rgba.size() >= texels * 4;
        if (!layer.filter.empty()) {
            // A filter changes only the channels it is set on.
            if (!layer.channels[channel].authored)
                continue;
            try {
                filters.push_back(layer_filter_from_json(layer.filter));
            } catch (const std::invalid_argument &) {
                continue; // load rejects these; a hand-built set may not
            }
            sources.push_back({&layer.channels[channel], true, opacity,
                               layer.blend, masked ? &layer.mask : nullptr,
                               &filters.back()});
            continue;
        }
        const auto &source = layer.channels[channel];
        const bool constant = source.width == 1 && source.height == 1;
        if (!constant &&
            (source.width != out.width || source.height != out.height))
            continue;
        if (source.rgba.size() < (constant ? 4 : texels * 4))
            continue;
        sources.push_back({&source, constant, opacity, layer.blend,
                           masked ? &layer.mask : nullptr, nullptr});
    }
    out.rgba.resize(texels * 4);
    // Deep when any source is: the result then carries 16 bits too, and
    // every source is read at its own depth.
    const bool wide = std::ranges::any_of(sources, [&](const Source &src) {
        return src.filter == nullptr &&
               src.channel->rgba16.size() >= (src.constant ? 4U : texels * 4U);
    });
    if (wide)
        out.rgba16.resize(texels * 4);
    // Into the target's depth, as blend_over does, so the layers above see
    // what the GPU pass would have left.
    const auto quantize = [&](float v) {
        return wide ? to_unit16(v) : static_cast<float>(to_byte(v)) * kByte;
    };
    const auto coverage_at = [](const Source &s, std::size_t i) {
        return s.mask == nullptr
                   ? s.alpha
                   : s.alpha *
                         (static_cast<float>(s.mask->rgba[i * 4]) * kByte);
    };
    // One layer over texels [begin, end); accum[0] is texel `begin`.
    const auto apply = [&](const Source &s, Rgba *accum, std::size_t begin,
                           std::size_t end) {
        if (s.filter != nullptr) {
            for (std::size_t i = begin; i < end; ++i) {
                auto &c = accum[i - begin];
                const auto f = filter_over({c.r, c.g, c.b, c.a}, *s.filter,
                                           coverage_at(s, i));
                c = {quantize(f.r), quantize(f.g), quantize(f.b),
                     quantize(f.a)};
            }
            return;
        }
        const auto &rgba = s.channel->rgba;
        const bool deep =
            s.channel->rgba16.size() >= (s.constant ? 4U : texels * 4U);
        const auto &rgba16 = s.channel->rgba16;
        for (std::size_t i = begin; i < end; ++i) {
            const std::size_t at = s.constant ? 0 : i * 4;
            const float alpha = coverage_at(s, i);
            const auto unit = [&](std::size_t k) {
                return deep ? static_cast<float>(rgba16[at + k]) / 65535.F
                            : static_cast<float>(rgba[at + k]) * kByte;
            };
            const Rgba src{unit(0) * alpha, unit(1) * alpha, unit(2) * alpha,
                           unit(3) * alpha};
            blend_over(accum[i - begin], src, s.blend, wide);
        }
    };
    const auto emit = [&](const Rgba *accum, std::size_t begin,
                          std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) {
            // Straight alpha on the way out: a PNG is read as straight
            // everywhere, and an unpainted (fully transparent) texel has no
            // colour to recover.
            const auto &c = accum[i - begin];
            const float a = std::clamp(c.a, 0.F, 1.F);
            const float inv = a > 0.F ? 1.F / a : 0.F;
            out.rgba[i * 4 + 0] = to_byte(c.r * inv);
            out.rgba[i * 4 + 1] = to_byte(c.g * inv);
            out.rgba[i * 4 + 2] = to_byte(c.b * inv);
            out.rgba[i * 4 + 3] = to_byte(a);
            if (wide) {
                const auto word = [](float v) {
                    return static_cast<std::uint16_t>(static_cast<int>(
                        static_cast<double>(std::clamp(v, 0.F, 1.F)) *
                            65535.0 +
                        0.5));
                };
                out.rgba16[i * 4 + 0] = word(c.r * inv);
                out.rgba16[i * 4 + 1] = word(c.g * inv);
                out.rgba16[i * 4 + 2] = word(c.b * inv);
                out.rgba16[i * 4 + 3] = word(a);
            }
        }
    };
    // In pieces a core's cache holds, on every core: a 4K stack is 16M
    // texels a channel, and one thread over one full-size float target took
    // seconds each, which opening a painted project paid on every channel.
    constexpr std::size_t kPiece = 1U << 16U;
    const auto pieces = (texels + kPiece - 1) / kPiece;
    const bool spatial = std::ranges::any_of(sources, [](const Source &src) {
        return src.filter != nullptr &&
               layer_filter_is_spatial(src.filter->kind);
    });
    if (!spatial) {
        for_each_chunk(pieces, [&](std::size_t piece) {
            const std::size_t begin = piece * kPiece,
                              end = std::min(texels, begin + kPiece);
            // The composite starts transparent.
            std::vector<Rgba> accum(end - begin);
            for (const auto &s : sources)
                apply(s, accum.data(), begin, end);
            emit(accum.data(), begin, end);
        });
        return out;
    }
    // A blur or sharpen needs the whole image below it, so this stack is
    // composited a layer at a time over one full-size target -- the order
    // the GPU composite works in -- with the per-texel layers still in
    // pieces across cores.
    std::vector<Rgba> accum(texels);
    for (const auto &s : sources) {
        if (s.filter == nullptr || !layer_filter_is_spatial(s.filter->kind)) {
            for_each_chunk(pieces, [&](std::size_t piece) {
                const std::size_t begin = piece * kPiece,
                                  end = std::min(texels, begin + kPiece);
                apply(s, accum.data() + begin, begin, end);
            });
            continue;
        }
        std::vector<PremultipliedRgba> below(texels);
        for (std::size_t i = 0; i < texels; ++i)
            below[i] = {accum[i].r, accum[i].g, accum[i].b, accum[i].a};
        const auto blurred =
            blur_premultiplied(below, out.width, out.height,
                               filter_radius_texels(*s.filter, out.width));
        for_each_chunk(pieces, [&](std::size_t piece) {
            const std::size_t begin = piece * kPiece,
                              end = std::min(texels, begin + kPiece);
            for (std::size_t i = begin; i < end; ++i) {
                const auto to =
                    apply_spatial_filter(below[i], blurred[i], *s.filter);
                const float k = std::clamp(coverage_at(s, i), 0.F, 1.F);
                const auto &b = below[i];
                accum[i] = {quantize(b.r + (to.r - b.r) * k),
                            quantize(b.g + (to.g - b.g) * k),
                            quantize(b.b + (to.b - b.b) * k), quantize(b.a)};
            }
        });
    }
    for_each_chunk(pieces, [&](std::size_t piece) {
        const std::size_t begin = piece * kPiece,
                          end = std::min(texels, begin + kPiece);
        emit(accum.data() + begin, begin, end);
    });
    return out;
}

bool painted_channel_is_flat(const PaintedChannel &channel) {
    const auto texels =
        static_cast<std::size_t>(channel.width) * channel.height;
    if (texels == 0 || channel.rgba.size() < texels * 4)
        return true;
    const auto *first = channel.rgba.data();
    for (std::size_t i = 1; i < texels; ++i)
        if (std::memcmp(first, channel.rgba.data() + i * 4, 4) != 0)
            return false;
    return true;
}

std::vector<std::uint8_t>
encode_png_rgba8(std::uint32_t width, std::uint32_t height,
                 std::span<const std::uint8_t> rgba) {
    const auto texels = static_cast<std::size_t>(width) * height;
    if (width == 0 || height == 0 || rgba.size() < texels * 4)
        throw std::invalid_argument("image smaller than its declared size");
    if (width > 65535U || height > 65535U)
        throw std::length_error("image too large to encode");
    std::vector<std::uint8_t> out;
    const auto sink = [](void *context, void *data, int size) {
        auto *bytes = static_cast<std::vector<std::uint8_t> *>(context);
        const auto *first = static_cast<const std::uint8_t *>(data);
        bytes->insert(bytes->end(), first,
                      first + static_cast<std::size_t>(size));
    };
    if (stbi_write_png_to_func(sink, &out, static_cast<int>(width),
                               static_cast<int>(height), 4, rgba.data(),
                               static_cast<int>(width) * 4) == 0 ||
        out.empty())
        throw std::runtime_error("cannot encode PNG");
    return out;
}

std::vector<std::uint8_t> decode_png_rgba8(std::span<const std::uint8_t> png,
                                           std::uint32_t &width,
                                           std::uint32_t &height) {
    int w{}, h{}, components{};
    if (png.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        throw std::length_error("image too large to decode");
    std::uint8_t *decoded = stbi_load_from_memory(
        png.data(), static_cast<int>(png.size()), &w, &h, &components, 4);
    if (decoded == nullptr)
        throw std::runtime_error("cannot decode image");
    if (w <= 0 || h <= 0) {
        stbi_image_free(decoded);
        throw std::runtime_error("empty image");
    }
    width = static_cast<std::uint32_t>(w);
    height = static_cast<std::uint32_t>(h);
    const auto bytes = static_cast<std::size_t>(width) * height * 4;
    std::vector<std::uint8_t> out(decoded, decoded + bytes);
    stbi_image_free(decoded);
    return out;
}

namespace {
std::uint32_t png_crc(const std::uint8_t *data, std::size_t size,
                      std::uint32_t crc = 0xFFFFFFFFU) {
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int k = 0; k < 8; ++k)
            crc = (crc >> 1U) ^ (0xEDB88320U & (0U - (crc & 1U)));
    }
    return crc;
}
void png_chunk(std::vector<std::uint8_t> &out, const char *type,
               std::span<const std::uint8_t> data) {
    const auto size = static_cast<std::uint32_t>(data.size());
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push_back(static_cast<std::uint8_t>(size >> shift));
    const auto start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    const auto crc =
        png_crc(out.data() + start, out.size() - start) ^ 0xFFFFFFFFU;
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push_back(static_cast<std::uint8_t>(crc >> shift));
}
} // namespace

std::vector<std::uint8_t>
encode_png_rgba16(std::uint32_t width, std::uint32_t height,
                  std::span<const std::uint16_t> rgba) {
    const auto texels = static_cast<std::size_t>(width) * height;
    if (width == 0 || height == 0 || rgba.size() < texels * 4)
        throw std::invalid_argument("image smaller than its declared size");
    if (width > 65535U || height > 65535U)
        throw std::length_error("image too large to encode");
    // Filter type 0 per row, samples big-endian.
    const std::size_t row = static_cast<std::size_t>(width) * 8;
    if ((row + 1) * height >
        static_cast<std::size_t>(std::numeric_limits<int>::max()))
        throw std::length_error("image too large to encode");
    std::vector<std::uint8_t> raw((row + 1) * height);
    for (std::uint32_t y = 0; y < height; ++y) {
        auto *line = raw.data() + static_cast<std::size_t>(y) * (row + 1);
        line[0] = 0;
        for (std::size_t k = 0; k < static_cast<std::size_t>(width) * 4; ++k) {
            const auto v = rgba[static_cast<std::size_t>(y) * width * 4 + k];
            line[1 + k * 2] = static_cast<std::uint8_t>(v >> 8U);
            line[2 + k * 2] = static_cast<std::uint8_t>(v & 0xFFU);
        }
    }
    int packed_size = 0;
    unsigned char *packed = stbi_zlib_compress(
        raw.data(), static_cast<int>(raw.size()), &packed_size, 6);
    if (packed == nullptr)
        throw std::runtime_error("cannot compress PNG");
    std::vector<std::uint8_t> out{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::array<std::uint8_t, 13> header{};
    for (int k = 0; k < 4; ++k) {
        header[static_cast<std::size_t>(k)] =
            static_cast<std::uint8_t>(width >> (24 - 8 * k));
        header[static_cast<std::size_t>(4 + k)] =
            static_cast<std::uint8_t>(height >> (24 - 8 * k));
    }
    header[8] = 16; // bit depth
    header[9] = 6;  // RGBA
    png_chunk(out, "IHDR", header);
    png_chunk(out, "IDAT", {packed, static_cast<std::size_t>(packed_size)});
    std::free(packed);
    png_chunk(out, "IEND", {});
    return out;
}

std::vector<std::uint16_t> decode_png_rgba16(std::span<const std::uint8_t> png,
                                             std::uint32_t &width,
                                             std::uint32_t &height) {
    if (png.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        throw std::length_error("image too large to decode");
    int w{}, h{}, components{};
    auto *pixels = stbi_load_16_from_memory(
        png.data(), static_cast<int>(png.size()), &w, &h, &components, 4);
    if (pixels == nullptr)
        throw std::runtime_error("cannot decode image");
    if (w <= 0 || h <= 0) {
        stbi_image_free(pixels);
        throw std::runtime_error("empty image");
    }
    width = static_cast<std::uint32_t>(w);
    height = static_cast<std::uint32_t>(h);
    std::vector<std::uint16_t> out(
        pixels, pixels + static_cast<std::size_t>(w) *
                             static_cast<std::size_t>(h) * 4);
    stbi_image_free(pixels);
    return out;
}

SculptAlpha load_sculpt_alpha(std::span<const std::uint8_t> image,
                              float rotation, float scale,
                              bool follow_stroke) {
    std::uint32_t width{}, height{};
    auto rgba = decode_png_rgba8(image, width, height);
    const auto stride = static_cast<std::size_t>(width) * 4U;
    for (std::uint32_t y = 0; y < height / 2U; ++y) {
        auto *top = rgba.data() + static_cast<std::size_t>(y) * stride;
        auto *bottom =
            rgba.data() + static_cast<std::size_t>(height - 1U - y) * stride;
        for (std::size_t i = 0; i < stride; ++i)
            std::swap(top[i], bottom[i]);
    }
    return sculpt_alpha_from_rgba8(width, height, rgba, rotation, scale,
                                   follow_stroke);
}

SculptAlpha load_sculpt_alpha(const std::filesystem::path &path,
                              float rotation, float scale,
                              bool follow_stroke) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("cannot open alpha image");
    in.seekg(0, std::ios::end);
    const auto size = static_cast<std::size_t>(in.tellg());
    in.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> bytes(size);
    if (size && !in.read(reinterpret_cast<char *>(bytes.data()),
                         static_cast<std::streamsize>(size)))
        throw std::runtime_error("cannot read alpha image");
    return load_sculpt_alpha(bytes, rotation, scale, follow_stroke);
}

SculptStencil load_sculpt_stencil(std::span<const std::uint8_t> image) {
    auto alpha = load_sculpt_alpha(image);
    return sculpt_stencil_from_luma(alpha.width, alpha.height,
                                    std::move(alpha.luma));
}

SculptStencil load_sculpt_stencil(const std::filesystem::path &path) {
    auto alpha = load_sculpt_alpha(path);
    return sculpt_stencil_from_luma(alpha.width, alpha.height,
                                    std::move(alpha.luma));
}

std::vector<ExportedTexture>
export_painted_textures(const std::filesystem::path &directory,
                        const std::string &stem,
                        const PaintedTextureSet &set) {
    std::vector<ExportedTexture> written;
    const auto prefix = file_safe(stem.empty() ? "formwright" : stem) + "_" +
                        file_safe(set.object);
    for (std::size_t c = 0; c < painted_channel_count; ++c) {
        const auto flat = composite_painted_channel(set, c);
        bool authored = false;
        for (const auto &layer : set.layers)
            authored = authored || layer.channels[c].authored;
        // Preserve the legacy inference for projects written before authored
        // flags existed, while allowing a deliberately solid map to export in
        // new data.
        if (!authored && painted_channel_is_flat(flat))
            continue;
        ExportedTexture out;
        out.channel = painted_channel_names[c];
        // Paint targets are GL textures: row 0 is the bottom of the atlas. A
        // PNG's first row is its top, and every importer -- gltf_io and obj_io
        // here included, which flip on the way in for exactly this reason --
        // reads it that way. Flipping here is what makes the exported file
        // line up with the same UVs the model carries.
        if (!flat.rgba16.empty() && c == 4) {
            // Height leaves at the depth it was painted: 8 bits band.
            std::vector<std::uint16_t> top_down(flat.rgba16.size());
            const auto stride = static_cast<std::size_t>(flat.width) * 4U;
            for (std::uint32_t y = 0; y < flat.height; ++y)
                std::copy_n(
                    flat.rgba16.data() +
                        static_cast<std::size_t>(flat.height - 1U - y) *
                            stride,
                    stride,
                    top_down.data() + static_cast<std::size_t>(y) * stride);
            out.png = encode_png_rgba16(flat.width, flat.height, top_down);
        } else {
            std::vector<std::uint8_t> top_down(flat.rgba.size());
            const auto stride = static_cast<std::size_t>(flat.width) * 4U;
            for (std::uint32_t y = 0; y < flat.height; ++y)
                std::memcpy(
                    top_down.data() + static_cast<std::size_t>(y) * stride,
                    flat.rgba.data() +
                        static_cast<std::size_t>(flat.height - 1U - y) *
                            stride,
                    stride);
            out.png = encode_png_rgba8(flat.width, flat.height, top_down);
        }
        out.path =
            directory.empty()
                ? std::filesystem::path(prefix + "_" + out.channel + ".png")
                : directory / (prefix + "_" + out.channel + ".png");
        if (!out.path.parent_path().empty())
            std::filesystem::create_directories(out.path.parent_path());
        std::ofstream file(out.path, std::ios::binary | std::ios::trunc);
        if (!file ||
            !file.write(reinterpret_cast<const char *>(out.png.data()),
                        static_cast<std::streamsize>(out.png.size())) ||
            !file.flush())
            throw std::runtime_error("cannot write " + out.path.string());
        written.push_back(std::move(out));
    }
    return written;
}
} // namespace dcc
