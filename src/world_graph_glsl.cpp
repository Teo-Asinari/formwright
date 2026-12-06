// The world graph as GLSL: each node's CPU code (world_graph.cpp) ported to
// a library function, and the graph written out as one function calling
// them in order. Parameters are read from a uniform array, so a slider
// moves the sky without a new shader; only a changed graph -- nodes, links,
// blends, ramp stops -- is a new one. The CPU and GLSL nodes must agree, so
// a change to a node changes both.

#include "world_graph_node.hpp"

#include "dcc/realtime_render.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>

namespace dcc::world {

namespace {

constexpr auto kLibrary =
    R"GLSL(
uniform sampler2D world_perm;
const float W_PI = 3.14159265;
const float W_DEG = W_PI / 180.0;

vec3 w_toward(float elevation, float azimuth) {
  float e = elevation * W_DEG, a = azimuth * W_DEG;
  return vec3(cos(e) * sin(a), sin(e), -cos(e) * cos(a));
}
vec3 w_turn(vec3 d, vec3 axis, float angle) {
  float c = cos(angle), s = sin(angle);
  return d * c + cross(axis, d) * s + axis * (dot(axis, d) * (1.0 - c));
}

// Improved Perlin noise over a permutation row of world_perm.
int w_perm(int row, int i) {
  return int(texelFetch(world_perm, ivec2(i & 255, row), 0).r);
}
float w_fade(float t) { return t * t * t * (t * (t * 6.0 - 15.0) + 10.0); }
float w_grad(int hash, vec3 d) {
  int h = hash & 15;
  float u = h < 8 ? d.x : d.y;
  float v = h < 4 ? d.y : (h == 12 || h == 14 ? d.x : d.z);
  return ((h & 1) == 0 ? u : -u) + ((h & 2) == 0 ? v : -v);
}
float w_noise(int row, vec3 p) {
  vec3 fl = floor(p);
  ivec3 i = ivec3(fl) & 255;
  vec3 f = p - fl;
  vec3 w = vec3(w_fade(f.x), w_fade(f.y), w_fade(f.z));
  int a = w_perm(row, i.x), b = w_perm(row, i.x + 1);
  int aa = w_perm(row, a + i.y), ab = w_perm(row, a + i.y + 1);
  int ba = w_perm(row, b + i.y), bb = w_perm(row, b + i.y + 1);
  float c000 = w_grad(w_perm(row, aa + i.z), f);
  float c100 = w_grad(w_perm(row, ba + i.z), f - vec3(1, 0, 0));
  float c010 = w_grad(w_perm(row, ab + i.z), f - vec3(0, 1, 0));
  float c110 = w_grad(w_perm(row, bb + i.z), f - vec3(1, 1, 0));
  float c001 = w_grad(w_perm(row, aa + i.z + 1), f - vec3(0, 0, 1));
  float c101 = w_grad(w_perm(row, ba + i.z + 1), f - vec3(1, 0, 1));
  float c011 = w_grad(w_perm(row, ab + i.z + 1), f - vec3(0, 1, 1));
  float c111 = w_grad(w_perm(row, bb + i.z + 1), f - vec3(1, 1, 1));
  return mix(mix(mix(c000, c100, w.x), mix(c010, c110, w.x), w.y),
             mix(mix(c001, c101, w.x), mix(c011, c111, w.x), w.y), w.z);
}
float w_fbm(int row, vec3 p, int octaves, float rough) {
  float sum = 0.0, amp = 1.0, norm = 0.0;
  for (int o = 0; o < 12; ++o) {
    if (o >= octaves) break;
    sum += amp * w_noise(row, p);
    norm += amp;
    amp *= rough;
    p = p * 2.0 + vec3(17.1, 3.7, 11.3);
  }
  return clamp(0.5 + 0.5 * sum / max(norm, 1e-6), 0.0, 1.0);
}

uint w_hash3(ivec3 c, uint seed) {
  uint h = uint(c.x) * 73856093u ^ uint(c.y) * 19349663u ^
           uint(c.z) * 83492791u ^ seed * 2654435761u;
  h ^= h >> 13u;
  h *= 1274126177u;
  return h ^ (h >> 16u);
}
float w_unit(uint h) { return float(h & 0xFFFFFFu) / 16777215.0; }

// --- sky: single scattering (Nishita) ---------------------------------
const float W_EARTH = 6360e3, W_TOP = 6420e3;
float w_reach(vec3 p, vec3 d, float radius) {
  float b = dot(p, d);
  float c = dot(p, p) - radius * radius;
  float disc = b * b - c;
  if (disc < 0.0) return -1.0;
  float root = sqrt(disc);
  return -b - root > 0.0 ? -b - root : -b + root;
}
bool w_to_sun(vec3 p, vec3 sun, out vec2 depth) {
  depth = vec2(0.0);
  if (w_reach(p, sun, W_EARTH) > 0.0 && dot(p, sun) < 0.0) return false;
  float len = w_reach(p, sun, W_TOP);
  for (int i = 0; i < 8; ++i) {
    vec3 q = p + sun * ((float(i) + 0.5) * len / 8.0);
    float h = length(q) - W_EARTH;
    depth += vec2(exp(-h / 8000.0), exp(-h / 1200.0)) * len / 8.0;
  }
  return true;
}
vec3 w_sky(vec3 d, vec3 sun, float air, float dust, float altitude,
           float intensity, vec3 ground, float disc) {
  vec3 beta_r = vec3(5.8e-6, 13.5e-6, 33.1e-6) * air;
  float beta_m = 21e-6 * dust;
  vec3 origin = vec3(0.0, W_EARTH + altitude, 0.0);
  float hit = w_reach(origin, d, W_EARTH);
  float len = hit > 0.0 && d.y < 0.0 ? hit : w_reach(origin, d, W_TOP);
  vec3 sum_r = vec3(0.0), sum_m = vec3(0.0);
  vec2 depth = vec2(0.0);
  for (int i = 0; i < 16; ++i) {
    vec3 p = origin + d * ((float(i) + 0.5) * len / 16.0);
    float h = length(p) - W_EARTH;
    float hr = exp(-h / 8000.0) * len / 16.0;
    float hm = exp(-h / 1200.0) * len / 16.0;
    depth += vec2(hr, hm);
    vec2 light;
    if (!w_to_sun(p, sun, light)) continue;
    vec3 a = exp(-(beta_r * (depth.x + light.x) +
                   beta_m * 1.1 * (depth.y + light.y)));
    sum_r += a * hr;
    sum_m += a * hm;
  }
  float mu = dot(d, sun);
  float phase_r = 3.0 / (16.0 * W_PI) * (1.0 + mu * mu);
  const float g = 0.76;
  float phase_m = 3.0 / (8.0 * W_PI) * ((1.0 - g * g) * (1.0 + mu * mu)) /
                  ((2.0 + g * g) * pow(1.0 + g * g - 2.0 * g * mu, 1.5));
  vec3 c = intensity * (sum_r * beta_r * phase_r + sum_m * beta_m * phase_m);
  if (d.y < 0.0) {
    float lit = max(sun.y, 0.0) * intensity * 0.05 + 0.15;
    c += ground * lit * min(1.0, -d.y * 8.0);
  } else if (dot(d, sun) > disc) {
    vec2 light;
    if (w_to_sun(vec3(0.0, W_EARTH + 200.0, 0.0), sun, light))
      c += intensity * 2000.0 *
           exp(-(vec3(5.8e-6, 13.5e-6, 33.1e-6) * air * light.x +
                 21e-6 * dust * light.y));
  }
  return c;
}

vec3 w_gradient(vec3 d, vec3 zenith, vec3 horizon, vec3 ground, float sharp) {
  vec3 far = d.y >= 0.0 ? zenith : ground;
  return mix(horizon, far, pow(abs(d.y), sharp));
}

float w_noise_node(int row, vec3 d, float scale, int detail, float rough,
                   float warp, float billow) {
  vec3 p = d * scale;
  if (warp > 0.0)
    p = vec3(p.x + warp * w_noise(row, p.yzx),
             p.y + warp * w_noise(row, p.zxy),
             p.z);
  float v = w_fbm(row, p, detail, rough);
  return v + (1.0 - abs(2.0 * v - 1.0) - v) * billow;
}

float w_voronoi(vec3 d, float scale, uint seed) {
  vec3 p = d * scale;
  ivec3 c = ivec3(floor(p));
  float best = 9.0;
  for (int k = 0; k < 27; ++k) {
    ivec3 q = c + ivec3(k % 3 - 1, (k / 3) % 3 - 1, k / 9 - 1);
    uint h = w_hash3(q, seed);
    vec3 site = vec3(q) + vec3(w_unit(h), w_unit(h >> 3u ^ 0x5bd1e995u),
                               w_unit(h * 2654435761u));
    vec3 o = p - site;
    best = min(best, dot(o, o));
  }
  return clamp(sqrt(best), 0.0, 1.0);
}
)GLSL"
    // MSVC takes no string literal over 16 KB: the library is written in
    // pieces, which the compiler joins.
    R"GLSL(
// The nearest point itself, in the scaled coordinates: its cell is
// floor() of it.
vec3 w_voronoi_site(vec3 d, float scale, uint seed) {
  vec3 p = d * scale;
  ivec3 c = ivec3(floor(p));
  float best = 9.0;
  vec3 nearest = vec3(0.0);
  for (int k = 0; k < 27; ++k) {
    ivec3 q = c + ivec3(k % 3 - 1, (k / 3) % 3 - 1, k / 9 - 1);
    uint h = w_hash3(q, seed);
    vec3 site = vec3(q) + vec3(w_unit(h), w_unit(h >> 3u ^ 0x5bd1e995u),
                               w_unit(h * 2654435761u));
    vec3 o = p - site;
    if (dot(o, o) < best) {
      best = dot(o, o);
      nearest = site;
    }
  }
  return nearest;
}
vec3 w_cell_color(vec3 site, uint seed) {
  uint h = w_hash3(ivec3(floor(site)), seed ^ 0x9e3779b9u);
  return vec3(w_unit(h), w_unit(h >> 8u), w_unit(h >> 16u));
}

// Blender's conversions into a Value socket.
float w_lum(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
float w_avg(vec3 v) { return (v.x + v.y + v.z) / 3.0; }

// Fixed directions and angular radii, shared with the CPU evaluator.
// Broaden subpixel stars for antialiasing while preserving their energy.
vec3 w_stars(vec3 under, vec3 d, float density, float bright, float size,
             uint seed, float pixel) {
  const float texel = W_PI / 1024.0;
  const float grid = 1.0 / (texel * 4.0);
  float angular = W_PI / 4096.0 * 0.8 * size;
  float variance = angular * angular + 0.25 * pixel * pixel;
  float energy = angular * angular / variance;
  ivec3 c = ivec3(floor(d * grid));
  uint h = w_hash3(c, seed);
  if (w_unit(h) > density) return under;
  vec3 star = normalize((vec3(c) + vec3(w_unit(h >> 2u), w_unit(h >> 9u),
                                        w_unit(h >> 15u))) / grid);
  vec3 off = d - star;
  float fall = energy * exp(-dot(off, off) / variance);
  float level = bright * pow(w_unit(h * 747796405u), 6.0) *
                clamp(d.y * 4.0 + 0.3, 0.0, 1.0) * fall;
  float warm = w_unit(h ^ 0x9E3779B9u);
  return under + level * vec3(0.85 + 0.3 * warm, 0.9, 1.15 - 0.3 * warm);
}

// --- the 2D cloud layer -------------------------------------------------
struct WShape {
  vec3 swirl_axis;
  float swirl, swirl_radius, scale, warp, height;
  bool dome;
  vec2 wind;
};
vec3 w_cloud_point(WShape s, int row, vec3 d) {
  if (s.swirl != 0.0) {
    float from = acos(clamp(dot(d, s.swirl_axis), -1.0, 1.0));
    float t = clamp(1.0 - from / s.swirl_radius, 0.0, 1.0);
    d = w_turn(d, s.swirl_axis, s.swirl * t * t);
  }
  vec3 p = s.dome ? d * s.scale * 2.0
                  : vec3(d.x / max(d.y, 0.02) * s.scale * s.height + s.wind.x,
                         0.37,
                         d.z / max(d.y, 0.02) * s.scale * s.height + s.wind.y);
  if (s.warp > 0.0)
    p = vec3(p.x + s.warp * w_noise(row, vec3(p.z + 5.2, p.y, p.x)),
             p.y + (s.dome ? s.warp * w_noise(row, vec3(p.x, p.z + 1.3, p.y))
                           : 0.0),
             p.z + s.warp * w_noise(row, vec3(p.y, p.x + 9.1, p.z)));
  return p;
}
vec3 w_clouds(vec3 under, vec3 d, int row, WShape s, float coverage,
              float soft, int detail, float billow, float bright,
              float opacity, float rim, vec3 lit, vec3 shade, vec3 rim_color,
              vec3 light) {
  if (!s.dome && d.y < 0.01) return under;
  float v = w_fbm(row, w_cloud_point(s, row, d), detail, 0.55);
  v += (1.0 - abs(2.0 * v - 1.0) - v) * billow;
  float horizon = s.dome ? clamp(d.y * 3.0 + 0.6, 0.0, 1.0)
                         : clamp(d.y * 6.0, 0.0, 1.0);
  float alpha = clamp((v - (1.0 - coverage)) / soft, 0.0, 1.0) * horizon *
                opacity;
  float facing = max(dot(d, light), 0.0);
  float glow = rim * pow(facing, 6.0) * (1.0 - alpha) * (1.0 - alpha);
  float body = 1.0 - 0.75 * alpha;
  vec3 cloud = bright * mix(shade, lit, body) +
               glow * rim_color * bright * 4.0;
  return mix(under, cloud, alpha);
}

// --- the volumetric cloud slab ------------------------------------------
struct WVolume {
  vec3 light, light_color, ambient;
  float base, top, feature, coverage, density, billow, warp;
  int detail;
  float swirl, swirl_radius;
  vec2 swirl_centre;
  float absorb, forward, dist;
  int steps;
  float brightness, contrast;
  int row;
};
float w_volume_at(WVolume v, vec3 p, int octaves) {
  float x = p.x - v.swirl_centre.x, z = p.z - v.swirl_centre.y;
  if (v.swirl != 0.0) {
    float r2 = (x * x + z * z) / (v.swirl_radius * v.swirl_radius);
    float angle = v.swirl * 2.0 * W_PI * exp(-r2);
    float c = cos(angle), s = sin(angle);
    float tx = x * c - z * s;
    z = x * s + z * c;
    x = tx;
  }
  float h = (p.y - v.base) / (v.top - v.base);
  float profile = clamp(h / 0.15, 0.0, 1.0) * clamp((1.0 - h) / 0.4, 0.0, 1.0);
  if (profile <= 0.0) return 0.0;
  vec3 q = vec3(x, p.y, z) / v.feature;
  if (v.warp > 0.0)
    q = vec3(q.x + v.warp * w_noise(v.row, vec3(q.z, q.y + 4.1, q.x)), q.y,
             q.z + v.warp * w_noise(v.row, vec3(q.y + 7.7, q.x, q.z)));
  float s = w_fbm(v.row, vec3(q.x, 0.0, q.z), max(octaves - 1, 1), 0.5);
  s += (1.0 - abs(2.0 * s - 1.0) - s) * v.billow;
  s = 0.5 + (s - 0.5) * v.contrast;
  s += (w_fbm(v.row, q * 4.0, 3, 0.55) - 0.5) * 0.45;
  return max(s * profile - (1.0 - v.coverage), 0.0) * v.density;
}
float w_sunlight(WVolume v, vec3 p) {
  float span = (v.top - v.base) / max(v.light.y, 0.15) / 5.0;
  float depth = 0.0;
  for (int j = 1; j <= 5; ++j)
    depth += w_volume_at(v, p + v.light * (span * float(j)), 2) * span;
  return exp(-depth * v.absorb) * (1.0 - exp(-depth * v.absorb * 2.0) * 0.5);
}
float w_henyey(float mu, float g) {
  return (1.0 - g * g) / (4.0 * W_PI * pow(1.0 + g * g - 2.0 * g * mu, 1.5));
}
vec3 w_cloud_volume(vec3 under, vec3 d, WVolume v, float jitter) {
  if (d.y < 0.02) return under;
  float t0 = v.base / d.y, t1 = min(v.top / d.y, t0 + 0.6 * v.dist);
  if (t0 > v.dist) return under;
  float stride = (t1 - t0) / float(v.steps);
  float mu = dot(d, v.light);
  float phase = 0.7 * w_henyey(mu, v.forward) + 0.3 * w_henyey(mu, -0.3);
  float through = 1.0;
  vec3 light_sum = vec3(0.0);
  for (int i = 0; i < 256; ++i) {
    if (i >= v.steps || through <= 0.01) break;
    float t = t0 + (float(i) + jitter) * stride;
    vec3 p = d * t;
    float dens = w_volume_at(v, p, v.detail);
    if (dens <= 0.0) continue;
    float lit = w_sunlight(v, p) * phase * 12.0 * v.brightness;
    float h = clamp((p.y - v.base) / (v.top - v.base), 0.0, 1.0);
    float absorbed = 1.0 - exp(-dens * stride);
    light_sum += through * absorbed *
                 (v.light_color * lit + v.ambient * (0.35 + 0.65 * h));
    through *= 1.0 - absorbed;
  }
  float near = exp(-max(t0 / v.dist - 0.3, 0.0) * 3.0);
  return under * (1.0 - (1.0 - through) * near) + light_sum * near;
}

// --- lights ---------------------------------------------------------------
vec3 w_sun(vec3 under, vec3 d, vec3 at, float edge, float intensity,
           float glow, vec3 tint) {
  float cosine = dot(d, at);
  float disc = cosine > edge ? intensity : 0.0;
  return under + tint * (disc + glow * pow(max(cosine, 0.0), 64.0));
}
float w_moon_surface(int row, float x, float y, float texture_amount) {
  float z = sqrt(max(1.0 - x * x - y * y, 0.0));
  vec3 surface = vec3(x, y, z) * 2.0;
  float seas = w_fbm(row, surface, 4, 0.5);
  float pits = w_fbm(row, surface * 6.0, 3, 0.6);
  float albedo = 1.0 - texture_amount *
                           (0.55 * clamp((seas - 0.45) * 3.0, 0.0, 1.0) +
                            0.3 * abs(pits - 0.5) * 2.0);
  return albedo * (0.45 + 0.55 * sqrt(z));
}
vec3 w_moon(vec3 under, vec3 d, int row, vec3 at, float radius,
            float intensity, float texture_amount, float glow, float halo,
            vec3 tint, vec3 halo_tint, float pixel) {
  vec3 u = normalize(cross(abs(at.y) > 0.99 ? vec3(1, 0, 0) : vec3(0, 1, 0),
                           at));
  vec3 w = cross(at, u);
  float edge = max(pixel, 1e-5) / sin(radius);
  float angle = acos(clamp(dot(d, at), -1.0, 1.0));
  float aura = glow * (exp(-pow(angle / halo, 2.0)) +
                       2.0 * exp(-pow(angle / (radius * 1.6), 2.0)));
  vec3 c = under + halo_tint * intensity * aura * 0.1;
  if (angle > radius * 1.05) return c;
  float x = dot(d, u) / sin(radius), y = dot(d, w) / sin(radius);
  float cover = clamp((1.0 - sqrt(x * x + y * y)) / edge, 0.0, 1.0);
  float shade = w_moon_surface(row, x, y, texture_amount);
  return c + (tint * intensity * shade - c * 0.9) * cover;
}
// --- primitives ------------------------------------------------------------
vec3 w_div(vec3 a, vec3 b) {
  return a / mix(b, vec3(1e-6), vec3(lessThan(abs(b), vec3(1e-6))));
}
// how: linear, stepped, smoothstep, smootherstep.
vec3 w_map_range(vec3 v, float a0, float a1, float b0, float b1, int how,
                 float steps, bool clamped) {
  float span = a1 != a0 ? a1 - a0 : 1.0;
  vec3 t = (v - vec3(a0)) / span;
  if (how != 0 || clamped) t = clamp(t, 0.0, 1.0);
  if (how == 1) t = floor(t * (steps + 1.0)) / steps;
  else if (how == 2) t = t * t * (3.0 - 2.0 * t);
  else if (how == 3) t = t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
  vec3 r = vec3(b0) + (b1 - b0) * t;
  return clamped ? clamp(r, vec3(min(b0, b1)), vec3(max(b0, b1))) : r;
}
vec3 w_rgb_to_hsv(vec3 c) {
  vec4 k = vec4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0);
  vec4 p = mix(vec4(c.bg, k.wz), vec4(c.gb, k.xy), step(c.b, c.g));
  vec4 q = mix(vec4(p.xyw, c.r), vec4(c.r, p.yzx), step(p.x, c.r));
  float d = q.x - min(q.w, q.y);
  return vec3(abs(q.z + (q.w - q.y) / (6.0 * d + 1e-10)), d / (q.x + 1e-10),
              q.x);
}
vec3 w_hsv_to_rgb(vec3 c) {
  vec3 p = abs(fract(c.xxx + vec3(1.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0);
  return c.z * mix(vec3(1.0), clamp(p - 1.0, 0.0, 1.0), c.y);
}
vec3 w_hsv(vec3 c, float hue, float saturation, float value) {
  vec3 h = w_rgb_to_hsv(max(c, vec3(0.0)));
  h.x = fract(h.x + hue);
  h.y = clamp(h.y * saturation, 0.0, 1.0);
  h.z *= value;
  return w_hsv_to_rgb(h);
}
vec3 w_transform(vec3 p, float turn, float tilt, float scale, vec3 offset) {
  float a = turn * W_DEG, b = tilt * W_DEG;
  p = vec3(p.x * cos(a) - p.z * sin(a), p.y, p.x * sin(a) + p.z * cos(a));
  p = vec3(p.x, p.y * cos(b) - p.z * sin(b), p.y * sin(b) + p.z * cos(b));
  return p * scale + offset;
}
// Where a direction meets a ceiling `height` above the eye: flat
// coordinates for a cloud layer, stretching toward the horizon.
vec3 w_plane(vec3 d, float height) {
  float y = max(d.y, 0.02);
  return vec3(d.x / y * height, 0.0, d.z / y * height);
}
vec3 w_swirl(vec3 d, vec3 axis, float amount, float radius) {
  float from = acos(clamp(dot(d, axis), -1.0, 1.0));
  float t = clamp(1.0 - from / radius, 0.0, 1.0);
  return w_turn(d, axis, amount * 2.0 * W_PI * t * t);
}
vec3 w_warp(int row, vec3 p, float amount, float scale) {
  vec3 q = p * scale;
  return p + amount * vec3(w_noise(row, q + vec3(5.2, 1.3, 0.0)),
                           w_noise(row, q + vec3(9.1, 4.7, 2.3)),
                           w_noise(row, q + vec3(1.7, 8.3, 6.1)));
}
vec2 w_swirl_centre(vec3 dir, float base) {
  float reach = base / max(dir.y, 0.05);
  return vec2(dir.x * reach, dir.z * reach);
}

vec3 w_haze(vec3 under, vec3 d, vec3 tint, float amount, float height,
            float forward, vec3 light) {
  float fac = amount * exp(-abs(d.y) / height);
  float lift = 1.0 + forward * pow(max(dot(d, light), 0.0), 8.0);
  return mix(under, tint * lift, fac);
}
)GLSL"
    R"GLSL(
// --- Blender's other shader nodes, as Cycles writes them ----------------
float w_gradient_tex(vec3 p, int kind) {
  float r;
  if (kind == 0) r = p.x;
  else if (kind == 1) { r = max(p.x, 0.0); r *= r; }
  else if (kind == 2) {
    r = clamp(p.x, 0.0, 1.0);
    float t = r * r;
    r = 3.0 * t - 2.0 * t * r;
  }
  else if (kind == 3) r = (p.x + p.y) * 0.5;
  else if (kind == 4) r = max(0.999999 - length(p), 0.0);
  else if (kind == 5) { r = max(0.999999 - length(p), 0.0); r *= r; }
  else r = atan(p.y, p.x) / (2.0 * W_PI) + 0.5;
  return clamp(r, 0.0, 1.0);
}
// axis: x, y, z, then diagonal (bands) or spherical (rings).
float w_wave(int row, vec3 p, int rings, int axis, int profile, float scale,
             float distortion, int detail, float dscale, float drough,
             float phase) {
  p = (p + 0.000001) * 0.999999 * scale;
  float n;
  if (rings == 0) {
    n = axis == 0 ? p.x * 20.0 : axis == 1 ? p.y * 20.0
      : axis == 2 ? p.z * 20.0 : (p.x + p.y + p.z) * 10.0;
  } else {
    vec3 r = axis == 0 ? vec3(0.0, p.y, p.z) : axis == 1 ? vec3(p.x, 0.0, p.z)
           : axis == 2 ? vec3(p.x, p.y, 0.0) : p;
    n = length(r) * 20.0;
  }
  n += phase;
  if (distortion != 0.0)
    n += distortion * (w_fbm(row, p * dscale, detail, drough) * 2.0 - 1.0);
  if (profile == 0) return 0.5 + 0.5 * sin(n - W_PI / 2.0);
  n /= 2.0 * W_PI;
  if (profile == 1) return n - floor(n);
  return abs(n - floor(n + 0.5)) * 2.0;
}
vec3 w_magic(vec3 p, int depth, float d) {
  float x = sin((p.x + p.y + p.z) * 5.0);
  float y = cos((-p.x + p.y - p.z) * 5.0);
  float z = -cos((-p.x - p.y + p.z) * 5.0);
  if (depth > 0) { x *= d; y *= d; z *= d; y = -cos(x - y + z); y *= d;
  if (depth > 1) { x = cos(x - y - z); x *= d;
  if (depth > 2) { z = sin(-x - y - z); z *= d;
  if (depth > 3) { x = -cos(-x + y - z); x *= d;
  if (depth > 4) { y = -sin(-x + y + z); y *= d;
  if (depth > 5) { y = -cos(-x + y + z); y *= d;
  if (depth > 6) { x = cos(x + y + z); x *= d;
  if (depth > 7) { z = sin(x + y - z); z *= d;
  if (depth > 8) { x = -cos(-x - y + z); x *= d;
  if (depth > 9) { y = -sin(x - y + z); y *= d; }}}}}}}}}}
  if (d != 0.0) { d *= 2.0; x /= d; y /= d; z /= d; }
  return vec3(0.5 - x, 0.5 - y, 0.5 - z);
}
float w_checker(vec3 p) {
  p = (p + 0.000001) * 0.999999;
  ivec3 i = ivec3(abs(floor(p)));
  return ((i.x % 2 == i.y % 2) == (i.z % 2 == 1)) ? 1.0 : 0.0;
}
// x: the brick's tint between its two colours; y: how much is mortar.
vec2 w_brick(vec3 p, float mortar_size, float mortar_smooth, float bias,
             float bw, float rh, float offset_amount, float offset_freq,
             float squash, float squash_freq) {
  offset_freq = floor(offset_freq);
  squash_freq = floor(squash_freq);
  float row = floor(p.y / rh);
  float offset = 0.0;
  if (offset_freq > 0.0 && squash_freq > 0.0) {
    bw *= mod(row, squash_freq) != 0.0 ? 1.0 : squash;
    offset = mod(row, offset_freq) != 0.0 ? 0.0 : bw * offset_amount;
  }
  bw = max(bw, 1e-6);
  float brick = floor((p.x + offset) / bw);
  float x = (p.x + offset) - bw * brick;
  float y = p.y - rh * row;
  float tint = clamp(
      w_unit(w_hash3(ivec3(int(row), int(brick), 0), 7u)) + bias, 0.0, 1.0);
  float edge = min(min(x, y), min(bw - x, rh - y));
  float mortar = edge >= mortar_size ? 0.0
               : mortar_smooth == 0.0 ? 1.0
               : smoothstep(0.0, mortar_smooth, 1.0 - edge / mortar_size);
  return vec2(tint, mortar);
}
vec3 w_brick_color(vec2 b, vec3 c1, vec3 c2, vec3 mortar) {
  return mix(mix(c1, c2, b.x), mortar, b.y);
}
float w_white(vec3 p, uint k) {
  uvec3 u = floatBitsToUint(p);
  uint h = u.x * 73856093u ^ u.y * 19349663u ^ u.z * 83492791u ^
           k * 2654435761u;
  h ^= h >> 13u;
  h *= 1274126177u;
  return w_unit(h ^ (h >> 16u));
}
vec3 w_invert(vec3 c, float fac) { return mix(c, vec3(1.0) - c, fac); }
vec3 w_gamma(vec3 c, float g) { return pow(max(c, vec3(0.0)), vec3(g)); }
vec3 w_bright_contrast(vec3 c, float bright, float contrast) {
  return max((1.0 + contrast) * c + vec3(bright - contrast * 0.5), vec3(0.0));
}
vec3 w_xyz_to_rgb(vec3 c) {
  return max(mat3(3.2404542, -0.9692660, 0.0556434,
                  -1.5371385, 1.8760108, -0.2040259,
                  -0.4985314, 0.0415560, 1.0572252) * c, vec3(0.0));
}
// The Planckian locus (Kim et al. 2002), its luminance 1.
vec3 w_blackbody(float t) {
  t = clamp(t, 1667.0, 25000.0);
  float t2 = t * t, t3 = t2 * t;
  float x = t <= 4000.0
      ? -0.2661239e9 / t3 - 0.2343589e6 / t2 + 0.8776956e3 / t + 0.179910
      : -3.0258469e9 / t3 + 2.1070379e6 / t2 + 0.2226347e3 / t + 0.240390;
  float x2 = x * x, x3 = x2 * x;
  float y = t <= 2222.0
      ? -1.1063814 * x3 - 1.34811020 * x2 + 2.18555832 * x - 0.20219683
      : t <= 4000.0
      ? -0.9549476 * x3 - 1.37418593 * x2 + 2.09137015 * x - 0.16748867
      : 3.0817580 * x3 - 5.87338670 * x2 + 3.75112997 * x - 0.37001483;
  return w_xyz_to_rgb(vec3(x / y, 1.0, (1.0 - x - y) / y));
}
// The CIE 1931 observer as Wyman, Sloan and Shirley (2013) fit it.
float w_lobe(float x, float mu, float below, float above) {
  float t = (x - mu) / (x < mu ? below : above);
  return exp(-0.5 * t * t);
}
vec3 w_wavelength(float nm) {
  float x = 1.056 * w_lobe(nm, 599.8, 37.9, 31.0) +
            0.362 * w_lobe(nm, 442.0, 16.0, 26.7) -
            0.065 * w_lobe(nm, 501.1, 20.4, 26.2);
  float y = 0.821 * w_lobe(nm, 568.8, 46.9, 40.5) +
            0.286 * w_lobe(nm, 530.9, 16.3, 31.1);
  float z = 1.217 * w_lobe(nm, 437.0, 11.8, 36.0) +
            0.681 * w_lobe(nm, 459.0, 26.0, 13.8);
  return w_xyz_to_rgb(vec3(x, y, z));
}
// kind: axis_angle, then x, y (up) and z.
vec3 w_vector_rotate(vec3 v, int kind, vec3 center, vec3 axis, float angle,
                     bool invert) {
  vec3 a = kind == 1 ? vec3(1.0, 0.0, 0.0) : kind == 2 ? vec3(0.0, 1.0, 0.0)
         : kind == 3 ? vec3(0.0, 0.0, 1.0) : axis;
  if (length(a) < 1e-9) return v;
  return center + w_turn(v - center, normalize(a),
                         (invert ? -angle : angle) * W_DEG);
}
vec3 w_pingpong(vec3 a, vec3 b) {
  vec3 r = abs(fract(w_div(a - b, b * 2.0)) * b * 2.0 - b);
  return mix(vec3(0.0), r, vec3(notEqual(b, vec3(0.0))));
}
)GLSL";

// Curves read their points from the parameters, so they follow wp's
// declaration: a curve is n points from wp[at], each x and y and then the
// handles of the segment leaving it (x y x y), as world_graph.cpp's
// curve_at joins them.
constexpr auto kCurveLibrary = R"GLSL(
float w_bezier(float x, float x0, float y0, float ax, float ay, float bx,
               float by, float x1, float y1) {
  float lo = 0.0, hi = 1.0;
  for (int k = 0; k < 20; ++k) {
    float t = 0.5 * (lo + hi), u = 1.0 - t;
    float at = u * u * u * x0 + 3.0 * u * u * t * ax + 3.0 * u * t * t * bx +
               t * t * t * x1;
    if (at < x) lo = t; else hi = t;
  }
  float t = 0.5 * (lo + hi), u = 1.0 - t;
  return u * u * u * y0 + 3.0 * u * u * t * ay + 3.0 * u * t * t * by +
         t * t * t * y1;
}
float w_curve(float x, int at, int n) {
  if (x <= wp[at]) return wp[at + 1];
  for (int i = 1; i < 256; ++i) {
    if (i >= n) break;
    int b = at + 6 * i, a = b - 6;
    if (x <= wp[b])
      return w_bezier(x, wp[a], wp[a + 1], wp[a + 2], wp[a + 3], wp[a + 4],
                      wp[a + 5], wp[b], wp[b + 1]);
  }
  return wp[at + 6 * (n - 1) + 1];
}
// The combined curve on every channel, then each channel's own.
vec3 w_rgb_curves(vec3 c, float fac, int ca, int cn, int ra, int rn, int ga,
                  int gn, int ba, int bn) {
  vec3 k = vec3(w_curve(c.r, ca, cn), w_curve(c.g, ca, cn),
                w_curve(c.b, ca, cn));
  vec3 r = vec3(w_curve(k.r, ra, rn), w_curve(k.g, ga, gn),
                w_curve(k.b, ba, bn));
  return c + (r - c) * fac;
}
)GLSL";

// A fixed number in the source: limits and unit conversions, not
// parameters.
std::string constant(float v) {
    std::array<char, 32> text{};
    std::snprintf(text.data(), text.size(), "%.9g", static_cast<double>(v));
    std::string s(text.data());
    if (s.find_first_of(".e") == std::string::npos)
        s += ".0";
    return s;
}

// The GLSL for a word parameter's choices, A and B standing for the inputs.
using Choices = std::vector<std::pair<const char *, const char *>>;
const Choices &blends() {
    static const Choices kTable{
        {"mix", "B"},
        {"add", "A + B"},
        {"multiply", "A * B"},
        {"screen", "vec3(1.0) - (vec3(1.0) - A) * (vec3(1.0) - B)"},
        {"overlay", "mix(vec3(1.0) - 2.0 * (vec3(1.0) - A) * (vec3(1.0) - "
                    "B), 2.0 * A * B, vec3(lessThan(A, vec3(0.5))))"},
        {"subtract", "A - B"},
        {"darken", "min(A, B)"},
        {"lighten", "max(A, B)"}};
    return kTable;
}
const Choices &math_ops() {
    static const Choices kTable{
        {"add", "A + B"},
        {"subtract", "A - B"},
        {"multiply", "A * B"},
        {"divide", "w_div(A, B)"},
        {"power", "pow(max(A, vec3(0.0)), B)"},
        {"minimum", "min(A, B)"},
        {"maximum", "max(A, B)"},
        {"greater", "step(B, A)"},
        {"modulo", "mod(A, B)"},
        {"absolute", "abs(A)"},
        {"negate", "-A"},
        {"one_minus", "vec3(1.0) - A"},
        {"sqrt", "sqrt(max(A, vec3(0.0)))"},
        {"exponent", "exp(A)"},
        {"logarithm", "log(max(A, vec3(1e-9)))"},
        {"sine", "sin(A)"},
        {"cosine", "cos(A)"},
        {"floor", "floor(A)"},
        {"fraction", "fract(A)"},
        {"greater_than", "vec3(1.0) - step(A, B)"},
        {"less_than", "vec3(1.0) - step(B, A)"},
        {"inverse_sqrt", "inversesqrt(max(A, vec3(1e-9)))"},
        {"sign", "sign(A)"},
        {"round", "floor(A + vec3(0.5))"},
        {"ceil", "ceil(A)"},
        {"truncate", "trunc(A)"},
        {"snap", "floor(w_div(A, B)) * B"},
        {"pingpong", "w_pingpong(A, B)"},
        {"tangent", "tan(A)"},
        {"arcsine", "asin(clamp(A, -1.0, 1.0))"},
        {"arccosine", "acos(clamp(A, -1.0, 1.0))"},
        {"arctangent", "atan(A)"},
        {"arctan2", "atan(A, B)"},
        {"sinh", "sinh(A)"},
        {"cosh", "cosh(A)"},
        {"tanh", "tanh(A)"},
        {"radians", "radians(A)"},
        {"degrees", "degrees(A)"}};
    return kTable;
}
const Choices &vector_ops() {
    static const Choices kTable{
        {"add", "A + B"},
        {"subtract", "A - B"},
        {"scale", "A * B.x"},
        {"dot", "vec3(dot(A, B))"},
        {"cross", "cross(A, B)"},
        {"normalize", "normalize(A)"},
        {"length", "vec3(length(A))"},
        {"distance", "vec3(distance(A, B))"},
        {"reflect", "reflect(A, normalize(B))"},
        {"multiply", "A * B"},
        {"divide", "w_div(A, B)"},
        {"project", "B * (dot(A, B) / max(dot(B, B), 1e-9))"},
        {"snap", "floor(w_div(A, B)) * B"},
        {"floor", "floor(A)"},
        {"ceil", "ceil(A)"},
        {"modulo", "mod(A, B)"},
        {"fraction", "fract(A)"},
        {"absolute", "abs(A)"},
        {"minimum", "min(A, B)"},
        {"maximum", "max(A, B)"},
        {"sine", "sin(A)"},
        {"cosine", "cos(A)"},
        {"tangent", "tan(A)"}};
    return kTable;
}
const Choices &channels() {
    static const Choices kTable{{"x", "x"}, {"y", "y"}, {"z", "z"}};
    return kTable;
}
// The words a node's other choices take, each as the int its GLSL reads.
const Choices *int_choices(std::string_view type, std::string_view key) {
    static const Choices kGradient{
        {"linear", "0"},   {"quadratic", "1"}, {"easing", "2"},
        {"diagonal", "3"}, {"spherical", "4"}, {"quadratic_sphere", "5"},
        {"radial", "6"}};
    static const Choices kWaveType{{"bands", "0"}, {"rings", "1"}};
    static const Choices kDirection{{"x", "0"},
                                    {"y", "1"},
                                    {"z", "2"},
                                    {"diagonal", "3"},
                                    {"spherical", "3"}};
    static const Choices kProfile{
        {"sine", "0"}, {"saw", "1"}, {"triangle", "2"}};
    static const Choices kRotation{
        {"axis_angle", "0"}, {"x", "1"}, {"y", "2"}, {"z", "3"}};
    static const Choices kInterpolation{{"linear", "0"},
                                        {"stepped", "1"},
                                        {"smoothstep", "2"},
                                        {"smootherstep", "3"}};
    static const Choices kClampType{{"minmax", "0"}, {"range", "1"}};
    const std::pair<std::string_view, std::string_view> at{type, key};
    using Key = std::pair<std::string_view, std::string_view>;
    if (at == Key{"gradient_texture", "gradient_type"})
        return &kGradient;
    if (at == Key{"wave", "wave_type"})
        return &kWaveType;
    if (at == Key{"wave", "direction"})
        return &kDirection;
    if (at == Key{"wave", "profile"})
        return &kProfile;
    if (at == Key{"vector_rotate", "rotation_type"})
        return &kRotation;
    if (at == Key{"map_range", "interpolation"})
        return &kInterpolation;
    if (at == Key{"clamp", "clamp_type"})
        return &kClampType;
    return nullptr;
}

const Choices *choices_for(std::string_view type, std::string_view key) {
    if (const Choices *table = int_choices(type, key))
        return table;
    if (type == "mix" && key == "blend")
        return &blends();
    if (type == "math" && key == "op")
        return &math_ops();
    if (type == "vector_math" && key == "op")
        return &vector_ops();
    if (type == "separate" && key == "channel")
        return &channels();
    return nullptr;
}
std::string glsl_of(const Choices &table, std::string_view word) {
    for (const auto &[name, glsl] : table)
        if (word == name)
            return glsl;
    return table.front().second;
}

// Writes the graph's function, one statement a node.
class Writer {
  public:
    explicit Writer(const Graph &graph) : graph_(graph) {}

    Shader run() {
        // A node's later outputs are written only when a link reads them.
        std::set<std::pair<std::size_t, std::size_t>> used;
        for (const auto &node : graph_.nodes)
            for (const auto &[key, ref] : node.fields)
                if (ref.output > 0)
                    used.emplace(ref.node, ref.output);
        std::string body;
        for (std::size_t n = 0; n < graph_.nodes.size(); ++n) {
            body += "  vec3 n" + std::to_string(n) + " = " +
                    expression(n, graph_.nodes[n]) + ";\n";
            for (const auto &[at, output] : used)
                if (at == n)
                    body += "  vec3 " + var({n, output}) + " = " +
                            later_output(n, graph_.nodes[n], output) + ";\n";
        }
        Shader out;
        for (std::size_t b = 0; b < baked_.size(); ++b)
            out.source +=
                "uniform sampler2D world_baked" + std::to_string(b) + ";\n";
        out.source += kLibrary;
        const auto &output = graph_.nodes[graph_.output];
        // The analytic nodes see the direction turned as the panorama's
        // texels are; the baked panoramas are read by the unturned one.
        const std::string turn = num(output, "rotation", 0.F) + " * W_DEG";
        out.source +=
            "uniform float wp[" +
            std::to_string(std::max<std::size_t>(values_.size(), 1)) + "];\n" +
            kCurveLibrary +
            "vec3 world_radiance(vec3 d_view, float pixel, "
            "float jitter, float camera) {\n"
            "  float rc = cos(" +
            turn + "), rs = sin(" + turn +
            ");\n"
            "  vec3 d = vec3(d_view.x * rc - d_view.z * rs, "
            "d_view.y, d_view.x * rs + d_view.z * rc);\n" +
            body + "  return n" + std::to_string(graph_.output) + ";\n}\n";
        out.values = values_;
        if (out.values.empty())
            out.values.push_back(0.F);
        out.perm_rows = static_cast<std::uint32_t>(rows_.size());
        out.perm.resize(rows_.size() * 256U);
        for (const auto &[seed, row] : rows_) {
            const auto p = permutation(seed);
            for (std::size_t i = 0; i < 256; ++i)
                out.perm[row * 256 + i] = static_cast<float>(p[i]);
        }
        if (rows_.empty()) {
            out.perm.assign(256, 0.F);
            out.perm_rows = 1;
        }
        out.baked = baked_;
        return out;
    }

  private:
    const Graph &graph_;
    std::map<std::uint32_t, std::size_t> rows_;
    std::vector<std::size_t> baked_;
    std::vector<float> values_;

    // A parameter's value: its slot in the uniform array.
    std::string lit(float v) {
        if (!std::isfinite(v))
            v = 0.F;
        values_.push_back(v);
        return "wp[" + std::to_string(values_.size() - 1) + "]";
    }
    std::string vec(const Color &c) {
        return "vec3(" + lit(c[0]) + ", " + lit(c[1]) + ", " + lit(c[2]) + ")";
    }

    static float number(const Graph::Node &node, std::string_view key,
                        float fallback) {
        const auto at = node.values.find(key);
        return at == node.values.end() || at->second.kind != json::Kind::number
                   ? fallback
                   : static_cast<float>(at->second.number);
    }
    static Color color(const Graph::Node &node, std::string_view key,
                       Color fallback) {
        const auto at = node.colors.find(key);
        return at == node.colors.end() ? fallback : at->second;
    }
    static std::string word(const Graph::Node &node, std::string_view key,
                            std::string_view fallback) {
        const auto at = node.values.find(key);
        return at == node.values.end() ? std::string(fallback)
                                       : at->second.text;
    }
    static std::optional<Ref> link(const Graph::Node &node,
                                   std::string_view key) {
        const auto at = node.fields.find(key);
        if (at == node.fields.end())
            return std::nullopt;
        return at->second;
    }
    // An output's variable: n3 for node 3's first, n3_1 for its second.
    static std::string var(Ref ref) {
        return "n" + std::to_string(ref.node) +
               (ref.output > 0 ? "_" + std::to_string(ref.output)
                               : std::string());
    }
    // A link as one number, converted as Blender converts into a Value.
    std::string scalar(Ref ref) const {
        switch (output_socket(graph_.nodes[ref.node].kind, ref.output)) {
        case Socket::color:
            return "w_lum(" + var(ref) + ")";
        case Socket::vector:
            return "w_avg(" + var(ref) + ")";
        case Socket::value:
            break;
        case Socket::shader: // dropped when read: name_outputs
            return "w_lum(" + var(ref) + ")";
        }
        return var(ref) + ".x";
    }
    // A link as the parameter it feeds expects it.
    std::string linked(const Graph::Node &node, std::string_view key,
                       Ref ref) const {
        if (param_socket(node.kind, key) == Socket::value &&
            output_socket(graph_.nodes[ref.node].kind, ref.output) !=
                Socket::value)
            return "vec3(" + scalar(ref) + ")";
        return var(ref);
    }
    // A number: another node's output, or the parameter.
    std::string num(const Graph::Node &node, std::string_view key,
                    float fallback) {
        if (const auto ref = link(node, key))
            return scalar(*ref);
        return lit(number(node, key, fallback));
    }
    // A colour or vector: another node, or the parameter.
    std::string col(const Graph::Node &node, std::string_view key,
                    Color fallback) {
        if (const auto ref = link(node, key))
            return linked(node, key, *ref);
        return vec(color(node, key, fallback));
    }
    // A coordinate input: another node, or the view direction.
    std::string coords(const Graph::Node &node) const {
        if (const auto ref = link(node, "vector"))
            return linked(node, "vector", *ref);
        return "d";
    }
    // A direction from elevation and azimuth parameters, in degrees.
    std::string dir(const Graph::Node &node, std::string_view elevation,
                    std::string_view azimuth, float e, float a) {
        return "w_toward(" + num(node, elevation, e) + ", " +
               num(node, azimuth, a) + ")";
    }
    std::string whole(const Graph::Node &node, std::string_view key,
                      float fallback, float lo, float hi) {
        return "int(clamp(" + num(node, key, fallback) + ", " + constant(lo) +
               ", " + constant(hi) + "))";
    }
    std::string clamped(const Graph::Node &node, std::string_view key,
                        float fallback, float lo, float hi) {
        return "clamp(" + num(node, key, fallback) + ", " + constant(lo) +
               ", " + constant(hi) + ")";
    }
    std::string at_least(const Graph::Node &node, std::string_view key,
                         float fallback, float lo) {
        return "max(" + num(node, key, fallback) + ", " + constant(lo) + ")";
    }
    std::string under(const Graph::Node &node) {
        return col(node, "input", {0.F, 0.F, 0.F});
    }
    std::string row(const Graph::Node &node, float fallback) {
        const auto seed =
            static_cast<std::uint32_t>(number(node, "seed", fallback));
        const auto at = rows_.emplace(seed, rows_.size()).first;
        return std::to_string(at->second);
    }
    std::string baked(std::size_t n) {
        baked_.push_back(n);
        return "texture(world_baked" + std::to_string(baked_.size() - 1) +
               ", equirect_uv(d_view)).rgb";
    }
    // A word parameter as the int its GLSL function reads.
    std::string choice(const Graph::Node &node, std::string_view key) {
        const Choices &table = *int_choices(kind_name(node.kind), key);
        return glsl_of(table, word(node, key, table.front().first));
    }
    // A coordinate input, scaled.
    std::string scaled(const Graph::Node &node, float fallback) {
        return "(" + coords(node) + " * " + num(node, "scale", fallback) + ")";
    }
    std::string brick(const Graph::Node &node) {
        return "w_brick(" + scaled(node, 5.F) + ", " +
               num(node, "mortar_size", 0.02F) + ", " +
               num(node, "mortar_smooth", 0.1F) + ", " +
               num(node, "bias", 0.F) + ", " + num(node, "brick_width", 0.5F) +
               ", " + at_least(node, "row_height", 0.25F, 1e-3F) + ", " +
               num(node, "offset", 0.5F) + ", " +
               num(node, "offset_frequency", 2.F) + ", " +
               num(node, "squash", 1.F) + ", " +
               num(node, "squash_frequency", 2.F) + ")";
    }
    std::string seed(const Graph::Node &node) {
        return "uint(" + num(node, "seed", 0.F) + ")";
    }
    static std::string substitute(std::string glsl, const std::string &a,
                                  const std::string &b) {
        std::string out;
        for (const char c : glsl)
            out += c == 'A' ? a : c == 'B' ? b : std::string(1, c);
        return out;
    }

    // One case per node type, as Renderer::evaluate.
    // NOLINTNEXTLINE(readability-function-size)
    std::string expression(std::size_t n, const Graph::Node &node) {
        switch (node.kind) {
        case Kind::sky:
            return sky(node);
        case Kind::gradient:
            return "w_gradient(d, " +
                   col(node, "zenith", {0.11F, 0.18F, 0.34F}) + ", " +
                   col(node, "horizon", {0.62F, 0.66F, 0.74F}) + ", " +
                   col(node, "ground", {0.15F, 0.14F, 0.13F}) + ", " +
                   at_least(node, "sharpness", 0.55F, 0.01F) + ")";
        case Kind::image:
        case Kind::skybox:
            return baked(n);
        case Kind::lightning:
            return under(node) + " + " + baked(n);
        case Kind::noise:
            return "vec3(w_noise_node(" + row(node, 0.F) + ", " +
                   coords(node) + ", " + num(node, "scale", 4.F) + ", " +
                   whole(node, "detail", 5.F, 1.F, 12.F) + ", " +
                   num(node, "roughness", 0.5F) + ", " +
                   num(node, "distortion", 0.F) + ", " +
                   clamped(node, "billow", 0.F, 0.F, 1.F) + "))";
        case Kind::voronoi:
            return "vec3(w_voronoi(" + coords(node) + ", " +
                   num(node, "scale", 8.F) + ", " + seed(node) + "))";
        case Kind::stars:
            return "w_stars(" + under(node) + ", d, " +
                   num(node, "density", 0.004F) + ", " +
                   num(node, "brightness", 20.F) + ", " +
                   at_least(node, "size", 1.F, 0.1F) + ", " + seed(node) +
                   ", pixel)";
        case Kind::clouds:
            return clouds(node);
        case Kind::cloud_volume:
            return cloud_volume(node);
        case Kind::sun:
            return "w_sun(" + under(node) + ", d, " +
                   dir(node, "elevation", "azimuth", 30.F, 45.F) + ", cos(" +
                   num(node, "size", 0.53F) + " * 0.5 * W_DEG), " +
                   num(node, "intensity", 50000.F) + ", " +
                   num(node, "glow", 0.5F) + ", " +
                   col(node, "color", {1.F, 0.95F, 0.86F}) + ")";
        case Kind::moon:
            return moon(node);
        case Kind::haze:
            return "w_haze(" + under(node) + ", d, " +
                   col(node, "color", {0.5F, 0.45F, 0.4F}) + ", " +
                   clamped(node, "amount", 0.6F, 0.F, 1.F) + ", " +
                   at_least(node, "height", 0.15F, 1e-3F) + ", " +
                   num(node, "glow", 0.F) + ", " +
                   dir(node, "light_elevation", "light_azimuth", 10.F, 0.F) +
                   ")";
        case Kind::color_ramp:
            return color_ramp(node);
        case Kind::elevation:
            return "vec3(0.5 + 0.5 * d.y)";
        case Kind::light_path:
            return "vec3(camera)";
        case Kind::map_range:
            return "w_map_range(" + under(node) + ", " +
                   num(node, "from_min", 0.F) + ", " +
                   num(node, "from_max", 1.F) + ", " +
                   num(node, "to_min", 0.F) + ", " + num(node, "to_max", 1.F) +
                   ", " + choice(node, "interpolation") + ", " +
                   at_least(node, "steps", 4.F, 1.F) + ", " +
                   num(node, "clamp", 1.F) + " > 0.5)";
        case Kind::mix:
            return mix(node);
        case Kind::rgb:
            return col(node, "color", {0.F, 0.F, 0.F});
        case Kind::output:
            return "max(" + under(node) + " * " + num(node, "strength", 1.F) +
                   ", vec3(0.0))";
        case Kind::rgb_curves: {
            const std::string c = col(node, "input", {1.F, 1.F, 1.F});
            const std::string fac = num(node, "fac", 1.F);
            std::string args;
            for (const char *channel : kCurveChannels)
                args += ", " + curve(node, channel);
            return "w_rgb_curves(" + c + ", " + fac + args + ")";
        }
        case Kind::float_curve: {
            const std::string v = num(node, "input", 1.F);
            const std::string fac = num(node, "fac", 1.F);
            return "vec3(mix(" + v + ", w_curve(" + v + ", " +
                   curve(node, "curve") + "), " + fac + "))";
        }
        default:
            return primitive(node);
        }
    }

    // NOLINTNEXTLINE(readability-function-size)
    std::string primitive(const Graph::Node &node) {
        switch (node.kind) {
        case Kind::direction:
            return "d";
        case Kind::value:
            return "vec3(" + num(node, "value", 0.F) + ")";
        case Kind::math:
        case Kind::vector_math: {
            const auto &table =
                node.kind == Kind::math ? math_ops() : vector_ops();
            const std::string a = col(node, "a", {0.F, 0.F, 0.F});
            const std::string b = col(node, "b", {0.F, 0.F, 0.F});
            return "(" +
                   substitute(glsl_of(table, word(node, "op", "add")), a, b) +
                   ")";
        }
        case Kind::smoothstep:
            return "smoothstep(vec3(" + num(node, "from", 0.F) + "), vec3(" +
                   num(node, "to", 1.F) + "), " + under(node) + ")";
        case Kind::clamp: {
            const std::string lo = num(node, "min", 0.F);
            const std::string hi = num(node, "max", 1.F);
            if (choice(node, "clamp_type") == "1") // range: either way round
                return "clamp(" + under(node) + ", vec3(min(" + lo + ", " +
                       hi + ")), vec3(max(" + lo + ", " + hi + ")))";
            return "clamp(" + under(node) + ", vec3(" + lo + "), vec3(" + hi +
                   "))";
        }
        case Kind::hsv:
            return "w_hsv(" + under(node) + ", " + num(node, "hue", 0.F) +
                   ", " + num(node, "saturation", 1.F) + ", " +
                   num(node, "value", 1.F) + ")";
        case Kind::separate:
            return "vec3(" + under(node) + ".x)";
        case Kind::combine:
            return "vec3(" + num(node, "r", 0.F) + ", " + num(node, "g", 0.F) +
                   ", " + num(node, "b", 0.F) + ")";
        case Kind::angle:
            return "vec3(acos(clamp(dot(d, " +
                   dir(node, "elevation", "azimuth", 90.F, 0.F) +
                   "), -1.0, 1.0)) / W_DEG)";
        case Kind::transform:
            return "w_transform(" + coords(node) + ", " +
                   num(node, "turn", 0.F) + ", " + num(node, "tilt", 0.F) +
                   ", " + num(node, "scale", 1.F) + ", " +
                   col(node, "offset", {0.F, 0.F, 0.F}) + ")";
        case Kind::plane:
            return "w_plane(" + coords(node) + ", " +
                   num(node, "height", 1.F) + ")";
        case Kind::swirl:
            return "w_swirl(" + coords(node) + ", " +
                   dir(node, "elevation", "azimuth", 90.F, 0.F) + ", " +
                   num(node, "amount", 0.F) + ", " +
                   at_least(node, "radius", 60.F, 1.F) + " * W_DEG)";
        case Kind::warp:
            return "w_warp(" + row(node, 0.F) + ", " + coords(node) + ", " +
                   num(node, "amount", 0.3F) + ", " + num(node, "scale", 2.F) +
                   ")";
        case Kind::gradient_texture:
            return "vec3(w_gradient_tex(" + coords(node) + ", " +
                   choice(node, "gradient_type") + "))";
        case Kind::wave:
            return "vec3(w_wave(" + row(node, 0.F) + ", " + coords(node) +
                   ", " + choice(node, "wave_type") + ", " +
                   choice(node, "direction") + ", " + choice(node, "profile") +
                   ", " + num(node, "scale", 5.F) + ", " +
                   num(node, "distortion", 0.F) + ", " +
                   whole(node, "detail", 2.F, 1.F, 12.F) + ", " +
                   num(node, "detail_scale", 1.F) + ", " +
                   num(node, "detail_roughness", 0.5F) + ", " +
                   num(node, "phase", 0.F) + "))";
        case Kind::magic:
            return "w_magic(" + scaled(node, 5.F) + ", " +
                   whole(node, "depth", 2.F, 0.F, 10.F) + ", " +
                   num(node, "distortion", 1.F) + ")";
        case Kind::checker:
            return "mix(" + col(node, "color2", {0.2F, 0.2F, 0.2F}) + ", " +
                   col(node, "color1", {0.8F, 0.8F, 0.8F}) + ", w_checker(" +
                   scaled(node, 5.F) + "))";
        case Kind::brick:
            return "w_brick_color(" + brick(node) + ", " +
                   col(node, "color1", {0.8F, 0.8F, 0.8F}) + ", " +
                   col(node, "color2", {0.2F, 0.2F, 0.2F}) + ", " +
                   col(node, "mortar", {0.F, 0.F, 0.F}) + ")";
        case Kind::white_noise:
            return "vec3(w_white(" + coords(node) + ", 0u))";
        case Kind::invert:
            return "w_invert(" + under(node) + ", " + num(node, "fac", 1.F) +
                   ")";
        case Kind::gamma:
            return "w_gamma(" + under(node) + ", " + num(node, "gamma", 1.F) +
                   ")";
        case Kind::bright_contrast:
            return "w_bright_contrast(" + under(node) + ", " +
                   num(node, "bright", 0.F) + ", " +
                   num(node, "contrast", 0.F) + ")";
        case Kind::rgb_to_bw:
            return "vec3(w_lum(" + under(node) + "))";
        case Kind::blackbody:
            return "w_blackbody(" + num(node, "temperature", 1500.F) + ")";
        case Kind::wavelength:
            return "w_wavelength(" + num(node, "wavelength", 500.F) + ")";
        case Kind::background:
            return "(" + col(node, "color", {0.05F, 0.05F, 0.05F}) + " * " +
                   num(node, "strength", 1.F) + ")";
        case Kind::emission:
            return "(" + col(node, "color", {1.F, 1.F, 1.F}) + " * " +
                   num(node, "strength", 1.F) + ")";
        case Kind::add_shader:
            return "(" + col(node, "a", {0.F, 0.F, 0.F}) + " + " +
                   col(node, "b", {0.F, 0.F, 0.F}) + ")";
        case Kind::mix_shader:
            return "mix(" + col(node, "a", {0.F, 0.F, 0.F}) + ", " +
                   col(node, "b", {0.F, 0.F, 0.F}) + ", clamp(" +
                   num(node, "fac", 0.5F) + ", 0.0, 1.0))";
        case Kind::vector_rotate:
            return "w_vector_rotate(" + coords(node) + ", " +
                   choice(node, "rotation_type") + ", " +
                   col(node, "center", {0.F, 0.F, 0.F}) + ", " +
                   col(node, "axis", {0.F, 1.F, 0.F}) + ", " +
                   num(node, "angle", 0.F) + ", " + num(node, "invert", 0.F) +
                   " > 0.5)";
        default:
            return "vec3(0.0)";
        }
    }

    // A node's outputs past its first; node n's first is already written.
    std::string later_output(std::size_t n, const Graph::Node &node,
                             std::size_t output) {
        const std::string first = var({n, 0});
        switch (node.kind) {
        case Kind::noise: {
            const auto at = [&](const char *offset) {
                return "w_noise_node(" + row(node, 0.F) + ", " + coords(node) +
                       " + " + offset + ", " + num(node, "scale", 4.F) + ", " +
                       whole(node, "detail", 5.F, 1.F, 12.F) + ", " +
                       num(node, "roughness", 0.5F) + ", " +
                       num(node, "distortion", 0.F) + ", " +
                       clamped(node, "billow", 0.F, 0.F, 1.F) + ")";
            };
            return "vec3(" + first + ".x, " + at("vec3(5.3, 1.9, 7.7)") +
                   ", " + at("vec3(2.9, 8.1, 4.3)") + ")";
        }
        case Kind::voronoi: {
            const std::string scale = num(node, "scale", 8.F);
            const std::string site = "w_voronoi_site(" + coords(node) + ", " +
                                     scale + ", " + seed(node) + ")";
            return output == 1
                       ? "w_cell_color(" + site + ", " + seed(node) + ")"
                       : site + " / " + scale;
        }
        case Kind::separate:
            return "vec3(" + under(node) + (output == 1 ? ".y)" : ".z)");
        case Kind::gradient_texture:
        case Kind::wave:
            return "vec3(" + first + ".x)";
        case Kind::magic:
            return "vec3(w_avg(" + first + "))";
        case Kind::checker:
            return "vec3(w_checker(" + scaled(node, 5.F) + "))";
        case Kind::brick:
            return "vec3(" + brick(node) + ".y)";
        case Kind::white_noise: {
            const std::string at = coords(node);
            return "vec3(w_white(" + at + ", 1u), w_white(" + at +
                   ", 2u), w_white(" + at + ", 3u))";
        }
        case Kind::vector_math: {
            const std::string op = word(node, "op", "add");
            return op == "dot" || op == "length" || op == "distance"
                       ? "vec3(" + first + ".x)"
                       : "vec3(0.0)";
        }
        default:
            return first;
        }
    }

    std::string sky(const Graph::Node &node) {
        return "w_sky(d, " +
               dir(node, "sun_elevation", "sun_azimuth", 30.F, 45.F) + ", " +
               num(node, "air", 1.F) + ", " + num(node, "dust", 1.F) + ", " +
               num(node, "altitude", 200.F) + ", " +
               num(node, "sun_intensity", 20.F) + ", " +
               col(node, "ground", {0.12F, 0.11F, 0.1F}) + ", cos(" +
               num(node, "sun_size", 0.53F) + " * 0.5 * W_DEG))";
    }

    std::string clouds(const Graph::Node &node) {
        const std::string shape =
            "WShape(" +
            dir(node, "swirl_elevation", "swirl_azimuth", 90.F, 0.F) + ", " +
            num(node, "swirl", 0.F) + " * W_DEG * 360.0, " +
            at_least(node, "swirl_radius", 60.F, 1.F) + " * W_DEG, " +
            num(node, "scale", 1.F) + ", " + num(node, "warp", 0.F) + ", " +
            num(node, "height", 1.F) + ", " + num(node, "dome", 0.F) +
            " > 0.5, " + col(node, "wind", {0.F, 0.F, 0.F}) + ".xy)";
        const Color lit_color = color(node, "color", {1.F, 0.98F, 0.95F});
        const std::string tint = col(node, "color", lit_color);
        const std::string rim =
            link(node, "rim_color") || node.colors.contains("rim_color")
                ? col(node, "rim_color", lit_color)
                : tint;
        return "w_clouds(" + under(node) + ", d, " + row(node, 0.F) + ", " +
               shape + ", " + num(node, "coverage", 0.5F) + ", " +
               at_least(node, "softness", 0.2F, 1e-3F) + ", " +
               whole(node, "detail", 6.F, 1.F, 12.F) + ", " +
               clamped(node, "billow", 0.F, 0.F, 1.F) + ", " +
               num(node, "brightness", 1.5F) + ", " +
               clamped(node, "opacity", 1.F, 0.F, 1.F) + ", " +
               num(node, "rim", 1.F) + ", " + tint + ", " +
               col(node, "shadow", {0.45F, 0.5F, 0.6F}) + ", " + rim + ", " +
               dir(node, "sun_elevation", "sun_azimuth", 30.F, 45.F) + ")";
    }

    std::string cloud_volume(const Graph::Node &node) {
        const std::string base = num(node, "base", 1500.F);
        const std::string volume =
            "WVolume(" +
            dir(node, "sun_elevation", "sun_azimuth", 30.F, 45.F) + ", " +
            col(node, "sun_color", {1.F, 0.95F, 0.9F}) + ", " +
            col(node, "ambient", {0.2F, 0.22F, 0.27F}) + ", " + base +
            ", max(" + num(node, "top", 4000.F) + ", " + base + " + 100.0), " +
            at_least(node, "scale", 3000.F, 10.F) + ", " +
            num(node, "coverage", 0.5F) + ", " + num(node, "density", 0.02F) +
            ", " + clamped(node, "billow", 0.5F, 0.F, 1.F) + ", " +
            num(node, "warp", 0.F) + ", " +
            whole(node, "detail", 5.F, 1.F, 8.F) + ", " +
            num(node, "swirl", 0.F) + ", " +
            at_least(node, "swirl_radius", 8000.F, 1.F) + ", w_swirl_centre(" +
            dir(node, "swirl_elevation", "swirl_azimuth", 90.F, 0.F) + ", " +
            base + "), " + num(node, "absorb", 0.5F) + ", " +
            clamped(node, "forward", 0.6F, -0.95F, 0.95F) + ", " +
            at_least(node, "distance", 50000.F, 1000.F) + ", " +
            whole(node, "steps", 48.F, 4.F, 256.F) + ", " +
            num(node, "brightness", 1.F) + ", " +
            at_least(node, "contrast", 1.F, 0.F) + ", " + row(node, 0.F) + ")";
        return "w_cloud_volume(" + under(node) + ", d, " + volume +
               ", jitter)";
    }

    std::string moon(const Graph::Node &node) {
        const Color base = color(node, "color", {1.F, 0.96F, 0.88F});
        const std::string tint = col(node, "color", base);
        const std::string halo =
            link(node, "halo_color") || node.colors.contains("halo_color")
                ? col(node, "halo_color", base)
                : tint;
        return "w_moon(" + under(node) + ", d, " + row(node, 3.F) + ", " +
               dir(node, "elevation", "azimuth", 25.F, 0.F) + ", " +
               num(node, "size", 12.F) + " * 0.5 * W_DEG, " +
               num(node, "intensity", 6.F) + ", " +
               clamped(node, "texture", 0.6F, 0.F, 1.F) + ", " +
               num(node, "glow", 0.4F) + ", " +
               at_least(node, "halo_size", 30.F, 0.1F) + " * W_DEG, " + tint +
               ", " + halo + ", pixel)";
    }

    // A curve's points and handles in the parameters: where they start,
    // and how many points.
    std::string curve(const Graph::Node &node, std::string_view name) {
        const auto at = node.curves.find(name);
        const CurvePoints points = at != node.curves.end()
                                       ? at->second
                                       : CurvePoints{{0.F, 0.F}, {1.F, 1.F}};
        const auto handles = curve_handles(points);
        const std::size_t start = values_.size();
        for (std::size_t i = 0; i < points.size(); ++i) {
            (void)lit(points[i][0]);
            (void)lit(points[i][1]);
            for (const float v :
                 i < handles.size() ? handles[i] : std::array<float, 4>{})
                (void)lit(v);
        }
        return std::to_string(start) + ", " + std::to_string(points.size());
    }

    std::string color_ramp(const Graph::Node &node) {
        // Written out stop by stop: below the first, between each pair,
        // above the last.
        const std::string t = under(node) + ".x";
        const auto &stops = node.stops;
        std::vector<std::string> at, c;
        for (const auto &[position, tint] : stops) {
            at.push_back(lit(position));
            c.push_back(vec(tint));
        }
        std::string e = c.back();
        for (std::size_t s = stops.size() - 1; s > 0; --s) {
            const std::string u = "clamp((" + t + " - " + at[s - 1] +
                                  ") / max(" + at[s] + " - " + at[s - 1] +
                                  ", 1e-6), 0.0, 1.0)";
            e = "(" + t + " <= " + at[s] + " ? mix(" + c[s - 1] + ", " + c[s] +
                ", " + u + ") : " + e + ")";
        }
        return "(" + t + " <= " + at.front() + " ? " + c.front() + " : " + e +
               ")";
    }

    std::string mix(const Graph::Node &node) {
        const std::string a = col(node, "a", {0.F, 0.F, 0.F});
        const std::string b = col(node, "b", {0.F, 0.F, 0.F});
        const std::string blend =
            substitute(glsl_of(blends(), word(node, "blend", "mix")), a, b);
        return "mix(" + a + ", " + blend + ", clamp(" +
               col(node, "fac", {1.F, 1.F, 1.F}) + ".x, 0.0, 1.0))";
    }
};

} // namespace

std::vector<std::string> word_choices(std::string_view type,
                                      std::string_view key) {
    std::vector<std::string> out;
    if (const auto *table = choices_for(type, key))
        for (const auto &[name, glsl] : *table)
            out.emplace_back(name);
    return out;
}

namespace {} // namespace

Shader shader(const Graph &graph) { return Writer(graph).run(); }

} // namespace dcc::world
