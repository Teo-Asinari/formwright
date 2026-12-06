// Logo designs (viewport_logo.hpp): parsing a design's parameters, the
// built-in design, and the .ico container.
#include "viewport_logo.hpp"

#include <sstream>

namespace formwright_viewport {
namespace {

// Splits a line after its tag into words, keeping "quoted strings" whole.
std::vector<std::string> words(const std::string &line) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t'))
            ++i;
        if (i >= line.size())
            break;
        if (line[i] == '"') {
            const auto end = line.find('"', i + 1);
            out.push_back(line.substr(i + 1, end == std::string::npos
                                                 ? std::string::npos
                                                 : end - i - 1));
            i = end == std::string::npos ? line.size() : end + 1;
        } else {
            const auto end = line.find_first_of(" \t", i);
            out.push_back(line.substr(
                i, end == std::string::npos ? std::string::npos : end - i));
            i = end == std::string::npos ? line.size() : end;
        }
    }
    return out;
}

bool hex_colour(const std::string &text, Rgb &out) {
    if (text.size() != 7 || text[0] != '#')
        return false;
    try {
        const auto part = [&](std::size_t at) {
            return static_cast<float>(
                       std::stoi(text.substr(at, 2), nullptr, 16)) /
                   255.F;
        };
        out = {part(1), part(3), part(5)};
        return true;
    } catch (const std::exception &) {
        return false;
    }
}

float to_float(const std::string &text, float fallback) {
    try {
        return std::stof(text);
    } catch (const std::exception &) {
        return fallback;
    }
}

} // namespace

std::vector<LogoParam> parse_logo_params(const std::string &source) {
    std::vector<LogoParam> out;
    std::istringstream in(source);
    std::string line;
    while (std::getline(in, line)) {
        const auto at = line.find("// @");
        if (at == std::string::npos)
            continue;
        const auto w = words(line.substr(at + 4));
        if (w.size() < 2)
            continue;
        LogoParam p;
        p.name = w[1];
        if (w[0] == "param" && w.size() >= 5) {
            p.lo = to_float(w[2], 0.F);
            p.hi = to_float(w[3], 1.F);
            p.initial = to_float(w[4], p.lo);
            p.label = w.size() > 5 ? w[5] : p.name;
            p.help = w.size() > 6 ? w[6] : "";
        } else if (w[0] == "colour" && w.size() >= 3 &&
                   hex_colour(w[2], p.initial_colour)) {
            p.colour = true;
            p.label = w.size() > 3 ? w[3] : p.name;
            p.help = w.size() > 4 ? w[4] : "";
        } else {
            continue;
        }
        out.push_back(std::move(p));
    }
    return out;
}

std::string logo_fragment(const std::string &design) {
    std::string out = R"(#version 330 core
uniform vec4 logo_rect; // x, y, size in framebuffer pixels, y up
uniform float logo_px;  // one pixel in p units
out vec4 color;
float fill(float d) { return clamp(0.5 - d / logo_px, 0.0, 1.0); }
vec4 over(vec4 top, vec4 bottom) { return top + bottom * (1.0 - top.a); }
vec4 paint(vec3 c, float coverage) { return vec4(c * coverage, coverage); }
float sd_box(vec2 p, vec2 half_size, float r) {
  vec2 q = abs(p) - half_size + vec2(r);
  return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}
float sd_circle(vec2 p, float r) { return length(p) - r; }
// A regular polygon of n sides with circumradius r, a flat side at the top
// when `rot` is 0.
float sd_ngon(vec2 p, float n, float r, float rot) {
  float a = atan(p.x, p.y) + rot;
  float sector = 6.2831853 / n;
  float k = cos(floor(0.5 + a / sector) * sector - a) * length(p);
  return k - r * cos(sector * 0.5);
}
float sd_segment(vec2 p, vec2 a, vec2 b, float r) {
  vec2 pa = p - a, ba = b - a;
  float h = clamp(dot(pa, ba) / dot(ba, ba), 0.0, 1.0);
  return length(pa - ba * h) - r;
}
)";
    out += "#line 1\n";
    out += design;
    out += R"(
void main() {
  vec2 p = (gl_FragCoord.xy - logo_rect.xy) / logo_rect.z * 2.0 - 1.0;
  if (abs(p.x) > 1.0 || abs(p.y) > 1.0) discard;
  color = logo(p);
}
)";
    return out;
}

const char *builtin_logo_source() {
    return R"(// The Formwright mark: a rounded square and a bevelled
// octagonal ring; the experimental build adds a struck-through X.
// @param corner 0 0.6 0.22 "Corner" "Roundness of the square's corners"
// @param margin 0 0.3 0.12 "Margin" "Space between the square and the edge"
// @param ring 0.2 0.9 0.68 "Ring size" "Size of the octagonal ring"
// @param hole 0.1 0.8 0.42 "Hole" "Size of the hole in the ring"
// @param facets 0 1 0.35 "Facets" "Shading of the ring's faces; 0 is flat"
// @param x_on 0 1 0 "Experimental X" "1 strikes the mark through"
// @param x_width 0.04 0.3 0.13 "X width" "Thickness of the X's arms"
// @param x_reach 0.3 1 0.78 "X reach" "How far the X's arms extend"
// @param x_shadow 0 0.1 0.035 "X shadow" "Offset of the X's dark edge"
// @colour square #000000 "Square" "The square's colour"
// @colour ring_colour #C8C8C8 "Ring" "The ring's colour"
// @colour x_colour #FFFFFF "X" "The X's colour"
// @colour x_edge #3A0000 "X edge" "The X's dark edge"
uniform float corner, margin, ring, hole, facets, x_on, x_width, x_reach,
    x_shadow;
uniform vec3 square, ring_colour, x_colour, x_edge;

float x_mark(vec2 p) {
  float r = x_reach;
  return min(sd_segment(p, vec2(-r, -r), vec2(r, r), x_width * 0.5),
             sd_segment(p, vec2(-r, r), vec2(r, -r), x_width * 0.5));
}

vec4 logo(vec2 p) {
  float s = 1.0 - margin;
  vec4 out_colour = paint(square, fill(sd_box(p, vec2(s), corner * s)));
  // The ring: an octagon less a circle, each face shaded by its angle.
  float oct = sd_ngon(p, 8.0, ring, 3.14159265 / 8.0);
  float d = max(oct, -sd_circle(p, hole));
  float face = floor((atan(p.y, p.x) + 3.14159265) / 0.785398 + 0.5);
  float shade = 1.0 - facets * 0.25 * (0.5 + 0.5 * sin(face * 2.1));
  out_colour = over(paint(ring_colour * shade, fill(d)), out_colour);
  if (x_on > 0.5) {
    vec2 o = vec2(x_shadow, -x_shadow);
    out_colour = over(paint(x_edge, fill(x_mark(p - o))), out_colour);
    out_colour = over(paint(x_colour, fill(x_mark(p))), out_colour);
  }
  return out_colour;
}
)";
}

std::vector<std::uint8_t> ico_from_pngs(
    const std::vector<std::pair<int, std::vector<std::uint8_t>>> &pngs) {
    std::vector<std::uint8_t> out;
    const auto put16 = [&](std::uint32_t v) {
        out.push_back(static_cast<std::uint8_t>(v & 0xFF));
        out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    };
    const auto put32 = [&](std::uint32_t v) {
        put16(v & 0xFFFF);
        put16(v >> 16);
    };
    put16(0);
    put16(1); // icon
    put16(static_cast<std::uint32_t>(pngs.size()));
    auto offset = static_cast<std::uint32_t>(6 + 16 * pngs.size());
    for (const auto &[size, png] : pngs) {
        // 256 is written as 0.
        out.push_back(static_cast<std::uint8_t>(size >= 256 ? 0 : size));
        out.push_back(static_cast<std::uint8_t>(size >= 256 ? 0 : size));
        out.push_back(0); // no palette
        out.push_back(0);
        put16(1);  // planes
        put16(32); // bits per pixel
        put32(static_cast<std::uint32_t>(png.size()));
        put32(offset);
        offset += static_cast<std::uint32_t>(png.size());
    }
    for (const auto &[size, png] : pngs)
        out.insert(out.end(), png.begin(), png.end());
    return out;
}

} // namespace formwright_viewport
