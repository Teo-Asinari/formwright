#pragma once
// Scalar/color operations shared by the CPU World-node evaluator. Their
// definitions follow world_graph_glsl.cpp, including its safe division.
#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>

namespace dcc::world::cpu {
using Triple = std::array<float, 3>;
inline float divide(float a, float b) {
    return a / (std::abs(b) < 1e-6F ? 1e-6F : b);
}
inline float fract(float x) { return x - std::floor(x); }
inline float modulo(float a, float b) {
    return b == 0.F ? 0.F : a - b * std::floor(a / b);
}
inline float smooth(float a, float b, float x) {
    const float t =
        a == b ? (x < a ? 0.F : 1.F) : std::clamp((x - a) / (b - a), 0.F, 1.F);
    return t * t * (3.F - 2.F * t);
}
inline float math(std::string_view op, float a, float b) {
    if (op == "add")
        return a + b;
    if (op == "subtract")
        return a - b;
    if (op == "multiply")
        return a * b;
    if (op == "divide")
        return divide(a, b);
    if (op == "power")
        return std::pow(std::max(a, 0.F), b);
    if (op == "minimum")
        return std::min(a, b);
    if (op == "maximum")
        return std::max(a, b);
    if (op == "greater")
        return a >= b ? 1.F : 0.F;
    if (op == "greater_than")
        return a > b ? 1.F : 0.F;
    if (op == "less_than")
        return a < b ? 1.F : 0.F;
    if (op == "modulo")
        return modulo(a, b);
    if (op == "absolute")
        return std::abs(a);
    if (op == "negate")
        return -a;
    if (op == "one_minus")
        return 1.F - a;
    if (op == "sqrt")
        return std::sqrt(std::max(a, 0.F));
    if (op == "exponent")
        return std::exp(a);
    if (op == "logarithm")
        return std::log(std::max(a, 1e-9F));
    if (op == "sine")
        return std::sin(a);
    if (op == "cosine")
        return std::cos(a);
    if (op == "floor")
        return std::floor(a);
    if (op == "fraction")
        return fract(a);
    if (op == "inverse_sqrt")
        return 1.F / std::sqrt(std::max(a, 1e-9F));
    if (op == "sign")
        return a == 0.F ? 0.F : (a > 0.F ? 1.F : -1.F);
    if (op == "round")
        return std::floor(a + 0.5F);
    if (op == "ceil")
        return std::ceil(a);
    if (op == "truncate")
        return std::trunc(a);
    if (op == "snap")
        return std::floor(divide(a, b)) * b;
    if (op == "pingpong")
        return b == 0.F
                   ? 0.F
                   : std::abs(fract(divide(a - b, b * 2.F)) * b * 2.F - b);
    if (op == "tangent")
        return std::tan(a);
    if (op == "arcsine")
        return std::asin(std::clamp(a, -1.F, 1.F));
    if (op == "arccosine")
        return std::acos(std::clamp(a, -1.F, 1.F));
    if (op == "arctangent")
        return std::atan(a);
    if (op == "arctan2")
        return std::atan2(a, b);
    if (op == "sinh")
        return std::sinh(a);
    if (op == "cosh")
        return std::cosh(a);
    if (op == "tanh")
        return std::tanh(a);
    if (op == "radians")
        return a * 0.01745329252F;
    if (op == "degrees")
        return a / 0.01745329252F;
    return 0.F;
}
inline Triple hsv(Triple c, float hue, float saturation, float value) {
    for (auto &v : c)
        v = std::max(v, 0.F);
    const float hi = std::max({c[0], c[1], c[2]});
    const float lo = std::min({c[0], c[1], c[2]}), d = hi - lo;
    float h = 0.F;
    if (d > 0.F) {
        h = hi == c[0]   ? (c[1] - c[2]) / d
            : hi == c[1] ? (c[2] - c[0]) / d + 2.F
                         : (c[0] - c[1]) / d + 4.F;
        h /= 6.F;
    }
    h = fract(h + hue);
    const float s =
        std::clamp((hi > 0.F ? d / hi : 0.F) * saturation, 0.F, 1.F);
    constexpr Triple shifts{1.F, 2.F / 3.F, 1.F / 3.F};
    for (std::size_t k = 0; k < 3; ++k) {
        const float p = std::abs(fract(h + shifts[k]) * 6.F - 3.F);
        c[k] = hi * value * (1.F + (std::clamp(p - 1.F, 0.F, 1.F) - 1.F) * s);
    }
    return c;
}
inline Triple xyz(float x, float y, float z) {
    return {std::max(3.2404542F * x - 1.5371385F * y - 0.4985314F * z, 0.F),
            std::max(-0.9692660F * x + 1.8760108F * y + 0.0415560F * z, 0.F),
            std::max(0.0556434F * x - 0.2040259F * y + 1.0572252F * z, 0.F)};
}
inline Triple blackbody(float t) {
    t = std::clamp(t, 1667.F, 25000.F);
    const float t2 = t * t, t3 = t2 * t;
    const float x = t <= 4000.F ? -0.2661239e9F / t3 - 0.2343589e6F / t2 +
                                      0.8776956e3F / t + 0.179910F
                                : -3.0258469e9F / t3 + 2.1070379e6F / t2 +
                                      0.2226347e3F / t + 0.240390F;
    const float x2 = x * x, x3 = x2 * x;
    const float y = t <= 2222.F   ? -1.1063814F * x3 - 1.34811020F * x2 +
                                        2.18555832F * x - 0.20219683F
                    : t <= 4000.F ? -0.9549476F * x3 - 1.37418593F * x2 +
                                        2.09137015F * x - 0.16748867F
                                  : 3.0817580F * x3 - 5.87338670F * x2 +
                                        3.75112997F * x - 0.37001483F;
    return xyz(x / y, 1.F, (1.F - x - y) / y);
}
inline Triple wavelength(float nm) {
    const auto lobe = [&](float mu, float below, float above) {
        const float t = (nm - mu) / (nm < mu ? below : above);
        return std::exp(-0.5F * t * t);
    };
    return xyz(1.056F * lobe(599.8F, 37.9F, 31.F) +
                   0.362F * lobe(442.F, 16.F, 26.7F) -
                   0.065F * lobe(501.1F, 20.4F, 26.2F),
               0.821F * lobe(568.8F, 46.9F, 40.5F) +
                   0.286F * lobe(530.9F, 16.3F, 31.1F),
               1.217F * lobe(437.F, 11.8F, 36.F) +
                   0.681F * lobe(459.F, 26.F, 13.8F));
}
} // namespace dcc::world::cpu
