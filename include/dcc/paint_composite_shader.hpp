#pragma once
namespace dcc {
// Shared with the GPU integration test. Derived display gutters leave undo
// and saved layer pixels exact. Texture units: layer channels 0-6, UV
// coverage 7, the backdrop 8-14, the layer mask 15 -- all sixteen that
// OpenGL 3.3 guarantees a fragment shader.
inline constexpr const char *kPaintCompositeVertex = R"(#version 330 core
out vec2 v_uv;
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  v_uv = p;
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
inline constexpr const char *kPaintCompositeFragment = R"(#version 330 core
in vec2 v_uv;
uniform sampler2D layer_channel[7];
uniform float channel_alpha[7];
uniform sampler2D uv_coverage;
uniform bool pad_uv;
// Only empty atlas texels borrow colour; occupied islands are never
// overwritten.
// Two texels cover the bilinear footprint of the unmipped paint textures.
vec2 padded_uv() {
  if (!pad_uv) return v_uv;
  ivec2 size = textureSize(uv_coverage, 0);
  ivec2 p = clamp(ivec2(v_uv * vec2(size)), ivec2(0), size - 1);
  if (texelFetch(uv_coverage, p, 0).r > 0.0) return v_uv;
  ivec2 nearest = p;
  int best = 100;
  for (int y = -2; y <= 2; ++y) for (int x = -2; x <= 2; ++x) {
    ivec2 q = p + ivec2(x, y);
    int d = x*x + y*y;
    if (d >= best || any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q,
        size))) continue;
    if (texelFetch(uv_coverage, q, 0).r > 0.0) { nearest = q; best = d; }
  }
  return best == 100 ? v_uv : (vec2(nearest) + 0.5) / vec2(size);
}
// One layer over what the stack below it composited to, in the layer's
// blend mode -- the GLSL twin of dcc::blend_premultiplied. The stack is built
// by ping-ponging two target sets, so the backdrop is read, never blended by
// fixed function, which is what lets the separable modes and masks exist.
// With has_below false the layer lands over transparent: plain `src`.
uniform sampler2D below[7];
uniform bool has_below;
uniform sampler2D layer_mask;
uniform bool use_mask;
uniform int blend_mode;
float separable(float d, float s) {
  if (blend_mode == 4) return d <= 0.5 ? 2.0 * d * s
                                       : 1.0 - 2.0 * (1.0 - d) * (1.0 - s);
  if (blend_mode == 5) return (1.0 - 2.0 * s) * d * d + 2.0 * s * d;
  if (blend_mode == 6) return min(d, s);
  if (blend_mode == 7) return max(d, s);
  if (blend_mode == 8) return abs(d - s);
  if (blend_mode == 9) return max(d - s, 0.0);
  return s;
}
vec4 compose(vec4 d, vec4 s) {
  if (blend_mode == 1) return s * d + d * (1.0 - s.a);
  if (blend_mode == 2) return s + d;
  if (blend_mode == 3) return s + d * (vec4(1.0) - s);
  if (blend_mode == 0) return s + d * (1.0 - s.a);
  vec3 sc = s.a > 0.0 ? s.rgb / s.a : vec3(0.0);
  vec3 dc = d.a > 0.0 ? d.rgb / d.a : vec3(0.0);
  vec3 b = vec3(separable(dc.r, sc.r), separable(dc.g, sc.g),
                separable(dc.b, sc.b));
  return vec4(s.rgb * (1.0 - d.a) + d.rgb * (1.0 - s.a) + s.a * d.a * b,
              s.a + d.a * (1.0 - s.a));
}
// A filter layer (filter_kind is dcc::LayerFilterKind plus one; 0, the
// default a program that never sets it gets, is none) has no texels:
// each channel is the backdrop moved towards its filtered self by the
// layer's alpha for that channel (zero where the filter is not set) times its
// mask -- the GLSL twin of dcc::filter_over.
uniform int filter_kind;
uniform float filter_levels[5]; // in low, in high, gamma, out low, out high
uniform vec3 filter_hsv;        // hue turns, saturation, value
vec3 to_hsv(vec3 c) {
  float hi = max(c.r, max(c.g, c.b)), lo = min(c.r, min(c.g, c.b));
  float d = hi - lo, h = 0.0;
  if (d > 0.0) {
    if (hi == c.r) h = (c.g - c.b) / d;
    else if (hi == c.g) h = 2.0 + (c.b - c.r) / d;
    else h = 4.0 + (c.r - c.g) / d;
    h /= 6.0;
    h -= floor(h);
  }
  return vec3(h, hi > 0.0 ? d / hi : 0.0, hi);
}
vec3 from_hsv(vec3 hsv) {
  vec3 k = mod(vec3(5.0, 3.0, 1.0) + hsv.x * 6.0, 6.0);
  return hsv.z - hsv.z * hsv.y * clamp(min(k, 4.0 - k), 0.0, 1.0);
}
vec4 filtered(vec4 t) {
  if (!(t.a > 0.0)) return t;
  vec3 c = clamp(t.rgb / t.a, 0.0, 1.0);
  if (filter_kind == 1) {
    c = clamp((c - filter_levels[0]) / (filter_levels[1] - filter_levels[0]),
              0.0, 1.0);
    c = pow(c, vec3(1.0 / filter_levels[2]));
    c = filter_levels[3] + c * (filter_levels[4] - filter_levels[3]);
  } else if (filter_kind == 2) {
    vec3 hsv = to_hsv(c);
    hsv.x = hsv.x + filter_hsv.x - floor(hsv.x + filter_hsv.x);
    hsv.y = clamp(hsv.y * filter_hsv.y, 0.0, 1.0);
    hsv.z = clamp(hsv.z * filter_hsv.z, 0.0, 1.0);
    c = from_hsv(hsv);
  } else if (filter_kind == 3) {
    c = 1.0 - c;
  }
  return vec4(c * t.a, t.a);
}
vec4 filter_over(vec4 below, float k) {
  vec4 to = filtered(below);
  return vec4(mix(below.rgb, to.rgb, clamp(k, 0.0, 1.0)), below.a);
}
layout(location=0) out vec4 out_base;
layout(location=1) out vec4 out_roughness;
layout(location=2) out vec4 out_metallic;
layout(location=3) out vec4 out_normal;
layout(location=4) out vec4 out_height;
layout(location=5) out vec4 out_emissive;
layout(location=6) out vec4 out_subsurface;
#define LAYER(c) (texture(layer_channel[c], sample_uv) * channel_alpha[c] \
                  * coverage)
#define BELOW(c) (has_below ? texelFetch(below[c], texel, 0) : vec4(0.0))
#define FILTERED(c) filter_over(BELOW(c), channel_alpha[c] * coverage)
void main() {
  vec2 sample_uv = padded_uv();
  float coverage = use_mask ? texture(layer_mask, sample_uv).r : 1.0;
  ivec2 texel = ivec2(gl_FragCoord.xy);
  if (filter_kind > 0) {
    out_base = FILTERED(0);
    out_roughness = FILTERED(1);
    out_metallic = FILTERED(2);
    out_normal = FILTERED(3);
    out_height = FILTERED(4);
    out_emissive = FILTERED(5);
    out_subsurface = FILTERED(6);
    return;
  }
  out_base = compose(BELOW(0), LAYER(0));
  out_roughness = compose(BELOW(1), LAYER(1));
  out_metallic = compose(BELOW(2), LAYER(2));
  out_normal = compose(BELOW(3), LAYER(3));
  out_height = compose(BELOW(4), LAYER(4));
  out_emissive = compose(BELOW(5), LAYER(5));
  out_subsurface = compose(BELOW(6), LAYER(6));
}
)";
// A spatial filter layer (blur, sharpen) is the composite pass copying the
// backdrop, then per channel it is set on: one kernel pass along rows and
// one along columns over the premultiplied backdrop (float targets, so the
// pass between them loses nothing), then kPaintSpatialFragment into that
// channel's attachment alone. Twins of dcc::blur_premultiplied and
// dcc::apply_spatial_filter; weights are dcc::filter_kernel's.
inline constexpr const char *kPaintBlurFragment = R"(#version 330 core
uniform sampler2D source;
uniform ivec2 direction;
uniform int radius;
uniform float weights[65];
out vec4 sum;
void main() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  ivec2 size = textureSize(source, 0);
  vec4 total = vec4(0.0);
  for (int k = -radius; k <= radius; ++k) {
    ivec2 q = clamp(p + direction * k, ivec2(0), size - 1);
    total += weights[abs(k)] * texelFetch(source, q, 0);
  }
  sum = total;
}
)";
inline constexpr const char *kPaintSpatialFragment = R"(#version 330 core
uniform sampler2D below_channel;
uniform sampler2D blurred;
uniform sampler2D layer_mask;
uniform bool use_mask;
uniform float alpha;
uniform int kind;     // 0 blur, 1 sharpen
uniform float amount;
out vec4 result;
void main() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  vec4 t = texelFetch(below_channel, p, 0);
  vec4 b = texelFetch(blurred, p, 0);
  float k = clamp(alpha * (use_mask ? texelFetch(layer_mask, p, 0).r : 1.0),
                  0.0, 1.0);
  if (!(t.a > 0.0)) { result = t; return; }
  vec3 own = t.rgb / t.a;
  vec3 around = b.a > 0.0 ? b.rgb / b.a : vec3(0.0);
  vec3 c = kind == 0 ? around : own + amount * (own - around);
  vec4 to = vec4(clamp(c, 0.0, 1.0) * t.a, t.a);
  result = vec4(mix(t.rgb, to.rgb, k), t.a);
}
)";
inline constexpr const char *kPaintUvMaskVertex = R"(#version 330 core
layout(location=2) in vec2 a_uv;
void main() { gl_Position = vec4(a_uv * 2.0 - 1.0, 0.0, 1.0); }
)";
inline constexpr const char *kPaintUvMaskFragment = R"(#version 330 core
layout(location=0) out vec4 mask;
void main() { mask = vec4(1.0); }
)";
} // namespace dcc
