#include "dcc/gpu_material_graph.hpp"

#include <GL/glew.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <numbers>
#include <set>
#include <stdexcept>
#include <vector>

namespace dcc {
namespace {

constexpr float kPi = std::numbers::pi_v<float>;

// Everything a node shader shares. The helpers are the CPU evaluator's,
// line for line: wrapped fetches, its bilinear convention (texel centres at
// (i + 0.5) / size), its integer hash and its smoothstep.
constexpr const char *kPrelude = R"(#version 330 core
uniform vec2 u_size;
uniform sampler2D in0;
uniform sampler2D in1;
uniform sampler2D in2;
uniform sampler2D in3;
layout(location = 0) out vec4 o;
vec2 uv() { return gl_FragCoord.xy / u_size; }
ivec2 texel() { return ivec2(gl_FragCoord.xy); }
int wrapi(int v, int n) { return v - n * int(floor(float(v) / float(n))); }
ivec2 wrap2(ivec2 p, ivec2 n) {
  return ivec2(wrapi(p.x, n.x), wrapi(p.y, n.y));
}
vec4 at(sampler2D s, ivec2 p) {
  return texelFetch(s, wrap2(p, textureSize(s, 0)), 0);
}
vec4 samp(sampler2D s, vec2 q) {
  ivec2 n = textureSize(s, 0);
  vec2 x = q * vec2(n) - 0.5;
  vec2 f = floor(x);
  vec2 t = x - f;
  ivec2 i = ivec2(f);
  vec4 a = at(s, i), b = at(s, i + ivec2(1, 0));
  vec4 d = at(s, i + ivec2(0, 1)), e = at(s, i + ivec2(1, 1));
  return (a + (b - a) * t.x) * (1.0 - t.y) + (d + (e - d) * t.x) * t.y;
}
float lum(vec4 c) { return 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b; }
vec4 gray(float v) { return vec4(v, v, v, 1.0); }
float clamp01(float v) { return clamp(v, 0.0, 1.0); }
float ss(float e0, float e1, float x) {
  float t = clamp01((x - e0) / max(e1 - e0, 1e-8));
  return t * t * (3.0 - 2.0 * t);
}
uint hash3(uint x, uint y, uint seed) {
  uint h = x * 0x8DA6B343u ^ y * 0xD8163841u ^ seed * 0xCB1AB31Fu;
  h ^= h >> 16u; h *= 0x7FEB352Du; h ^= h >> 15u; h *= 0x846CA68Bu;
  h ^= h >> 16u;
  return h;
}
float hash01(uint x, uint y, uint seed) {
  return float(hash3(x, y, seed) >> 8u) * (1.0 / 16777216.0);
}
vec2 slope(sampler2D g, ivec2 p) {
  vec2 n = vec2(textureSize(g, 0));
  return vec2((lum(at(g, p + ivec2(1, 0))) - lum(at(g, p - ivec2(1, 0)))) *
                  0.5 * n.x,
              (lum(at(g, p + ivec2(0, 1))) - lum(at(g, p - ivec2(0, 1)))) *
                  0.5 * n.y);
}
)";

struct ShaderSource {
    const char *name;
    const char *body;
};

// One body per pass. Uniforms are set by name from the node's parameters.
constexpr ShaderSource kShaders[] = {
    {"copy", "void main() { o = at(in0, texel()); }"},
    {"uniform", "uniform vec4 u_color; void main() { o = u_color; }"},
    {"white_noise", R"(uniform float u_scale; uniform uint u_seed;
void main() {
  vec2 q = uv();
  o = gray(hash01(uint(q.x * u_scale), uint(q.y * u_scale), u_seed));
})"},
    {"perlin", R"(uniform int u_scale; uniform int u_octaves;
uniform float u_persistence; uniform uint u_seed; uniform vec2 u_grad[256];
uniform bool u_clamp;
float corner(int cx, int cy, int p, uint seed, float dx, float dy) {
  vec2 g = u_grad[hash3(uint(wrapi(cx, p)), uint(wrapi(cy, p)), seed) & 255u];
  return g.x * dx + g.y * dy;
}
float perlin(float x, float y, int period, uint seed) {
  float fx = floor(x), fy = floor(y);
  int ix = int(fx), iy = int(fy);
  float tx = x - fx, ty = y - fy;
  float n00 = corner(ix, iy, period, seed, tx, ty);
  float n10 = corner(ix + 1, iy, period, seed, tx - 1.0, ty);
  float n01 = corner(ix, iy + 1, period, seed, tx, ty - 1.0);
  float n11 = corner(ix + 1, iy + 1, period, seed, tx - 1.0, ty - 1.0);
  float sx = tx * tx * tx * (tx * (tx * 6.0 - 15.0) + 10.0);
  float sy = ty * ty * ty * (ty * (ty * 6.0 - 15.0) + 10.0);
  float a = n00 + (n10 - n00) * sx;
  float b = n01 + (n11 - n01) * sx;
  return a + (b - a) * sy;
}
void main() {
  vec2 q = uv();
  float sum = 0.0, amp = 1.0, total = 0.0;
  int freq = u_scale;
  for (int k = 0; k < u_octaves; ++k) {
    sum += amp * perlin(q.x * float(freq), q.y * float(freq), freq,
                        u_seed + uint(k));
    total += amp;
    amp *= u_persistence;
    freq *= 2;
  }
  float v = 0.5 + 0.5 * sum / (total * 0.7071);
  o = gray(u_clamp ? clamp01(v) : v);
})"},
    {"minmax", R"(uniform bool u_first; uniform int u_block;
void main() {
  ivec2 n = textureSize(in0, 0);
  ivec2 base = texel() * u_block;
  float lo = 1e30, hi = -1e30;
  for (int y = 0; y < u_block; ++y)
    for (int x = 0; x < u_block; ++x) {
      ivec2 p = base + ivec2(x, y);
      if (p.x >= n.x || p.y >= n.y) continue;
      vec4 v = texelFetch(in0, p, 0);
      lo = min(lo, v.r);
      hi = max(hi, u_first ? v.r : v.g);
    }
  o = vec4(lo, hi, 0.0, 1.0);
})"},
    {"normalize", R"(void main() {
  vec4 range = texelFetch(in1, ivec2(0), 0);
  float v = at(in0, texel()).r;
  float span = range.g - range.r;
  o = gray(span < 1e-8 ? v : (v - range.r) / span);
})"},
    {"cells",
     R"(uniform int u_scale; uniform float u_jitter; uniform uint u_seed;
uniform int u_mode; uniform float u_edge;
void main() {
  vec2 q = uv();
  float x = q.x * float(u_scale), y = q.y * float(u_scale);
  int cx = int(floor(x)), cy = int(floor(y));
  float d1 = 1e9, d2 = 1e9;
  uint nx = 0u, ny = 0u;
  for (int oy = -1; oy <= 1; ++oy)
    for (int ox = -1; ox <= 1; ++ox) {
      uint hx = uint(wrapi(cx + ox, u_scale));
      uint hy = uint(wrapi(cy + oy, u_scale));
      float px = float(cx + ox) + 0.5 +
                 u_jitter * (hash01(hx, hy, u_seed) - 0.5);
      float py = float(cy + oy) + 0.5 +
                 u_jitter * (hash01(hx, hy, u_seed + 7919u) - 0.5);
      float d = length(vec2(px - x, py - y));
      if (d < d1) { d2 = d1; d1 = d; nx = hx; ny = hy; }
      else if (d < d2) d2 = d;
    }
  float v;
  if (u_mode == 0) v = d1;
  else if (u_mode == 1) v = d2 / 1.5;
  else if (u_mode == 2) v = d2 - d1;
  else if (u_mode == 3) v = hash01(nx, ny, u_seed + 104729u);
  else v = 1.0 - ss(0.0, u_edge, d2 - d1);
  o = gray(clamp01(v));
})"},
    {"gradient", R"(uniform float u_dx; uniform float u_dy; uniform int u_mode;
void main() {
  vec2 q = uv();
  float x = q.x - 0.5, y = q.y - 0.5;
  float along = clamp01((x * u_dx + y * u_dy) /
                        (abs(u_dx) * 0.5 + abs(u_dy) * 0.5) * 0.5 + 0.5);
  if (u_mode == 0) o = gray(along);
  else if (u_mode == 1) o = gray(1.0 - abs(2.0 * along - 1.0));
  else o = gray(clamp01(length(vec2(x, y)) * 2.0));
})"},
    {"tile",
     R"(uniform int u_columns; uniform int u_rows; uniform float u_offset;
uniform float u_gap; uniform float u_bevel; uniform float u_variation;
uniform uint u_seed; uniform int u_output;
void main() {
  vec2 q = uv();
  float cols = float(u_columns), rws = float(u_rows);
  float ry = q.y * rws;
  int row = int(floor(ry));
  float lv = ry - floor(ry);
  float rx = q.x * cols + float(row & 1) * u_offset;
  int col = int(floor(rx));
  float lu = rx - floor(rx);
  float dx = min(lu, 1.0 - lu) / cols;
  float dy = min(lv, 1.0 - lv) / rws;
  float d = min(dx, dy) - u_gap;
  float rnd = hash01(uint(wrapi(col, u_columns)), uint(wrapi(row, u_rows)),
                     u_seed);
  float shape = d <= 0.0 ? 0.0 : (u_bevel > 0.0 ? ss(0.0, u_bevel, d) : 1.0);
  float v;
  if (u_output == 0) v = shape * (1.0 - u_variation * rnd);
  else if (u_output == 1) v = d > 0.0 ? rnd : 0.0;
  else v = d > 0.0 ? 1.0 : 0.0;
  o = gray(v);
})"},
    {"checker", R"(uniform float u_tiles;
void main() {
  vec2 q = uv();
  int cx = int(q.x * u_tiles), cy = int(q.y * u_tiles);
  o = gray(((cx + cy) & 1) != 0 ? 1.0 : 0.0);
})"},
    {"shape", R"(uniform float u_tiles; uniform float u_r; uniform float u_aa;
uniform int u_kind;
void main() {
  vec2 q = uv();
  float x = fract(q.x * u_tiles) - 0.5, y = fract(q.y * u_tiles) - 0.5;
  float d = length(vec2(x, y));
  float v;
  if (u_kind == 0) v = 1.0 - ss(u_r - u_aa, u_r + u_aa, d);
  else if (u_kind == 1)
    v = 1.0 - ss(u_r - u_aa, u_r + u_aa, max(abs(x), abs(y)));
  else if (u_kind == 2) v = clamp01(1.0 - (d / u_r) * (d / u_r));
  else v = d < u_r ? exp(-4.0 * (d / u_r) * (d / u_r)) *
                         (1.0 - ss(u_r * 0.9, u_r, d)) : 0.0;
  o = gray(v);
})"},
    {"resample", "void main() { o = samp(in0, uv()); }"},
    {"levels",
     R"(uniform float u_il; uniform float u_span; uniform float u_gamma;
uniform float u_ol; uniform float u_oh;
float level(float x) {
  float t = clamp01((x - u_il) / u_span);
  t = t > 0.0 ? pow(t, 1.0 / u_gamma) : 0.0;
  return u_ol + t * (u_oh - u_ol);
}
void main() {
  vec4 c = at(in0, texel());
  o = vec4(level(c.r), level(c.g), level(c.b), c.a);
})"},
    {"invert", R"(void main() {
  vec4 c = at(in0, texel());
  o = vec4(1.0 - c.rgb, c.a);
})"},
    {"box", R"(uniform int u_radius; uniform bool u_horizontal;
void main() {
  ivec2 p = texel();
  ivec2 step = u_horizontal ? ivec2(1, 0) : ivec2(0, 1);
  vec4 sum = vec4(0.0);
  for (int k = -u_radius; k <= u_radius; ++k) sum += at(in0, p + step * k);
  o = sum * (1.0 / float(2 * u_radius + 1));
})"},
    {"sharpen", R"(uniform float u_amount;
void main() {
  vec4 c = at(in0, texel());
  o = c + u_amount * (c - at(in1, texel()));
})"},
    {"warp", R"(uniform float u_k;
void main() {
  vec2 d = slope(in1, texel()) * u_k;
  o = samp(in0, uv() + d);
})"},
    {"directional_warp", R"(uniform bool u_has_map; uniform vec2 u_dir;
uniform float u_k;
void main() {
  float amount = (u_has_map ? lum(at(in1, texel())) : 1.0) * u_k;
  o = samp(in0, uv() + u_dir * amount);
})"},
    {"slope_blur",
     R"(uniform float u_reach; uniform int u_samples; uniform int u_mode;
void main() {
  vec2 d = slope(in1, texel());
  float len = length(d);
  if (len > 1e-6) d /= len;
  vec4 acc = u_mode == 1 ? vec4(1e9) : u_mode == 2 ? vec4(-1e9) : vec4(0.0);
  for (int k = 0; k < u_samples; ++k) {
    float step = u_reach * float(k) / float(u_samples);
    vec4 v = samp(in0, uv() + d * step);
    acc = u_mode == 1 ? min(acc, v) : u_mode == 2 ? max(acc, v) : acc + v;
  }
  o = u_mode == 0 ? acc / float(u_samples) : acc;
})"},
    {"edge_detect", R"(uniform float u_w; uniform float u_k;
void main() {
  vec2 q = uv();
  vec2 du = vec2(u_w, 0.0), dv = vec2(0.0, u_w);
  float dx = lum(samp(in0, q + du)) - lum(samp(in0, q - du));
  float dy = lum(samp(in0, q + dv)) - lum(samp(in0, q - dv));
  o = gray(clamp01(length(vec2(dx, dy)) * u_k));
})"},
    {"histogram_scan", R"(uniform float u_low; uniform float u_width;
void main() {
  o = gray(clamp01((lum(at(in0, texel())) - u_low) / u_width));
})"},
    {"gradient_map", R"(uniform int u_count; uniform vec4 u_stops[32];
void main() {
  float x = lum(at(in0, texel()));
  vec3 c = u_stops[0].yzw;
  if (x >= u_stops[u_count - 1].x) {
    c = u_stops[u_count - 1].yzw;
  } else {
    for (int i = 0; i + 1 < u_count; ++i)
      if (x >= u_stops[i].x && x < u_stops[i + 1].x) {
        float f = (x - u_stops[i].x) /
                  max(u_stops[i + 1].x - u_stops[i].x, 1e-8);
        c = u_stops[i].yzw + (u_stops[i + 1].yzw - u_stops[i].yzw) * f;
        break;
      }
  }
  o = vec4(c, 1.0);
})"},
    {"hsl", R"(uniform float u_dh; uniform float u_ds; uniform float u_dl;
float hue_channel(float p, float q, float t) {
  t = fract(t);
  if (t < 1.0 / 6.0) return p + (q - p) * 6.0 * t;
  if (t < 0.5) return q;
  if (t < 2.0 / 3.0) return p + (q - p) * (2.0 / 3.0 - t) * 6.0;
  return p;
}
void main() {
  vec4 c = at(in0, texel());
  float r = clamp01(c.r), g = clamp01(c.g), b = clamp01(c.b);
  float mx = max(max(r, g), b), mn = min(min(r, g), b);
  float l = (mx + mn) * 0.5, h = 0.0, s = 0.0;
  if (mx - mn >= 1e-6) {
    float d = mx - mn;
    s = l > 0.5 ? d / (2.0 - mx - mn) : d / (mx + mn);
    if (mx == r) h = (g - b) / d + (g < b ? 6.0 : 0.0);
    else if (mx == g) h = (b - r) / d + 2.0;
    else h = (r - g) / d + 4.0;
    h /= 6.0;
  }
  h = fract(h + u_dh); s = clamp01(s + u_ds); l = clamp01(l + u_dl);
  vec3 rgb = vec3(l);
  if (s > 0.0) {
    float q = l < 0.5 ? l * (1.0 + s) : l + s - l * s;
    float p = 2.0 * l - q;
    rgb = vec3(hue_channel(p, q, h + 1.0 / 3.0), hue_channel(p, q, h),
               hue_channel(p, q, h - 1.0 / 3.0));
  }
  o = vec4(rgb, c.a);
})"},
    {"transform",
     R"(uniform float u_tiles; uniform float u_cos; uniform float u_sin;
uniform vec2 u_offset; uniform vec2 u_scale;
void main() {
  vec2 q = uv();
  float x = q.x - 0.5, y = q.y - 0.5;
  float su = (x * u_cos - y * u_sin) * u_tiles * u_scale.x + 0.5 - u_offset.x;
  float sv = (x * u_sin + y * u_cos) * u_tiles * u_scale.y + 0.5 - u_offset.y;
  o = samp(in0, vec2(su, sv));
})"},
    {"blend",
     R"(uniform bool u_has_bg; uniform bool u_has_mask; uniform int u_mode;
uniform float u_opacity; uniform bool u_color;
float mode(float b, float f) {
  const float e = 1e-4;
  if (u_mode == 0) return f;
  if (u_mode == 1) return b * f;
  if (u_mode == 2) return b + f;
  if (u_mode == 3) return b - f;
  if (u_mode == 4) return 1.0 - (1.0 - b) * (1.0 - f);
  float screen2 = 1.0 - 2.0 * (1.0 - b) * (1.0 - f);
  if (u_mode == 5) return b < 0.5 ? 2.0 * b * f : screen2;
  if (u_mode == 6) return (1.0 - 2.0 * f) * b * b + 2.0 * f * b;
  if (u_mode == 7) return f < 0.5 ? 2.0 * b * f : screen2;
  if (u_mode == 8) return min(b, f);
  if (u_mode == 9) return max(b, f);
  if (u_mode == 10) return abs(b - f);
  if (u_mode == 11) return b / max(f, e);
  if (u_mode == 12) return b / max(1.0 - f, e);
  if (u_mode == 13) return 1.0 - (1.0 - b) / max(f, e);
  return b + f - 1.0;
}
void main() {
  vec4 f = at(in0, texel());
  vec4 b = u_has_bg ? at(in1, texel()) : vec4(0.0, 0.0, 0.0, 1.0);
  float a = u_opacity * f.a;
  if (u_has_mask) a *= lum(at(in2, texel()));
  a = clamp01(a);
  vec3 rgb = vec3(clamp01(b.r * (1.0 - a) + mode(b.r, f.r) * a),
                  clamp01(b.g * (1.0 - a) + mode(b.g, f.g) * a),
                  clamp01(b.b * (1.0 - a) + mode(b.b, f.b) * a));
  o = vec4(rgb, u_color ? a + b.a * (1.0 - a) : 1.0);
})"},
    {"grayscale", "void main() { o = gray(lum(at(in0, texel()))); }"},
    {"channel", R"(uniform int u_channel;
void main() { o = gray(at(in0, texel())[u_channel]); })"},
    {"merge_rgba", R"(uniform bvec4 u_has;
void main() {
  ivec2 p = texel();
  o = vec4(u_has.x ? lum(at(in0, p)) : 0.0, u_has.y ? lum(at(in1, p)) : 0.0,
           u_has.z ? lum(at(in2, p)) : 0.0, u_has.w ? lum(at(in3, p)) : 1.0);
})"},
    {"normal_from_height", R"(uniform float u_k;
void main() {
  vec2 d = slope(in0, texel());
  float nx = -d.x * u_k, ny = -d.y * u_k;
  float len = sqrt(nx * nx + ny * ny + 1.0);
  o = vec4(0.5 + 0.5 * nx / len, 0.5 + 0.5 * ny / len, 0.5 + 0.5 / len, 1.0);
})"},
    {"curvature", R"(uniform float u_k;
void main() {
  ivec2 p = texel();
  o = gray(clamp01(0.5 + (lum(at(in0, p)) - lum(at(in1, p))) * u_k));
})"},
    {"ambient_occlusion", R"(uniform float u_r; uniform float u_k;
void main() {
  vec2 q = uv();
  float h = lum(samp(in0, q));
  float occlusion = 0.0;
  for (int i = 0; i < 12; ++i) {
    float a = float(i) * 3.14159265358979 / 6.0;
    vec2 dir = vec2(cos(a), sin(a)) * u_r;
    occlusion += max(0.0, lum(samp(in0, q + dir * 0.25)) - h);
    occlusion += max(0.0, lum(samp(in0, q + dir * 0.5)) - h);
    occlusion += max(0.0, lum(samp(in0, q + dir)) - h);
  }
  o = gray(clamp01(1.0 - u_k * occlusion / 36.0));
})"},
    {"color_match", R"(uniform vec3 u_colors[16]; uniform int u_count;
uniform float u_tolerance; uniform float u_softness;
void main() {
  vec3 c = at(in0, texel()).rgb;
  float nearest = 1e30;
  for (int i = 0; i < u_count; ++i)
    nearest = min(nearest, distance(c, u_colors[i]));
  o = gray(1.0 - ss(u_tolerance, u_tolerance + u_softness, nearest));
})"},
    {"threshold", R"(uniform float u_at;
void main() { o = gray(lum(at(in0, texel())) >= u_at ? 1.0 : 0.0); })"},
    {"quantize", R"(uniform float u_steps;
void main() {
  vec4 c = at(in0, texel());
  o = vec4(floor(clamp(c.rgb, 0.0, 1.0) * u_steps + 0.5) / u_steps, c.a);
})"},
    {"math", R"(uniform bool u_has_b; uniform float u_value; uniform int u_op;
uniform bool u_color;
float op(float l, float r) {
  if (u_op == 0) return l + r;
  if (u_op == 1) return l - r;
  if (u_op == 2) return l * r;
  if (u_op == 3) return l / (abs(r) < 1e-6 ? 1e-6 : r);
  if (u_op == 4) return min(l, r);
  if (u_op == 5) return max(l, r);
  if (l <= 0.0) return r > 0.0 ? 0.0 : 1.0;
  return pow(l, r);
}
void main() {
  vec4 a = at(in0, texel());
  vec4 b = u_has_b ? at(in1, texel()) : vec4(u_value);
  o = vec4(op(a.r, b.r), op(a.g, b.g), op(a.b, b.b), u_color ? a.a : 1.0);
})"},
};

GLuint compile(GLenum kind, const std::string &text) {
    const GLuint shader = glCreateShader(kind);
    const char *source = text.c_str();
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok == 0) {
        std::array<char, 4096> log{};
        glGetShaderInfoLog(shader, static_cast<GLsizei>(log.size()), nullptr,
                           log.data());
        glDeleteShader(shader);
        throw std::runtime_error(std::string("material shader: ") +
                                 log.data());
    }
    return shader;
}

constexpr const char *kVertex = R"(#version 330 core
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

std::uint32_t whole(float v, std::uint32_t lo = 1) {
    return std::max(lo, static_cast<std::uint32_t>(
                            std::lround(std::clamp(v, 0.F, 65536.F))));
}

int choice(const GraphNode &node, std::string_view param) {
    const auto &value = std::get<std::string>(material_param(node, param));
    const auto *spec = find_material_node_spec(node.type);
    for (const auto &p : spec->params)
        if (p.name == param)
            for (std::size_t i = 0; i < p.choices.size(); ++i)
                if (p.choices[i] == value)
                    return static_cast<int>(i);
    return 0;
}

} // namespace

struct GpuMaterialGraph::Impl {
    std::map<std::string, GLuint> programs;
    GLuint vertex{}, fbo{}, vao{};
    std::vector<std::pair<std::uint32_t, GLuint>> pool;
    GLuint program{};
    std::uint32_t size{};

    Impl() {
        vertex = compile(GL_VERTEX_SHADER, kVertex);
        glGenFramebuffers(1, &fbo);
        glGenVertexArrays(1, &vao);
    }
    ~Impl() {
        for (auto &[name, p] : programs)
            glDeleteProgram(p);
        for (auto &[s, t] : pool)
            glDeleteTextures(1, &t);
        glDeleteShader(vertex);
        glDeleteFramebuffers(1, &fbo);
        glDeleteVertexArrays(1, &vao);
    }
    Impl(const Impl &) = delete;
    Impl &operator=(const Impl &) = delete;

    GLuint use(const std::string &name) {
        auto it = programs.find(name);
        if (it == programs.end()) {
            const char *body = nullptr;
            for (const auto &shader : kShaders)
                if (name == shader.name)
                    body = shader.body;
            if (body == nullptr)
                throw std::runtime_error("no material shader " + name);
            const GLuint fragment = compile(
                GL_FRAGMENT_SHADER, std::string(kPrelude) + body + "\n");
            const GLuint p = glCreateProgram();
            glAttachShader(p, vertex);
            glAttachShader(p, fragment);
            glLinkProgram(p);
            glDeleteShader(fragment);
            GLint ok = 0;
            glGetProgramiv(p, GL_LINK_STATUS, &ok);
            if (ok == 0) {
                glDeleteProgram(p);
                throw std::runtime_error("material shader " + name +
                                         " did not link");
            }
            glUseProgram(p);
            const char *units[]{"in0", "in1", "in2", "in3"};
            for (GLint u = 0; u < 4; ++u)
                glUniform1i(glGetUniformLocation(p, units[u]), u);
            it = programs.emplace(name, p).first;
        }
        program = it->second;
        glUseProgram(program);
        return program;
    }
    GLint loc(const char *name) const {
        return glGetUniformLocation(program, name);
    }
    void set(const char *name, float v) const { glUniform1f(loc(name), v); }
    void seti(const char *name, int v) const { glUniform1i(loc(name), v); }
    void setu(const char *name, std::uint32_t v) const {
        glUniform1ui(loc(name), v);
    }

    GLuint acquire(std::uint32_t n) {
        for (auto it = pool.begin(); it != pool.end(); ++it)
            if (it->first == n) {
                const GLuint t = it->second;
                pool.erase(it);
                glBindTexture(GL_TEXTURE_2D, t);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                                GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
                return t;
            }
        GLuint t{};
        glGenTextures(1, &t);
        glBindTexture(GL_TEXTURE_2D, t);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, static_cast<GLsizei>(n),
                     static_cast<GLsizei>(n), 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        return t;
    }
    void give_back(std::uint32_t n, GLuint t) {
        if (t != 0)
            pool.emplace_back(n, t);
    }

    // Draws the bound program into a fresh n x n texture with `inputs` on
    // units 0-3.
    GLuint draw(std::uint32_t n, std::initializer_list<GLuint> inputs) {
        const GLuint target = acquire(n);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, target, 0);
        const GLenum buffer = GL_COLOR_ATTACHMENT0;
        glDrawBuffers(1, &buffer);
        glViewport(0, 0, static_cast<GLsizei>(n), static_cast<GLsizei>(n));
        glUniform2f(loc("u_size"), static_cast<float>(n),
                    static_cast<float>(n));
        GLint unit = 0;
        for (const GLuint t : inputs) {
            glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + unit++));
            glBindTexture(GL_TEXTURE_2D, t);
        }
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glActiveTexture(GL_TEXTURE0);
        return target;
    }

    // The CPU blur: three box passes each way, `radius` texels each side.
    GLuint blur(GLuint source, float radius_fraction) {
        const float px = radius_fraction * static_cast<float>(size);
        const auto r = static_cast<int>(std::lround(px / 1.7F));
        use("copy");
        GLuint current = draw(size, {source});
        if (r < 1)
            return current;
        for (int pass = 0; pass < 6; ++pass) {
            use("box");
            seti("u_radius", r);
            seti("u_horizontal", pass % 2 == 0 ? 1 : 0);
            const GLuint next = draw(size, {current});
            give_back(size, current);
            current = next;
        }
        return current;
    }

    GLuint upload(const GraphImage &image) {
        std::vector<float> rgba(image.texels() * 4);
        for (std::size_t t = 0; t < image.texels(); ++t) {
            const auto c =
                image.rgba(static_cast<std::int64_t>(t % image.width),
                           static_cast<std::int64_t>(t / image.width));
            std::copy(c.begin(), c.end(),
                      rgba.begin() + static_cast<std::ptrdiff_t>(t * 4));
        }
        GLuint t{};
        glGenTextures(1, &t);
        glBindTexture(GL_TEXTURE_2D, t);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F,
                     static_cast<GLsizei>(image.width),
                     static_cast<GLsizei>(image.height), 0, GL_RGBA, GL_FLOAT,
                     rgba.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        return t;
    }

    struct Result {
        GLuint texture{};
        std::uint32_t channels{1};
    };

    Result compute(const GraphNode &n,
                   const std::map<std::string, Result> &done,
                   const GraphInputs &inputs) {
        const auto port = [&](const char *name) -> const Result * {
            const auto it = n.inputs.find(name);
            return it == n.inputs.end() ? nullptr : &done.at(it->second);
        };
        const auto need = [&](const char *name) -> const Result & {
            const Result *r = port(name);
            if (r == nullptr)
                throw std::invalid_argument("material node '" + n.id + "' (" +
                                            n.type + "): input '" + name +
                                            "' is not connected");
            return *r;
        };
        const auto num = [&](std::string_view p) {
            return std::get<float>(material_param(n, p));
        };
        const auto list =
            [&](std::string_view p) -> const std::vector<float> & {
            return std::get<std::vector<float>>(material_param(n, p));
        };
        const auto seed = [&] {
            return static_cast<std::uint32_t>(
                static_cast<std::int64_t>(num("seed")));
        };
        const std::string &type = n.type;
        const std::uint32_t s = size;
        if (type == "uniform") {
            const auto &c = list("color");
            if (c.size() != 1 && c.size() != 3 && c.size() != 4)
                throw std::invalid_argument("material node '" + n.id +
                                            "' (uniform): color needs 1, 3 "
                                            "or 4 values");
            use("uniform");
            const bool g = c.size() == 1;
            glUniform4f(loc("u_color"), c[0], g ? c[0] : c[1], g ? c[0] : c[2],
                        c.size() == 4 ? c[3] : 1.F);
            return {draw(s, {}), g ? 1U : 4U};
        }
        if (type == "white_noise") {
            use("white_noise");
            set("u_scale", static_cast<float>(whole(num("scale"))));
            setu("u_seed", seed());
            return {draw(s, {}), 1};
        }
        if (type == "perlin_noise") {
            use("perlin");
            seti("u_scale", static_cast<int>(whole(num("scale"))));
            seti("u_octaves",
                 static_cast<int>(std::clamp(whole(num("octaves")), 1U, 12U)));
            set("u_persistence", num("persistence"));
            setu("u_seed", seed());
            std::array<float, 512> gradients{};
            for (std::size_t i = 0; i < 256; ++i) {
                const float a = 2.F * kPi * static_cast<float>(i) / 256.F;
                gradients[i * 2] = std::cos(a);
                gradients[i * 2 + 1] = std::sin(a);
            }
            glUniform2fv(loc("u_grad"), 256, gradients.data());
            const bool normalize = num("normalize") != 0.F;
            seti("u_clamp", normalize ? 0 : 1);
            const GLuint raw = draw(s, {});
            if (!normalize)
                return {raw, 1};
            // Min and max by 8x8 reductions down to one texel.
            GLuint level = raw;
            std::uint32_t extent = s;
            bool first = true;
            std::vector<std::pair<std::uint32_t, GLuint>> chain;
            while (extent > 1 || first) {
                const std::uint32_t next = std::max(1U, (extent + 7) / 8);
                use("minmax");
                seti("u_first", first ? 1 : 0);
                seti("u_block", 8);
                const GLuint reduced = draw(next, {level});
                chain.emplace_back(next, reduced);
                level = reduced;
                extent = next;
                first = false;
            }
            use("normalize");
            const GLuint out = draw(s, {raw, level});
            give_back(s, raw);
            for (auto &[e, t] : chain)
                give_back(e, t);
            return {out, 1};
        }
        if (type == "cells") {
            use("cells");
            seti("u_scale", static_cast<int>(whole(num("scale"))));
            set("u_jitter", std::clamp(num("jitter"), 0.F, 1.F));
            setu("u_seed", seed());
            seti("u_mode", choice(n, "mode"));
            set("u_edge", std::max(num("edge_width"), 1e-4F));
            return {draw(s, {}), 1};
        }
        if (type == "gradient") {
            use("gradient");
            const float a = num("angle") * kPi / 180.F;
            set("u_dx", std::cos(a));
            set("u_dy", std::sin(a));
            seti("u_mode", choice(n, "mode"));
            return {draw(s, {}), 1};
        }
        if (type == "tile") {
            use("tile");
            seti("u_columns", static_cast<int>(whole(num("columns"))));
            seti("u_rows", static_cast<int>(whole(num("rows"))));
            set("u_offset", num("offset"));
            set("u_gap", std::max(num("gap"), 0.F) * 0.5F);
            set("u_bevel", std::max(num("bevel"), 0.F));
            set("u_variation", std::clamp(num("height_variation"), 0.F, 1.F));
            setu("u_seed", seed());
            seti("u_output", choice(n, "output"));
            return {draw(s, {}), 1};
        }
        if (type == "checker") {
            use("checker");
            set("u_tiles", static_cast<float>(whole(num("tiles"))));
            return {draw(s, {}), 1};
        }
        if (type == "shape") {
            use("shape");
            const float tiles = std::max(num("tiles"), 1e-3F);
            set("u_tiles", tiles);
            set("u_r", std::max(num("size"), 1e-4F) * 0.5F);
            set("u_aa", 1.F / (static_cast<float>(s) / tiles));
            seti("u_kind", choice(n, "kind"));
            return {draw(s, {}), 1};
        }
        if (type == "input") {
            const auto it =
                inputs.find(std::get<std::string>(material_param(n, "name")));
            if (it == inputs.end() || it->second.pixels.empty()) {
                use("uniform");
                const float v = num("default");
                glUniform4f(loc("u_color"), v, v, v, 1.F);
                return {draw(s, {}), 1};
            }
            const GLuint source = upload(it->second);
            use(it->second.width == s && it->second.height == s ? "copy"
                                                                : "resample");
            const GLuint out = draw(s, {source});
            glDeleteTextures(1, &source);
            return {out, it->second.channels};
        }
        if (type == "levels") {
            const auto &in = need("input");
            use("levels");
            const float il = num("in_low"), ih = num("in_high");
            set("u_il", il);
            set("u_span", std::abs(ih - il) < 1e-6F ? 1e-6F : ih - il);
            set("u_gamma", std::max(num("gamma"), 1e-3F));
            set("u_ol", num("out_low"));
            set("u_oh", num("out_high"));
            return {draw(s, {in.texture}), in.channels};
        }
        if (type == "invert") {
            const auto &in = need("input");
            use("invert");
            return {draw(s, {in.texture}), in.channels};
        }
        if (type == "blur") {
            const auto &in = need("input");
            return {blur(in.texture, num("radius")), in.channels};
        }
        if (type == "sharpen") {
            const auto &in = need("input");
            const GLuint soft = blur(in.texture, num("radius"));
            use("sharpen");
            set("u_amount", num("amount"));
            const GLuint out = draw(s, {in.texture, soft});
            give_back(s, soft);
            return {out, in.channels};
        }
        if (type == "warp") {
            const auto &in = need("input");
            const auto &g = need("gradient");
            use("warp");
            set("u_k", num("intensity") * 0.01F);
            return {draw(s, {in.texture, g.texture}), in.channels};
        }
        if (type == "directional_warp") {
            const auto &in = need("input");
            const Result *m = port("intensity_map");
            use("directional_warp");
            const float a = num("angle") * kPi / 180.F;
            seti("u_has_map", m != nullptr ? 1 : 0);
            glUniform2f(loc("u_dir"), std::cos(a), std::sin(a));
            set("u_k", num("intensity"));
            return {
                draw(s, {in.texture, m != nullptr ? m->texture : in.texture}),
                in.channels};
        }
        if (type == "slope_blur") {
            const auto &in = need("input");
            const auto &g = need("slope");
            use("slope_blur");
            set("u_reach", num("intensity"));
            seti("u_samples",
                 static_cast<int>(std::clamp(whole(num("samples")), 1U, 64U)));
            seti("u_mode", choice(n, "mode"));
            return {draw(s, {in.texture, g.texture}), in.channels};
        }
        if (type == "edge_detect") {
            const auto &in = need("input");
            use("edge_detect");
            set("u_w", std::max(num("width"), 0.5F / static_cast<float>(s)));
            set("u_k", num("contrast"));
            return {draw(s, {in.texture}), 1};
        }
        if (type == "histogram_scan") {
            const auto &in = need("input");
            use("histogram_scan");
            const float width =
                std::max(1.F - std::clamp(num("contrast"), 0.F, 1.F), 1e-4F);
            set("u_low",
                (1.F - std::clamp(num("position"), 0.F, 1.F)) * (1.F + width) -
                    width);
            set("u_width", width);
            return {draw(s, {in.texture}), 1};
        }
        if (type == "gradient_map") {
            const auto &stops = list("stops");
            if (stops.size() < 4 || stops.size() % 4 != 0 ||
                stops.size() > 4 * 32)
                throw std::invalid_argument("material node '" + n.id +
                                            "' (gradient_map): stops need "
                                            "position, r, g, b per stop, at "
                                            "most 32");
            std::vector<std::array<float, 4>> sorted;
            for (std::size_t i = 0; i < stops.size(); i += 4)
                sorted.push_back(
                    {stops[i], stops[i + 1], stops[i + 2], stops[i + 3]});
            std::ranges::stable_sort(sorted, {},
                                     [](const auto &stop) { return stop[0]; });
            const auto &in = need("input");
            use("gradient_map");
            seti("u_count", static_cast<int>(sorted.size()));
            glUniform4fv(loc("u_stops"), static_cast<GLsizei>(sorted.size()),
                         sorted.front().data());
            return {draw(s, {in.texture}), 4};
        }
        if (type == "hsl") {
            const auto &in = need("input");
            use("hsl");
            set("u_dh", num("hue"));
            set("u_ds", num("saturation"));
            set("u_dl", num("lightness"));
            return {draw(s, {in.texture}), 4};
        }
        if (type == "transform") {
            const auto &in = need("input");
            use("transform");
            const float a = -num("rotation") * kPi / 180.F;
            const auto &offset = list("offset");
            const auto &stretch = list("scale");
            const float ku = stretch.empty() ? 1.F : stretch[0];
            set("u_tiles", num("tiles"));
            set("u_cos", std::cos(a));
            set("u_sin", std::sin(a));
            glUniform2f(loc("u_offset"), offset.empty() ? 0.F : offset[0],
                        offset.size() < 2 ? 0.F : offset[1]);
            glUniform2f(loc("u_scale"), ku,
                        stretch.size() < 2 ? ku : stretch[1]);
            return {draw(s, {in.texture}), in.channels};
        }
        if (type == "blend") {
            const Result *fg = port("foreground");
            const Result *bg = port("background");
            const Result *mask = port("mask");
            if (fg == nullptr) {
                if (bg != nullptr) {
                    use("copy");
                    return {draw(s, {bg->texture}), bg->channels};
                }
                use("uniform");
                glUniform4f(loc("u_color"), 0.F, 0.F, 0.F, 1.F);
                return {draw(s, {}), 1};
            }
            const std::uint32_t c =
                std::max(fg->channels, bg != nullptr ? bg->channels : 1U);
            use("blend");
            seti("u_has_bg", bg != nullptr ? 1 : 0);
            seti("u_has_mask", mask != nullptr ? 1 : 0);
            seti("u_mode", choice(n, "mode"));
            set("u_opacity", num("opacity"));
            seti("u_color", c == 4 ? 1 : 0);
            return {draw(s, {fg->texture,
                             bg != nullptr ? bg->texture : fg->texture,
                             mask != nullptr ? mask->texture : fg->texture}),
                    c};
        }
        if (type == "grayscale") {
            use("grayscale");
            return {draw(s, {need("input").texture}), 1};
        }
        if (type == "channel") {
            use("channel");
            seti("u_channel", static_cast<int>(std::clamp(
                                  std::lround(num("channel")), 0L, 3L)));
            return {draw(s, {need("input").texture}), 1};
        }
        if (type == "merge_rgba") {
            const Result *r = port("r"), *g = port("g"), *b = port("b"),
                         *a = port("a");
            use("merge_rgba");
            glUniform4i(loc("u_has"), r != nullptr, g != nullptr, b != nullptr,
                        a != nullptr);
            GLuint any = 0;
            for (const Result *x : {r, g, b, a})
                if (x != nullptr)
                    any = x->texture;
            const auto tex = [&](const Result *x) {
                return x != nullptr ? x->texture : any;
            };
            if (any == 0) {
                use("uniform");
                glUniform4f(loc("u_color"), 0.F, 0.F, 0.F, 1.F);
                return {draw(s, {}), 4};
            }
            return {draw(s, {tex(r), tex(g), tex(b), tex(a)}), 4};
        }
        if (type == "normal_from_height") {
            use("normal_from_height");
            set("u_k", num("intensity"));
            return {draw(s, {need("input").texture}), 4};
        }
        if (type == "curvature") {
            const auto &in = need("input");
            const GLuint around =
                blur(in.texture,
                     std::max(num("radius"), 1.F / static_cast<float>(s)));
            use("curvature");
            set("u_k", num("intensity"));
            const GLuint out = draw(s, {in.texture, around});
            give_back(s, around);
            return {out, 1};
        }
        if (type == "ambient_occlusion") {
            use("ambient_occlusion");
            set("u_r", std::max(num("radius"), 1.F / static_cast<float>(s)));
            set("u_k", num("intensity"));
            return {draw(s, {need("input").texture}), 1};
        }
        if (type == "color_match") {
            const auto &colors = list("colors");
            if (colors.size() % 3 != 0 || colors.size() > kColorMatchLimit * 3)
                throw std::invalid_argument(
                    "material node '" + n.id +
                    "' (color_match): colors needs whole RGB triples, at "
                    "most 16");
            use("color_match");
            if (!colors.empty())
                glUniform3fv(loc("u_colors"),
                             static_cast<GLsizei>(colors.size() / 3),
                             colors.data());
            seti("u_count", static_cast<int>(colors.size() / 3));
            set("u_tolerance", std::max(num("tolerance"), 0.F));
            set("u_softness", std::max(num("softness"), 1e-4F));
            return {draw(s, {need("input").texture}), 1};
        }
        if (type == "threshold") {
            use("threshold");
            set("u_at", num("value"));
            return {draw(s, {need("input").texture}), 1};
        }
        if (type == "quantize") {
            const auto &in = need("input");
            use("quantize");
            set("u_steps",
                static_cast<float>(std::max(2U, whole(num("steps"))) - 1));
            return {draw(s, {in.texture}), in.channels};
        }
        if (type == "math") {
            const auto &a = need("a");
            const Result *b = port("b");
            const std::uint32_t c =
                b == nullptr ? a.channels : std::max(a.channels, b->channels);
            use("math");
            seti("u_has_b", b != nullptr ? 1 : 0);
            set("u_value", num("value"));
            seti("u_op", choice(n, "op"));
            seti("u_color", c == 4 ? 1 : 0);
            return {
                draw(s, {a.texture, b != nullptr ? b->texture : a.texture}),
                c};
        }
        throw std::invalid_argument("material node '" + n.id + "' (" + type +
                                    "): no GPU implementation");
    }

    std::map<std::string, Result> run(const MaterialGraph &graph,
                                      const std::set<std::string> &wanted,
                                      const GraphInputs &inputs) {
        std::vector<const GraphNode *> order;
        std::set<std::string> seen;
        std::function<void(const GraphNode &)> visit =
            [&](const GraphNode &n) {
                if (!seen.insert(n.id).second)
                    return;
                for (const auto &[port, source] : n.inputs)
                    visit(*graph.find(source));
                order.push_back(&n);
            };
        for (const auto &id : wanted)
            visit(*graph.find(id));
        std::map<std::string, std::size_t> uses;
        for (const auto *n : order)
            for (const auto &[port, source] : n->inputs)
                ++uses[source];
        // GL state the passes assume, restored for the caller afterwards.
        GLint previous_fbo = 0, previous_program = 0;
        GLint previous_viewport[4]{};
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous_fbo);
        glGetIntegerv(GL_CURRENT_PROGRAM, &previous_program);
        glGetIntegerv(GL_VIEWPORT, previous_viewport);
        const GLboolean depth = glIsEnabled(GL_DEPTH_TEST);
        const GLboolean blend = glIsEnabled(GL_BLEND);
        const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
        glBindVertexArray(vao);
        std::map<std::string, Result> done;
        try {
            for (const auto *n : order) {
                done[n->id] = compute(*n, done, inputs);
                for (const auto &[port, source] : n->inputs)
                    if (--uses[source] == 0 && !wanted.contains(source)) {
                        give_back(size, done[source].texture);
                        done.erase(source);
                    }
            }
        } catch (...) {
            for (auto &[id, r] : done)
                give_back(size, r.texture);
            throw;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previous_fbo));
        glUseProgram(static_cast<GLuint>(previous_program));
        glViewport(previous_viewport[0], previous_viewport[1],
                   previous_viewport[2], previous_viewport[3]);
        if (depth != 0)
            glEnable(GL_DEPTH_TEST);
        if (blend != 0)
            glEnable(GL_BLEND);
        if (scissor != 0)
            glEnable(GL_SCISSOR_TEST);
        std::map<std::string, Result> result;
        for (const auto &id : wanted)
            result[id] = done.at(id);
        return result;
    }
};

GpuMaterialGraph::GpuMaterialGraph() : impl_(std::make_unique<Impl>()) {}
GpuMaterialGraph::~GpuMaterialGraph() = default;

std::map<std::string, GpuGraphTexture>
GpuMaterialGraph::render(const MaterialGraph &graph, std::uint32_t size,
                         const GraphInputs &inputs) {
    if (size == 0 || size > 8192)
        throw std::invalid_argument("material size must be 1..8192");
    validate_material_graph(graph);
    std::set<std::string> wanted;
    for (const auto &[name, node] : graph.outputs)
        wanted.insert(node);
    impl_->size = size;
    auto images = impl_->run(graph, wanted, inputs);
    // Two outputs naming one node each get a texture of their own, so each
    // can be released independently.
    std::map<std::string, GpuGraphTexture> result;
    std::set<std::string> handed;
    for (const auto &[name, node] : graph.outputs) {
        const auto &r = images.at(node);
        GLuint texture = r.texture;
        if (!handed.insert(node).second) {
            impl_->use("copy");
            glBindVertexArray(impl_->vao);
            texture = impl_->draw(size, {r.texture});
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
        }
        result[name] = {texture, size, r.channels};
    }
    return result;
}

GpuGraphTexture GpuMaterialGraph::render_node(const MaterialGraph &graph,
                                              std::string_view node,
                                              std::uint32_t size,
                                              const GraphInputs &inputs) {
    if (size == 0 || size > 8192)
        throw std::invalid_argument("material size must be 1..8192");
    validate_material_graph(graph);
    if (graph.find(node) == nullptr)
        throw std::invalid_argument("no material node '" + std::string(node) +
                                    "'");
    impl_->size = size;
    const std::string id(node);
    const auto r = impl_->run(graph, {id}, inputs).at(id);
    return {r.texture, size, r.channels};
}

void GpuMaterialGraph::release(GpuGraphTexture &texture) {
    impl_->give_back(texture.size, texture.texture);
    texture = {};
}

void GpuMaterialGraph::release(std::map<std::string, GpuGraphTexture> &all) {
    for (auto &[name, texture] : all)
        release(texture);
    all.clear();
}

GraphImage GpuMaterialGraph::read(const GpuGraphTexture &texture) {
    std::vector<float> rgba(static_cast<std::size_t>(texture.size) *
                            texture.size * 4);
    glBindTexture(GL_TEXTURE_2D, texture.texture);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, rgba.data());
    GraphImage image(texture.size, texture.size, texture.channels);
    for (std::size_t t = 0; t < image.texels(); ++t) {
        if (texture.channels == 1)
            image.pixels[t] = rgba[t * 4];
        else
            std::copy_n(rgba.begin() + static_cast<std::ptrdiff_t>(t * 4), 4,
                        image.pixels.begin() +
                            static_cast<std::ptrdiff_t>(t * 4));
    }
    return image;
}

} // namespace dcc
