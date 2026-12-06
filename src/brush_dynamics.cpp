#include "dcc/brush_dynamics.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <sstream>

namespace dcc {
namespace {

std::array<float, 3> rgb_to_hsv(std::array<float, 3> c) noexcept {
    const float mx = std::max({c[0], c[1], c[2]});
    const float mn = std::min({c[0], c[1], c[2]});
    const float d = mx - mn;
    float h = 0.F;
    if (d > 1e-6F) {
        if (mx == c[0])
            h = (c[1] - c[2]) / d;
        else if (mx == c[1])
            h = 2.F + (c[2] - c[0]) / d;
        else
            h = 4.F + (c[0] - c[1]) / d;
        h /= 6.F;
        if (h < 0.F)
            h += 1.F;
    }
    return {h, mx > 1e-6F ? d / mx : 0.F, mx};
}

std::array<float, 3> hsv_to_rgb(std::array<float, 3> hsv) noexcept {
    // The smooth form the shader uses: each channel from the hue's
    // distance to its own sector.
    std::array<float, 3> out{};
    for (int k = 0; k < 3; ++k) {
        const float offset = k == 0 ? 0.F : k == 1 ? 2.F / 3.F : 1.F / 3.F;
        float t = std::fmod(hsv[0] + offset, 1.F) * 6.F - 3.F;
        t = std::clamp(std::abs(t) - 1.F, 0.F, 1.F);
        out[static_cast<std::size_t>(k)] =
            hsv[2] * (1.F - hsv[1] + hsv[1] * t);
    }
    return out;
}

float clamp01(float v) {
    return std::clamp(std::isfinite(v) ? v : 0.F, 0.F, 1.F);
}

} // namespace

float dab_random(std::uint64_t serial, std::uint64_t salt) noexcept {
    std::uint64_t z =
        (serial + salt * 0x9E3779B97F4A7C15ULL) * 0xBF58476D1CE4E5B9ULL;
    z ^= z >> 31U;
    z *= 0x94D049BB133111EBULL;
    z ^= z >> 29U;
    return static_cast<float>(z >> 40U) * 0x1.0p-24F;
}

DabVariation vary_dab(const BrushDynamics &d, float size_jitter,
                      float pressure, std::uint64_t serial) noexcept {
    DabVariation out;
    const float p = clamp01(pressure);
    const float gamma =
        std::isfinite(d.pressure_gamma) && d.pressure_gamma > 0.05F
            ? d.pressure_gamma
            : 1.F;
    const float curve = std::pow(p, gamma);
    out.radius_scale = 1.F - clamp01(size_jitter) * dab_random(serial, 3);
    if (d.pressure_size)
        out.radius_scale *=
            clamp01(d.min_size) + (1.F - clamp01(d.min_size)) * curve;
    out.opacity = d.pressure_opacity ? curve : 1.F;
    out.opacity *= 1.F - clamp01(d.opacity_jitter) * dab_random(serial, 5);
    out.turn = (dab_random(serial, 4) * 2.F - 1.F) * clamp01(d.angle_jitter) *
               3.14159265F;
    const auto byte = [&](std::uint64_t salt) {
        return std::floor(dab_random(serial, salt) * 256.F);
    };
    out.color_seed = byte(6) + 256.F * byte(7) + 65536.F * byte(8);
    return out;
}

bool varies_color(const BrushDynamics &d) noexcept {
    return d.hue_jitter > 0.F || d.saturation_jitter > 0.F ||
           d.value_jitter > 0.F;
}

std::array<float, 3> jitter_color(std::array<float, 3> rgb,
                                  const BrushDynamics &d,
                                  float seed) noexcept {
    if (!varies_color(d))
        return rgb;
    const float v8 = std::floor(seed / 65536.F);
    const float s8 = std::floor((seed - v8 * 65536.F) / 256.F);
    const float h8 = seed - v8 * 65536.F - s8 * 256.F;
    const auto signed_unit = [](float b) { return (b + 0.5F) / 128.F - 1.F; };
    auto hsv = rgb_to_hsv(rgb);
    hsv[0] = hsv[0] + signed_unit(h8) * clamp01(d.hue_jitter) * 0.5F;
    hsv[0] -= std::floor(hsv[0]);
    hsv[1] = clamp01(hsv[1] *
                     (1.F + signed_unit(s8) * clamp01(d.saturation_jitter)));
    hsv[2] =
        clamp01(hsv[2] * (1.F + signed_unit(v8) * clamp01(d.value_jitter)));
    return hsv_to_rgb(hsv);
}

const char *jitter_color_glsl() noexcept {
    return R"(
vec3 jitter_rgb_to_hsv(vec3 c) {
  float mx = max(c.r, max(c.g, c.b));
  float mn = min(c.r, min(c.g, c.b));
  float d = mx - mn;
  float h = 0.0;
  if (d > 1e-6) {
    if (mx == c.r) h = (c.g - c.b) / d;
    else if (mx == c.g) h = 2.0 + (c.b - c.r) / d;
    else h = 4.0 + (c.r - c.g) / d;
    h /= 6.0;
    if (h < 0.0) h += 1.0;
  }
  return vec3(h, mx > 1e-6 ? d / mx : 0.0, mx);
}
vec3 jitter_hsv_to_rgb(vec3 hsv) {
  vec3 t = clamp(abs(mod(hsv.x + vec3(0.0, 2.0 / 3.0, 1.0 / 3.0), 1.0) * 6.0 - 3.0) - 1.0, 0.0, 1.0);
  return hsv.z * (1.0 - hsv.y + hsv.y * t);
}
// dcc::jitter_color: amounts are hue, saturation and value jitter.
vec3 jitter_color(vec3 rgb, vec3 amounts, float seed) {
  if (amounts.x <= 0.0 && amounts.y <= 0.0 && amounts.z <= 0.0) return rgb;
  float v8 = floor(seed / 65536.0);
  float s8 = floor((seed - v8 * 65536.0) / 256.0);
  float h8 = seed - v8 * 65536.0 - s8 * 256.0;
  vec3 u = (vec3(h8, s8, v8) + 0.5) / 128.0 - 1.0;
  vec3 hsv = jitter_rgb_to_hsv(rgb);
  hsv.x = fract(hsv.x + u.x * clamp(amounts.x, 0.0, 1.0) * 0.5);
  hsv.y = clamp(hsv.y * (1.0 + u.y * clamp(amounts.y, 0.0, 1.0)), 0.0, 1.0);
  hsv.z = clamp(hsv.z * (1.0 + u.z * clamp(amounts.z, 0.0, 1.0)), 0.0, 1.0);
  return jitter_hsv_to_rgb(hsv);
}
)";
}

const std::vector<BrushPreset> &default_brush_presets() {
    static const std::vector<BrushPreset> presets = [] {
        std::vector<BrushPreset> out;
        const auto add = [&](std::string name, auto setup) {
            BrushPreset p;
            p.name = std::move(name);
            setup(p);
            out.push_back(std::move(p));
        };
        add("Basic round", [](BrushPreset &) {});
        add("Soft airbrush", [](BrushPreset &p) {
            p.hardness = 0.F;
            p.opacity = 0.15F;
            p.spacing = 0.1F;
        });
        add("Hard ink", [](BrushPreset &p) {
            p.hardness = 0.95F;
            p.spacing = 0.1F;
            p.dynamics.pressure_size = true;
            p.dynamics.min_size = 0.1F;
            p.dynamics.pressure_opacity = false;
        });
        add("Pressure taper", [](BrushPreset &p) {
            p.hardness = 0.7F;
            p.spacing = 0.1F;
            p.dynamics.pressure_size = true;
            p.dynamics.min_size = 0.F;
            p.dynamics.pressure_gamma = 1.6F;
        });
        add("Spatter", [](BrushPreset &p) {
            p.hardness = 0.85F;
            p.spacing = 0.6F;
            p.scatter = 0.9F;
            p.size_jitter = 0.8F;
            p.dynamics.cluster = 4;
            p.dynamics.opacity_jitter = 0.4F;
        });
        add("Stipple", [](BrushPreset &p) {
            p.hardness = 0.8F;
            p.spacing = 0.9F;
            p.scatter = 0.5F;
            p.size_jitter = 0.6F;
            p.dynamics.cluster = 3;
            p.dynamics.opacity_jitter = 0.6F;
        });
        add("Chalk", [](BrushPreset &p) {
            p.hardness = 0.6F;
            p.opacity = 0.6F;
            p.spacing = 0.3F;
            p.scatter = 0.25F;
            p.size_jitter = 0.3F;
            p.random_turn = true;
            p.dynamics.cluster = 3;
            p.dynamics.opacity_jitter = 0.7F;
            p.dynamics.value_jitter = 0.1F;
        });
        add("Colour variation", [](BrushPreset &p) {
            p.hardness = 0.5F;
            p.spacing = 0.35F;
            p.scatter = 0.3F;
            p.size_jitter = 0.3F;
            p.dynamics.cluster = 2;
            p.dynamics.hue_jitter = 0.04F;
            p.dynamics.saturation_jitter = 0.2F;
            p.dynamics.value_jitter = 0.25F;
        });
        return out;
    }();
    return presets;
}

std::string brush_presets_to_text(std::span<const BrushPreset> presets) {
    std::ostringstream out;
    out.precision(6);
    for (const auto &p : presets) {
        std::string name = p.name;
        std::replace(name.begin(), name.end(), '\t', ' ');
        std::replace(name.begin(), name.end(), '\n', ' ');
        const auto &d = p.dynamics;
        out << name << "\thardness=" << p.hardness << "\topacity=" << p.opacity
            << "\tspacing=" << p.spacing << "\tscatter=" << p.scatter
            << "\tsize_jitter=" << p.size_jitter
            << "\trandom_turn=" << (p.random_turn ? 1 : 0)
            << "\tpressure_opacity=" << (d.pressure_opacity ? 1 : 0)
            << "\tpressure_size=" << (d.pressure_size ? 1 : 0)
            << "\tmin_size=" << d.min_size
            << "\tpressure_gamma=" << d.pressure_gamma
            << "\topacity_jitter=" << d.opacity_jitter
            << "\tangle_jitter=" << d.angle_jitter
            << "\thue_jitter=" << d.hue_jitter
            << "\tsaturation_jitter=" << d.saturation_jitter
            << "\tvalue_jitter=" << d.value_jitter << "\tcluster=" << d.cluster
            << '\n';
    }
    return out.str();
}

std::vector<BrushPreset> brush_presets_from_text(std::string_view text) {
    std::vector<BrushPreset> out;
    std::size_t at = 0;
    while (at < text.size()) {
        auto end = text.find('\n', at);
        if (end == std::string_view::npos)
            end = text.size();
        auto line = text.substr(at, end - at);
        at = end + 1;
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        const auto tab = line.find('\t');
        const auto name = line.substr(0, tab);
        if (name.empty())
            continue;
        BrushPreset p;
        p.name = std::string(name);
        p.custom = true;
        auto rest = tab == std::string_view::npos ? std::string_view{}
                                                  : line.substr(tab + 1);
        while (!rest.empty()) {
            const auto next = rest.find('\t');
            const auto field = rest.substr(0, next);
            rest = next == std::string_view::npos ? std::string_view{}
                                                  : rest.substr(next + 1);
            const auto eq = field.find('=');
            if (eq == std::string_view::npos)
                continue;
            const auto key = field.substr(0, eq);
            const auto value = field.substr(eq + 1);
            float v = 0.F;
            const auto [ptr, ec] =
                std::from_chars(value.data(), value.data() + value.size(), v);
            if (ec != std::errc{} || ptr != value.data() + value.size() ||
                !std::isfinite(v))
                continue;
            auto &d = p.dynamics;
            const auto unit = [](float x) { return std::clamp(x, 0.F, 1.F); };
            if (key == "hardness")
                p.hardness = unit(v);
            else if (key == "opacity")
                p.opacity = unit(v);
            else if (key == "spacing")
                p.spacing = std::clamp(v, 0.01F, 4.F);
            else if (key == "scatter")
                p.scatter = std::clamp(v, 0.F, 2.F);
            else if (key == "size_jitter")
                p.size_jitter = unit(v);
            else if (key == "random_turn")
                p.random_turn = v != 0.F;
            else if (key == "pressure_opacity")
                d.pressure_opacity = v != 0.F;
            else if (key == "pressure_size")
                d.pressure_size = v != 0.F;
            else if (key == "min_size")
                d.min_size = unit(v);
            else if (key == "pressure_gamma")
                d.pressure_gamma = std::clamp(v, 0.1F, 5.F);
            else if (key == "opacity_jitter")
                d.opacity_jitter = unit(v);
            else if (key == "angle_jitter")
                d.angle_jitter = unit(v);
            else if (key == "hue_jitter")
                d.hue_jitter = unit(v);
            else if (key == "saturation_jitter")
                d.saturation_jitter = unit(v);
            else if (key == "value_jitter")
                d.value_jitter = unit(v);
            else if (key == "cluster")
                d.cluster = std::clamp(static_cast<int>(std::lround(v)), 1,
                                       kMaxBrushCluster);
        }
        out.push_back(std::move(p));
    }
    return out;
}

} // namespace dcc
