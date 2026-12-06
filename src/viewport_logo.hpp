#pragma once
// Logo designs for Lookdev (viewport_logo.cpp). A design is a fragment
// shader body in logos/*.frag in the theme folder -- or the built-in one --
// that defines `vec4 logo(vec2 p)`: p runs -1..1 across the logo's square,
// y up, and the result is premultiplied colour. Lines of the form
//
//   // @param name lo hi default "Label" "What it does"
//   // @colour name #RRGGBB "Label" "What it does"
//
// declare its tunable values, which arrive as uniforms of that name and show
// as sliders. A prelude supplies the uniforms and helpers: logo_px (one
// pixel in p units), fill(d) (anti-aliased coverage of a signed distance),
// over(top, bottom), sd_box, sd_circle, sd_ngon, sd_segment.
#include "viewport_common.hpp"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace formwright_viewport {

struct LogoParam {
    std::string name, label, help;
    bool colour = false;
    float lo = 0.F, hi = 1.F, initial = 0.F; // numbers
    Rgb initial_colour{};                    // colours
};

[[nodiscard]] std::vector<LogoParam>
parse_logo_params(const std::string &source);
[[nodiscard]] const char *builtin_logo_source();
// The prelude, the design and a main() calling logo(), as one shader.
[[nodiscard]] std::string logo_fragment(const std::string &design);

struct LogoDesign {
    std::string name; // the file's stem, or "formwright" for the built-in
    std::filesystem::path path;
    std::filesystem::file_time_type written{};
    std::string source;
    std::vector<LogoParam> params;
    GLuint program = 0;
    std::string error; // the compiler's, when it would not build
};

// A design's current values: numbers and colours by parameter name.
struct LogoValues {
    std::map<std::string, float> numbers;
    std::map<std::string, Rgb> colours;
};

// Written to an .ico holding PNG images, one per size.
[[nodiscard]] std::vector<std::uint8_t> ico_from_pngs(
    const std::vector<std::pair<int, std::vector<std::uint8_t>>> &sized_pngs);

} // namespace formwright_viewport
