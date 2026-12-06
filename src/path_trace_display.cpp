// From film to display: the edge-aware denoiser, exposure, tone mapping and
// compositing over the background.

#include "dcc/color_management.hpp"
#include "path_trace_internal.hpp"

#include "parallel_for.hpp"
#include <algorithm>
#include <limits>

namespace dcc {
namespace {

using namespace trace;

constexpr int kAtrousIterations = 5;
constexpr std::array<float, 5> kAtrousKernel{1.F / 16.F, 1.F / 4.F, 3.F / 8.F,
                                             1.F / 4.F, 1.F / 16.F};
// Normals must agree closely for two pixels to share light.
constexpr float kNormalPower = 64.F;
// Relative distance change tolerated per unit of filter step.
constexpr float kDepthTolerance = 0.03F;
// SVGF's luminance tolerance, in standard deviations of the pixel mean.
constexpr float kLuminanceSigma = 4.F;
// Albedo floor for demodulation; below it the division only amplifies noise.
constexpr float kAlbedoFloor = 0.02F;

float srgb_encode(float linear) {
    return std::pow(std::clamp(linear, 0.F, 1.F), 1.F / 2.2F);
}

// Narkowicz 2015, pre-exposed by 0.6 so mid grey lands near where the
// standard view puts it.
float aces(float x) {
    const float v = std::max(x, 0.F) * 0.6F;
    return std::clamp((v * (2.51F * v + 0.03F)) /
                          (v * (2.43F * v + 0.59F) + 0.14F),
                      0.F, 1.F);
}

// Minimal AgX (Sobotka's transform, Wrensch's polynomial fit of the default
// look). The inset and outset matrices are column-major.
Vec3 agx(Vec3 c) {
    constexpr float kMinEv = -12.47393F;
    constexpr float kMaxEv = 4.026069F;
    const Vec3 inset = Vec3{0.842479062F, 0.0423282423F, 0.0423756549F} * c.x +
                       Vec3{0.0784336F, 0.878468636F, 0.0784336F} * c.y +
                       Vec3{0.0792237451F, 0.0791661275F, 0.879142974F} * c.z;
    const auto curve = [&](float v) {
        const float l =
            std::clamp(std::log2(std::max(v, 1e-10F)), kMinEv, kMaxEv);
        const float x = (l - kMinEv) / (kMaxEv - kMinEv);
        const float x2 = x * x;
        const float x4 = x2 * x2;
        return 15.5F * x4 * x2 - 40.14F * x4 * x + 31.96F * x4 -
               6.868F * x2 * x + 0.4298F * x2 + 0.1191F * x - 0.00232F;
    };
    const Vec3 look{curve(inset.x), curve(inset.y), curve(inset.z)};
    const Vec3 out =
        Vec3{1.19687900512F, -0.0528968517F, -0.0529716355F} * look.x +
        Vec3{-0.0980208811F, 1.15190312990F, -0.0980434501F} * look.y +
        Vec3{-0.0990297441F, -0.0989611768F, 1.15107367264F} * look.z;
    return {std::clamp(out.x, 0.F, 1.F), std::clamp(out.y, 0.F, 1.F),
            std::clamp(out.z, 0.F, 1.F)};
}

std::uint8_t to_byte(float display) {
    return static_cast<std::uint8_t>(
        std::lround(std::clamp(display, 0.F, 1.F) * 255.F));
}

struct Guide {
    std::uint32_t width{}, height{};
    std::vector<Vec3> illumination; // colour divided by albedo
    std::vector<float> variance;    // of the illumination's mean
    std::vector<Vec3> albedo;
    std::vector<Vec3> normal; // zero where nothing solid was hit
    std::vector<float> depth;
    std::vector<float> coverage;
};

void prepare_pixel(const TraceFilm &film, std::size_t i, Guide &g) {
    const float inv =
        1.F / static_cast<float>(std::max(trace_pixel_samples(film, i), 1U));
    const float *c = &film.rgba[i * 4];
    const float *f = &film.features[i * kTraceFeatureCount];
    const Vec3 color = Vec3{c[0], c[1], c[2]} * inv;
    const float cover = c[3] * inv;
    const Vec3 albedo = max3(Vec3{f[0], f[1], f[2]} * inv,
                             Vec3{kAlbedoFloor, kAlbedoFloor, kAlbedoFloor});
    const Vec3 n = Vec3{f[3], f[4], f[5]} * inv;
    const float lum = luminance(color);
    const float variance = std::max(f[7] * inv - lum * lum, 0.F) * inv;
    const float albedo_lum = std::max(luminance(albedo), kAlbedoFloor);
    g.illumination[i] = {color.x / albedo.x, color.y / albedo.y,
                         color.z / albedo.z};
    g.variance[i] = variance / (albedo_lum * albedo_lum);
    g.albedo[i] = albedo;
    // A partly covered or averaged-away normal marks an edge the filter must
    // not cross, so those pixels are left as they are.
    g.normal[i] = length(n) > 0.9F && cover > 0.999F ? normalize(n) : Vec3{};
    g.depth[i] = cover > 0.F ? f[6] * inv / cover : 0.F;
    g.coverage[i] = cover;
}

// Below this many samples the per-pixel variance is itself too noisy, so the
// spread of luminance among similar neighbours stands in for it (SVGF's
// spatial estimate), fading out as samples accumulate.
constexpr float kSpatialSamples = 16.F;

bool solid(const Guide &g, std::size_t i) {
    return g.normal[i].x != 0.F || g.normal[i].y != 0.F ||
           g.normal[i].z != 0.F;
}

float spatial_variance(const Guide &g, int x, int y) {
    const auto w = static_cast<int>(g.width), h = static_cast<int>(g.height);
    const auto p = static_cast<std::size_t>(y * w + x);
    float sum = 0.F, sum_sq = 0.F, count = 0.F;
    for (int dy = -2; dy <= 2; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
            const int qx = x + dx, qy = y + dy;
            if (qx < 0 || qy < 0 || qx >= w || qy >= h)
                continue;
            const auto q = static_cast<std::size_t>(qy * w + qx);
            if (!solid(g, q) || dot(g.normal[p], g.normal[q]) < 0.9F)
                continue;
            const float l = luminance(g.illumination[q]);
            sum += l;
            sum_sq += l * l;
            count += 1.F;
        }
    }
    if (count < 2.F)
        return 0.F;
    const float mean = sum / count;
    return std::max(sum_sq / count - mean * mean, 0.F);
}

void estimate_variance(Guide &g, std::uint32_t samples) {
    const float temporal =
        std::min(static_cast<float>(samples) / kSpatialSamples, 1.F);
    if (temporal >= 1.F)
        return;
    std::vector<float> blended(g.variance.size());
    const auto w = static_cast<int>(g.width);
    detail::parallel_for(g.height, 4, [&](std::size_t lo, std::size_t hi) {
        for (auto y = lo; y < hi; ++y)
            for (int x = 0; x < w; ++x) {
                const auto i = y * g.width + static_cast<std::size_t>(x);
                const float spatial =
                    solid(g, i) ? spatial_variance(g, x, static_cast<int>(y))
                                : 0.F;
                blended[i] =
                    temporal * g.variance[i] + (1.F - temporal) * spatial;
            }
    });
    g.variance = std::move(blended);
}

Guide prepare(const TraceFilm &film) {
    Guide g;
    g.width = film.width;
    g.height = film.height;
    const auto pixels = static_cast<std::size_t>(film.width) * film.height;
    g.illumination.resize(pixels);
    g.variance.resize(pixels);
    g.albedo.resize(pixels);
    g.normal.resize(pixels);
    g.depth.resize(pixels);
    g.coverage.resize(pixels);
    for (std::size_t i = 0; i < pixels; ++i)
        prepare_pixel(film, i, g);
    estimate_variance(g, film.samples);
    return g;
}

struct Pass {
    const Guide &guide;
    const std::vector<Vec3> &in;
    const std::vector<float> &in_variance;
    std::vector<Vec3> &out;
    std::vector<float> &out_variance;
    int step;
    float strength;
};

float tap_weight(const Pass &pass, std::size_t p, std::size_t q, float sigma) {
    const Guide &g = pass.guide;
    if (g.normal[q].x == 0.F && g.normal[q].y == 0.F && g.normal[q].z == 0.F)
        return 0.F;
    const float wn =
        std::pow(std::max(dot(g.normal[p], g.normal[q]), 0.F), kNormalPower);
    const float dz = std::abs(g.depth[p] - g.depth[q]);
    const float wz = std::exp(
        -dz / (kDepthTolerance * g.depth[p] * static_cast<float>(pass.step) +
               1e-6F));
    const float dl = std::abs(luminance(pass.in[p]) - luminance(pass.in[q]));
    return wn * wz * std::exp(-dl / sigma);
}

void filter_pixel(const Pass &pass, int x, int y) {
    const Guide &g = pass.guide;
    const auto w = static_cast<int>(g.width), h = static_cast<int>(g.height);
    const auto p = static_cast<std::size_t>(y * w + x);
    const Vec3 &np = g.normal[p];
    if (np.x == 0.F && np.y == 0.F && np.z == 0.F) {
        pass.out[p] = pass.in[p];
        pass.out_variance[p] = pass.in_variance[p];
        return;
    }
    const float sigma =
        pass.strength * kLuminanceSigma * std::sqrt(pass.in_variance[p]) +
        1e-6F;
    Vec3 sum{};
    float weight_sum = 0.F, variance_sum = 0.F;
    for (int dy = -2; dy <= 2; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
            const int qx = x + dx * pass.step, qy = y + dy * pass.step;
            if (qx < 0 || qy < 0 || qx >= w || qy >= h)
                continue;
            const auto q = static_cast<std::size_t>(qy * w + qx);
            const float wt = kAtrousKernel[static_cast<std::size_t>(dx + 2)] *
                             kAtrousKernel[static_cast<std::size_t>(dy + 2)] *
                             (q == p ? 1.F : tap_weight(pass, p, q, sigma));
            sum += pass.in[q] * wt;
            weight_sum += wt;
            variance_sum += wt * wt * pass.in_variance[q];
        }
    }
    pass.out[p] = sum * (1.F / weight_sum);
    pass.out_variance[p] = variance_sum / (weight_sum * weight_sum);
}

void run_pass(const Pass &pass) {
    const auto width = static_cast<int>(pass.guide.width);
    detail::parallel_for(
        pass.guide.height, 4, [&](std::size_t lo, std::size_t hi) {
            for (auto y = lo; y < hi; ++y)
                for (int x = 0; x < width; ++x)
                    filter_pixel(pass, x, static_cast<int>(y));
        });
}

std::vector<float> averaged(const TraceFilm &film) {
    std::vector<float> out(film.rgba.size(), 0.F);
    if (film.samples == 0)
        return out;
    for (std::size_t i = 0; i < out.size(); ++i)
        out[i] =
            film.rgba[i] /
            static_cast<float>(std::max(trace_pixel_samples(film, i / 4), 1U));
    return out;
}

} // namespace

const char *trace_tone_map_name(TraceToneMap tone_map) {
    switch (tone_map) {
    case TraceToneMap::filmic:
        return "Filmic";
    case TraceToneMap::agx:
        return "AgX";
    case TraceToneMap::standard:
        break;
    }
    return "Standard";
}

const char *trace_denoiser_name(TraceDenoiser denoiser) {
    switch (denoiser) {
    case TraceDenoiser::edge_aware:
        return "Edge-aware";
    case TraceDenoiser::oidn:
        return "OpenImageDenoise";
    case TraceDenoiser::off:
        break;
    }
    return "Off";
}

Vec3 trace_tone_map(Vec3 linear, TraceToneMap tone_map) {
    switch (tone_map) {
    case TraceToneMap::filmic:
        return {srgb_encode(aces(linear.x)), srgb_encode(aces(linear.y)),
                srgb_encode(aces(linear.z))};
    case TraceToneMap::agx:
        return agx(max3(linear, Vec3{}));
    case TraceToneMap::standard:
        break;
    }
    return {srgb_encode(linear.x), srgb_encode(linear.y),
            srgb_encode(linear.z)};
}

std::vector<float> denoise_trace_film(const TraceFilm &film, float strength) {
    const auto pixels = static_cast<std::size_t>(film.width) * film.height;
    if (film.samples == 0 ||
        film.features.size() != pixels * kTraceFeatureCount)
        return averaged(film);
    const Guide g = prepare(film);
    std::vector<Vec3> a = g.illumination, b(pixels);
    std::vector<float> va = g.variance, vb(pixels);
    for (int i = 0; i < kAtrousIterations; ++i) {
        run_pass({g, a, va, b, vb, 1 << i, std::max(strength, 1e-3F)});
        std::swap(a, b);
        std::swap(va, vb);
    }
    std::vector<float> out(pixels * 4);
    for (std::size_t i = 0; i < pixels; ++i) {
        const Vec3 c = a[i] * g.albedo[i];
        out[i * 4] = c.x;
        out[i * 4 + 1] = c.y;
        out[i * 4 + 2] = c.z;
        out[i * 4 + 3] = g.coverage[i];
    }
    return out;
}

namespace {
std::vector<float> combined_of(const TraceFilm &film,
                               const TraceDisplay &display) {
    std::vector<float> linear;
    if (display.denoiser == TraceDenoiser::oidn)
        if (auto denoised = denoise_trace_film_oidn(film))
            linear = std::move(*denoised);
    if (linear.empty())
        linear = display.denoiser == TraceDenoiser::off
                     ? averaged(film)
                     : denoise_trace_film(film, display.denoise_strength);
    return linear;
}
} // namespace

namespace {

float mist_of(float distance, const TraceDisplay &display) {
    const float t = std::clamp((distance - display.mist_start) /
                                   std::max(display.mist_depth, 1e-6F),
                               0.F, 1.F);
    return t * t;
}

// Light over its colour, as Cycles divides its light passes: 0 where the
// colour is.
float divided(float light, float color) {
    return color > 1e-8F ? light / color : 0.F;
}

void add_aov_passes(const TraceFilm &film, const TraceDisplay &display,
                    TracePasses &out) {
    const std::size_t pixels =
        static_cast<std::size_t>(film.width) * film.height;
    for (auto *pass :
         {&out.emission, &out.diffuse_direct, &out.diffuse_indirect,
          &out.diffuse_color, &out.glossy_direct, &out.glossy_indirect,
          &out.glossy_color, &out.ao, &out.mist, &out.object_index,
          &out.material_index})
        pass->assign(pixels * 4, 0.F);
    if (film.samples == 0)
        return;
    const auto put = [](std::vector<float> &pass, std::size_t i, float r,
                        float g, float b, float a) {
        pass[i * 4] = r;
        pass[i * 4 + 1] = g;
        pass[i * 4 + 2] = b;
        pass[i * 4 + 3] = a;
    };
    for (std::size_t i = 0; i < pixels; ++i) {
        const float inv =
            1.F /
            static_cast<float>(std::max(trace_pixel_samples(film, i), 1U));
        const float *a = &film.aovs[i * kTraceAovCount];
        const float cover = film.rgba[i * 4 + 3] * inv;
        put(out.emission, i, a[0] * inv, a[1] * inv, a[2] * inv, cover);
        const float ao = a[3] * inv;
        put(out.ao, i, ao, ao, ao, cover);
        // Light and colour are both sums, so the samples cancel.
        const auto light = [&](std::vector<float> &pass, int at, int color) {
            put(pass, i, divided(a[at], a[color]),
                divided(a[at + 1], a[color + 1]),
                divided(a[at + 2], a[color + 2]), cover);
        };
        light(out.diffuse_direct, 4, 20);
        light(out.diffuse_indirect, 8, 20);
        light(out.glossy_direct, 12, 24);
        light(out.glossy_indirect, 16, 24);
        put(out.diffuse_color, i, a[20] * inv, a[21] * inv, a[22] * inv,
            cover);
        put(out.glossy_color, i, a[24] * inv, a[25] * inv, a[26] * inv, cover);
        put(out.object_index, i, a[7], a[7], a[7], 1.F);
        put(out.material_index, i, a[11], a[11], a[11], 1.F);
        const float d =
            cover > 0.F
                ? film.features[i * kTraceFeatureCount + 6] * inv / cover
                : 0.F;
        const float mist = mist_of(d, display) * cover + (1.F - cover);
        put(out.mist, i, mist, mist, mist, 1.F);
    }
}

} // namespace

TracePasses trace_film_passes(const TraceFilm &film,
                              const TraceDisplay &display) {
    TracePasses out;
    out.width = film.width;
    out.height = film.height;
    out.crypto = film.crypto.resolve(film.samples, film.sampling.counts);
    out.combined = combined_of(film, display);
    const std::size_t pixels =
        static_cast<std::size_t>(film.width) * film.height;
    out.albedo.assign(pixels * 4, 0.F);
    out.normal.assign(pixels * 4, 0.F);
    out.depth.assign(pixels * 4, 0.F);
    if (film.samples == 0)
        return out;
    for (std::size_t i = 0; i < pixels; ++i) {
        const float inv =
            1.F /
            static_cast<float>(std::max(trace_pixel_samples(film, i), 1U));
        const float *f = &film.features[i * kTraceFeatureCount];
        const float cover = film.rgba[i * 4 + 3] * inv;
        const float d = cover > 0.F ? f[6] * inv / cover : 0.F;
        for (std::size_t c = 0; c < 3; ++c) {
            out.albedo[i * 4 + c] = f[c] * inv;
            out.normal[i * 4 + c] = f[3 + c] * inv;
            out.depth[i * 4 + c] = d * cover;
        }
        out.albedo[i * 4 + 3] = cover;
        out.normal[i * 4 + 3] = cover;
        out.depth[i * 4 + 3] = cover;
    }
    if (!film.aovs.empty())
        add_aov_passes(film, display, out);
    return out;
}

const char *trace_pass_name(TracePass pass) {
    switch (pass) {
    case TracePass::albedo:
        return "Albedo";
    case TracePass::normal:
        return "Normal";
    case TracePass::depth:
        return "Depth";
    case TracePass::combined:
        break;
    }
    return "Combined";
}

std::vector<std::uint8_t> show_trace_pass(const TracePasses &passes,
                                          TracePass pass, Vec3 background,
                                          const TraceDisplay &display) {
    if (pass == TracePass::combined)
        return encode_trace_display(passes.combined, background, display);
    if (pass == TracePass::albedo)
        return encode_trace_display(passes.albedo, background, TraceDisplay{});
    const auto &source =
        pass == TracePass::normal ? passes.normal : passes.depth;
    const std::size_t pixels = source.size() / 4;
    float near = std::numeric_limits<float>::max(), far = 0.F;
    if (pass == TracePass::depth)
        for (std::size_t i = 0; i < pixels; ++i)
            if (const float cover = source[i * 4 + 3]; cover > 0.F) {
                near = std::min(near, source[i * 4] / cover);
                far = std::max(far, source[i * 4] / cover);
            }
    const float span = far > near ? far - near : 1.F;
    std::vector<std::uint8_t> out(source.size(), 255);
    for (std::size_t i = 0; i < pixels; ++i) {
        const float cover = std::clamp(source[i * 4 + 3], 0.F, 1.F);
        Vec3 shown{};
        if (cover > 0.F) {
            const Vec3 v =
                Vec3{source[i * 4], source[i * 4 + 1], source[i * 4 + 2]} *
                (1.F / cover);
            if (pass == TracePass::normal)
                shown = v * 0.5F + Vec3{0.5F, 0.5F, 0.5F};
            else {
                const float t = 1.F - (v.x - near) / span;
                shown = {t, t, t};
            }
        }
        shown = shown * cover + background * (1.F - cover);
        out[i * 4] = to_byte(shown.x);
        out[i * 4 + 1] = to_byte(shown.y);
        out[i * 4 + 2] = to_byte(shown.z);
    }
    return out;
}

std::vector<std::uint8_t> resolve_trace_film(const TraceFilm &film,
                                             Vec3 background,
                                             const TraceDisplay &display) {
    return encode_trace_display(combined_of(film, display), background,
                                display);
}

std::vector<std::uint8_t>
encode_trace_display(const std::vector<float> &linear, Vec3 background,
                     const TraceDisplay &display) {
    const auto transformed = encode_trace_display_float(linear, display);
    std::vector<std::uint8_t> out(linear.size(), 0);
    for (std::size_t i = 0; i * 4 < out.size(); ++i) {
        const float cover = transformed[i * 4 + 3];
        // Tone mapped unpremultiplied, then laid over the background, so an
        // antialiased silhouette blends in display space as the viewport's.
        const Vec3 c{transformed[i * 4], transformed[i * 4 + 1],
                     transformed[i * 4 + 2]};
        const Vec3 shown = c * cover + background * (1.F - cover);
        out[i * 4] = to_byte(shown.x);
        out[i * 4 + 1] = to_byte(shown.y);
        out[i * 4 + 2] = to_byte(shown.z);
        out[i * 4 + 3] = 255;
    }
    return out;
}

std::vector<float> encode_trace_display_float(std::span<const float> linear,
                                              const TraceDisplay &display) {
    if (linear.size() % 4 != 0 || !std::isfinite(display.exposure))
        throw std::invalid_argument("invalid display image or exposure");
    const float exposure = std::exp2(display.exposure);
    std::vector<float> out(linear.size());
    for (std::size_t i = 0; i < linear.size(); i += 4) {
        const float alpha = std::isfinite(linear[i + 3])
                                ? std::clamp(linear[i + 3], 0.F, 1.F)
                                : 0.F;
        const float scale = alpha > 0.F ? exposure / alpha : 0.F;
        Vec3 color{linear[i] * scale, linear[i + 1] * scale,
                   linear[i + 2] * scale};
        if (!display.color_processor)
            color = trace_tone_map(color, display.tone_map);
        out[i] = color.x;
        out[i + 1] = color.y;
        out[i + 2] = color.z;
        out[i + 3] = alpha;
    }
    if (display.color_processor)
        display.color_processor->apply(out);
    return out;
}

std::vector<std::uint8_t> resolve_trace_film(const TraceFilm &film,
                                             Vec3 background) {
    return resolve_trace_film(film, background, TraceDisplay{});
}

} // namespace dcc
