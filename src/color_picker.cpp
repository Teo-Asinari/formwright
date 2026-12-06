#include "dcc/color_picker.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>

namespace dcc {
namespace {

float clamp_unit(float value) noexcept { return std::clamp(value, 0.F, 1.F); }

std::uint8_t to_byte(float value) noexcept {
    return static_cast<std::uint8_t>(std::lround(clamp_unit(value) * 255.F));
}

std::string_view trim(std::string_view text) noexcept {
    const auto space = [](char c) {
        return std::isspace(static_cast<unsigned char>(c)) != 0;
    };
    while (!text.empty() && space(text.front()))
        text.remove_prefix(1);
    while (!text.empty() && space(text.back()))
        text.remove_suffix(1);
    return text;
}

std::optional<int> hex_digit(char c) noexcept {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return std::nullopt;
}

} // namespace

ColorRgb hsv_to_rgb(ColorHsv hsv) noexcept {
    const float s = clamp_unit(hsv.s);
    const float v = clamp_unit(hsv.v);
    // Wrap rather than clamp: hue is an angle, and a picker that drags past
    // the end of the strip should come back around instead of sticking at
    // magenta.
    float h = std::fmod(hsv.h, 360.F);
    if (!(h >= 0.F))
        h = std::isfinite(h) ? h + 360.F : 0.F;
    const float sector = h / 60.F;
    const auto index = static_cast<int>(sector) % 6;
    const float f = sector - std::floor(sector);
    const float p = v * (1.F - s);
    const float q = v * (1.F - s * f);
    const float t = v * (1.F - s * (1.F - f));
    switch (index) {
    case 0:
        return {v, t, p};
    case 1:
        return {q, v, p};
    case 2:
        return {p, v, t};
    case 3:
        return {p, q, v};
    case 4:
        return {t, p, v};
    default:
        return {v, p, q};
    }
}

ColorHsv rgb_to_hsv(ColorRgb rgb) noexcept {
    const float r = clamp_unit(rgb.r), g = clamp_unit(rgb.g),
                b = clamp_unit(rgb.b);
    const float high = std::max(r, std::max(g, b));
    const float low = std::min(r, std::min(g, b));
    const float chroma = high - low;
    float h = 0.F;
    if (chroma > 0.F) {
        if (high == r)
            h = 60.F * std::fmod((g - b) / chroma, 6.F);
        else if (high == g)
            h = 60.F * ((b - r) / chroma + 2.F);
        else
            h = 60.F * ((r - g) / chroma + 4.F);
        if (h < 0.F)
            h += 360.F;
        if (h >= 360.F)
            h -= 360.F;
    }
    return {h, high > 0.F ? chroma / high : 0.F, high};
}

std::string format_hex(ColorRgb rgb) {
    constexpr char kDigits[] = "0123456789ABCDEF";
    const std::uint8_t bytes[3]{to_byte(rgb.r), to_byte(rgb.g),
                                to_byte(rgb.b)};
    std::string out;
    out.reserve(6);
    for (const auto byte : bytes) {
        out.push_back(kDigits[byte >> 4]);
        out.push_back(kDigits[byte & 0x0F]);
    }
    return out;
}

void HsvEditor::sync(ColorRgb rgb) noexcept {
    if (initialized_ && rgb.r == rgb_.r && rgb.g == rgb_.g && rgb.b == rgb_.b)
        return;
    const float peak = std::max({rgb.r, rgb.g, rgb.b, 0.F});
    auto next = peak > 0.F
                    ? rgb_to_hsv({rgb.r / peak, rgb.g / peak, rgb.b / peak})
                    : ColorHsv{};
    next.v = peak;
    if (initialized_) {
        if (next.s == 0.F)
            next.h = hsv_.h;
        if (peak == 0.F)
            next.s = hsv_.s;
    }
    hsv_ = next;
    rgb_ = rgb;
    initialized_ = true;
}

ColorRgb HsvEditor::set(ColorHsv hsv) noexcept {
    hsv.h = std::fmod(hsv.h, 360.F);
    if (hsv.h < 0.F)
        hsv.h += 360.F;
    hsv.s = clamp_unit(hsv.s);
    hsv.v = std::max(hsv.v, 0.F);
    hsv_ = hsv;
    const auto unit = hsv_to_rgb({hsv.h, hsv.s, 1.F});
    rgb_ = {unit.r * hsv.v, unit.g * hsv.v, unit.b * hsv.v};
    initialized_ = true;
    return rgb_;
}

std::optional<ColorRgb> parse_hex(std::string_view text) {
    auto body = trim(text);
    if (!body.empty() && body.front() == '#')
        body.remove_prefix(1);
    if (body.size() != 3 && body.size() != 6)
        return std::nullopt;
    int nibbles[6]{};
    for (std::size_t i = 0; i < body.size(); ++i) {
        const auto digit = hex_digit(body[i]);
        if (!digit)
            return std::nullopt;
        nibbles[i] = *digit;
    }
    const auto byte = [&](std::size_t index) {
        // Three digits name one nibble per component; doubling it is what
        // makes
        // "#F0C" and "#FF00CC" the same colour, as everywhere else.
        const int high =
            body.size() == 3 ? nibbles[index] : nibbles[index * 2];
        const int low =
            body.size() == 3 ? nibbles[index] : nibbles[index * 2 + 1];
        return static_cast<float>(high * 16 + low) / 255.F;
    };
    return ColorRgb{byte(0), byte(1), byte(2)};
}

std::optional<float> parse_unit_scalar(std::string_view text) {
    auto body = trim(text);
    bool percent = false;
    if (!body.empty() && body.back() == '%') {
        percent = true;
        body.remove_suffix(1);
        body = trim(body);
    }
    if (body.empty())
        return std::nullopt;
    float parsed = 0.F;
    const auto *first = body.data();
    const auto *last = body.data() + body.size();
    const auto result = std::from_chars(first, last, parsed);
    // The whole field has to be a number: "0.5x" is a typo, not a half.
    if (result.ec != std::errc{} || result.ptr != last)
        return std::nullopt;
    if (!std::isfinite(parsed))
        return std::nullopt;
    if (percent)
        parsed /= 100.F;
    return clamp_unit(parsed);
}

std::string format_unit_scalar(float value) {
    const auto hundredths =
        std::lround(static_cast<double>(clamp_unit(value)) * 100.0);
    std::string out = std::to_string(hundredths / 100) + ".";
    const auto rest = hundredths % 100;
    out.push_back(static_cast<char>('0' + rest / 10));
    out.push_back(static_cast<char>('0' + rest % 10));
    return out;
}

float slider_fraction(float position, float origin, float extent) noexcept {
    if (!(extent > 0.F))
        return 0.F;
    return clamp_unit((position - origin) / extent);
}

float slider_position(float fraction, float origin, float extent) noexcept {
    return origin + clamp_unit(fraction) * std::max(extent, 0.F);
}

} // namespace dcc
