#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace dcc {

// Colour and value entry for the GPU paint session.
//
// The viewport draws the widgets; everything here is the pure part of them --
// the HSV/RGB conversion behind the saturation/value square and the hue strip,
// the hex field a keyboard-first app needs, the numeric field the scalar
// channels (roughness, metallic, height) need instead of a colour wheel, and
// the one mapping every track in the picker shares between a pointer position
// and a 0..1 fraction.
//
// Values are the literal texel the paint target stores, not a colour-managed
// quantity: `parse_hex("C4443E")` is the same paint the `rgb8(196, 68, 62)`
// preset lays down. Painting is display-referred at 8 bits per channel, so a
// hex string is an exact, round-trippable name for a paint value.

struct ColorRgb {
    float r{}, g{}, b{};
};

// Hue in degrees on [0, 360); saturation and value on [0, 1].
struct ColorHsv {
    float h{}, s{}, v{};
};

[[nodiscard]] ColorRgb hsv_to_rgb(ColorHsv hsv) noexcept;
// Achromatic input has no hue to report, so grey reads as hue 0.
// Round-tripping a colour through RGB and back therefore preserves hue only
// while s and v are both nonzero -- which is why the picker stores HSV and
// never re-derives it from the RGB it just produced.
[[nodiscard]] ColorHsv rgb_to_hsv(ColorRgb rgb) noexcept;

// Stateful HSV entry for scene colours. Unlike the paint conversion above,
// value may exceed 1 for HDR colours. Retains hue at zero saturation, and
// hue/saturation at zero value, until a different RGB colour is supplied.
class HsvEditor {
  public:
    void sync(ColorRgb rgb) noexcept;
    [[nodiscard]] ColorHsv hsv() const noexcept { return hsv_; }
    [[nodiscard]] ColorRgb set(ColorHsv hsv) noexcept;

  private:
    ColorHsv hsv_{};
    ColorRgb rgb_{};
    bool initialized_ = false;
};

// Six uppercase hex digits, no leading '#': the 8-bit texel, rounded.
[[nodiscard]] std::string format_hex(ColorRgb rgb);
// Accepts surrounding spaces, an optional leading '#', and either three digits
// (each doubled, as CSS does) or six, in either case. Anything else is
// rejected rather than partially parsed.
[[nodiscard]] std::optional<ColorRgb> parse_hex(std::string_view text);

// A typed scalar for roughness, metallic, height and the normal tilt. Accepts
// a plain decimal or a percentage ("0.45", ".45", "45%"), clamped to 0..1.
// Trailing junk, an empty field, and non-finite input are rejected.
[[nodiscard]] std::optional<float> parse_unit_scalar(std::string_view text);
[[nodiscard]] std::string format_unit_scalar(float value);

// Where a pointer at `position` lands on a track starting at `origin` and
// spanning `extent`, clamped to 0..1. A degenerate track reads as 0.
[[nodiscard]] float slider_fraction(float position, float origin,
                                    float extent) noexcept;
// The inverse: where a 0..1 fraction sits on that track.
[[nodiscard]] float slider_position(float fraction, float origin,
                                    float extent) noexcept;

} // namespace dcc
