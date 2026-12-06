// Shared by both GPU tracers: src/path_trace*.cpp ported to GLSL term for
// term, so both converge to the CPU tracer's images. Needs Hit, intersect()
// and occluded() from the tracer's own traversal.
// ---- environment -----------------------------------------------------------
vec3 to_probe(vec3 w) { return vec3(w.x, -w.z, w.y); }
vec3 probe_to_world(vec3 p) { return vec3(p.x, p.z, -p.y); }
vec3 env_texel(int x, int y) { return f3(texelFetch(t_env, y * u_env_w + x)); }
// The background's, after the environment's: what camera rays see.
vec3 env_texel_from(int base, int x, int y) {
  return f3(texelFetch(t_env, base + y * u_env_w + x));
}
float cdf(usamplerBuffer b, int i) { return uintBitsToFloat(texelFetch(b, i).x); }

int wrap_index(int v, int n) { return v - n * int(floor(float(v) / float(n))); }

// Bilinear over the texels from `base`: 0 the environment, past it the
// background.
vec3 env_lookup(vec3 dir, int base) {
  if (u_env_w == 0) return vec3(0.0);
  vec3 d = normalize(to_probe(dir));
  float phi = atan(d.y, d.x);
  if (phi < 0.0) phi += 2.0 * PI;
  float theta = acos(clamp(d.z, -1.0, 1.0));
  float fx = phi * float(u_env_w) / (2.0 * PI) - 0.5;
  float fy = theta * float(u_env_h) / PI - 0.5;
  float x0 = floor(fx), y0 = floor(fy);
  float tx = fx - x0, ty = fy - y0;
  int xa = wrap_index(int(x0), u_env_w), xb = wrap_index(int(x0) + 1, u_env_w);
  int ya = clamp(int(y0), 0, u_env_h - 1), yb = clamp(int(y0) + 1, 0, u_env_h - 1);
  return env_texel_from(base, xa, ya) * ((1.0 - tx) * (1.0 - ty)) +
         env_texel_from(base, xb, ya) * (tx * (1.0 - ty)) +
         env_texel_from(base, xa, yb) * ((1.0 - tx) * ty) +
         env_texel_from(base, xb, yb) * (tx * ty);
}
vec3 env_radiance(vec3 dir) { return env_lookup(dir, 0); }
// What a camera ray that misses sees: the background, where the world
// gives one (a world graph's Light Path), else the environment.
vec3 background_radiance(vec3 dir) {
  return env_lookup(dir, u_env_bg == 1 ? u_env_w * u_env_h : 0);
}

float texel_weight(int x, int y) {
  float s = sin((float(y) + 0.5) * PI / float(u_env_h));
  return max(lum(env_texel(x, y)), 0.0) * s;
}

float texel_pdf(int x, int y, float sin_theta) {
  if (sin_theta <= 1e-6) return 0.0;
  float p = texel_weight(x, y) / u_env_total;
  return p * float(u_env_w) * float(u_env_h) / (2.0 * PI * PI * sin_theta);
}

float env_pdf(vec3 dir) {
  if (u_env_total <= 0.0) return 0.0;
  vec3 d = normalize(to_probe(dir));
  float phi = atan(d.y, d.x);
  if (phi < 0.0) phi += 2.0 * PI;
  float theta = acos(clamp(d.z, -1.0, 1.0));
  int x = min(int(phi / (2.0 * PI) * float(u_env_w)), u_env_w - 1);
  int y = min(int(theta / PI * float(u_env_h)), u_env_h - 1);
  return texel_pdf(x, y, length(d.xy));
}

// First index i in [0, count) with cdf[base + i + 1] > u.
int search(usamplerBuffer b, int base, int count, float u) {
  int lo = 0, hi = count - 1;
  while (lo < hi) {
    int mid = (lo + hi) / 2;
    if (cdf(b, base + mid + 1) > u) hi = mid;
    else lo = mid + 1;
  }
  return lo;
}

float remainder_in(float lo, float hi, float value) {
  float span = hi - lo;
  float f = span > 0.0 ? (value - lo) / span : 0.5;
  return clamp(f, 1e-3, 1.0 - 1e-3);
}

bool sample_env(out vec3 dir, out vec3 radiance, out float pdf) {
  dir = vec3(0.0);
  radiance = vec3(0.0);
  pdf = 0.0;
  if (u_env_total <= 0.0) return false;
  float u1 = rnd(), u2 = rnd();
  float target_row = u1 * u_env_total;
  int y = search(t_marginal, 0, u_env_h, target_row);
  int base = y * (u_env_w + 1);
  float target_col = u2 * cdf(t_rows, base + u_env_w);
  int x = search(t_rows, base, u_env_w, target_col);
  float fy = remainder_in(cdf(t_marginal, y), cdf(t_marginal, y + 1), target_row);
  float fx = remainder_in(cdf(t_rows, base + x), cdf(t_rows, base + x + 1), target_col);
  float theta = (float(y) + fy) * PI / float(u_env_h);
  float phi = (float(x) + fx) * 2.0 * PI / float(u_env_w);
  float st = sin(theta);
  dir = normalize(probe_to_world(vec3(st * cos(phi), st * sin(phi), cos(theta))));
  radiance = env_radiance(dir);
  pdf = texel_pdf(x, y, st);
  return pdf > 0.0;
}

// ---- materials -------------------------------------------------------------
vec4 tex_fetch(uvec4 info, int x, int y) {
  int w = int(info.y), h = int(info.z);
  return texel_at(int(info.x) + wrap_index(y, h) * w + wrap_index(x, w));
}

vec4 tex_sample(int t, vec2 uv) {
  uvec4 info = texelFetch(t_texinfo, t);
  float fx = uv.x * float(info.y) - 0.5;
  float fy = uv.y * float(info.z) - 0.5;
  float x0 = floor(fx), y0 = floor(fy);
  float tx = fx - x0, ty = fy - y0;
  int ix = int(x0), iy = int(y0);
  vec4 top = mix(tex_fetch(info, ix, iy), tex_fetch(info, ix + 1, iy), tx);
  vec4 bottom = mix(tex_fetch(info, ix, iy + 1), tex_fetch(info, ix + 1, iy + 1), tx);
  return mix(top, bottom, ty);
}

vec3 to_linear(vec3 c) { return pow(max(c, vec3(0.0)), vec3(2.2)); }

struct Surface {
  vec3 pos, ng, n, base, emission, sss_radius;
  float rough, metal, sss;
  bool diffuse_only;
  // As SurfacePoint in src/path_trace_internal.hpp.
  float alpha;
  int alpha_mode; // 0 opaque, 1 clip, 2 blend
  float alpha_cutoff;
  vec3 f0_d;
  float transmission, eta;
  bool inside;
  float coat, coat_alpha, sheen, sheen_alpha;
  vec3 sheen_tint;
  int material; // -1 for a volume point
  // The volumes the point is in (MediumStack), and whether it is a
  // scattering point inside them with this phase anisotropy.
  int media[4];
  int media_count;
  bool medium;
  float anisotropy;
  bool catcher; // a shadow catcher being measured (SurfacePoint::catcher)
};

// ---- volumes (src/path_trace.cpp) ------------------------------------------
// The material table's volume texels (trace::kGpuMaterialTexels).
uint volume_flags(int m) { return texelFetch(t_materials, m * MATERIAL_TEXELS + 9).w; }
bool material_has_volume(int m) { return (volume_flags(m) & 1u) != 0u; }
bool material_has_surface(int m) { return (volume_flags(m) & 2u) != 0u; }
vec3 sigma_s_of(int m) { return f3(texelFetch(t_materials, m * MATERIAL_TEXELS + 9)); }
vec3 sigma_t_of(int m) { return f3(texelFetch(t_materials, m * MATERIAL_TEXELS + 10)); }
float anisotropy_of(int m) {
  return uintBitsToFloat(texelFetch(t_materials, m * MATERIAL_TEXELS + 10).w);
}
vec3 volume_emission_of(int m) { return f3(texelFetch(t_materials, m * MATERIAL_TEXELS + 11)); }

void media_enter(inout int media[4], inout int count, int m) {
  for (int i = 0; i < count; ++i)
    if (media[i] == m) return;
  if (count < 4) {
    media[count] = m;
    ++count;
  }
}

void media_leave(inout int media[4], inout int count, int m) {
  for (int i = 0; i < count; ++i)
    if (media[i] == m) {
      --count;
      media[i] = media[count];
      return;
    }
}

// medium_sum.
void medium_sum(int media[4], int count, out vec3 ss, out vec3 st, out vec3 em) {
  ss = vec3(0.0);
  st = vec3(0.0);
  em = vec3(0.0);
  for (int i = 0; i < count; ++i) {
    ss += sigma_s_of(media[i]);
    st += sigma_t_of(media[i]);
    em += volume_emission_of(media[i]);
  }
}

// Spelled out: NVIDIA's compiler rejects m2[c] once inlining makes c a
// constant past the end, even in a branch that cannot run.
uint map_of(uvec4 m2, uvec4 m3, int c) {
  if (c == 0) return m2.x;
  if (c == 1) return m2.y;
  if (c == 2) return m2.z;
  if (c == 3) return m2.w;
  if (c == 4) return m3.x;
  if (c == 5) return m3.y;
  if (c == 6) return m3.z;
  return NO_MAP;
}

vec3 perturbed(uvec4 m2, uvec4 m3, vec2 uv, vec3 n, vec3 e1, vec3 e2,
               vec2 d1, vec2 d2) {
  vec3 t, b;
  float det = d1.x * d2.y - d2.x * d1.y;
  if (abs(det) < 1e-12) {
    basis(n, t, b);
  } else {
    float r = 1.0 / det;
    t = (e1 * d2.y - e2 * d1.y) * r;
    b = (e2 * d1.x - e1 * d2.x) * r;
    t = normalize(t - n * dot(n, t));
    b = normalize(b - n * dot(n, b) - t * dot(t, b));
  }
  vec3 tn = vec3(0.0, 0.0, 1.0);
  uint nm = map_of(m2, m3, 3), hm = map_of(m2, m3, 4);
  if (nm != NO_MAP) tn = tex_sample(int(nm), uv).xyz * 2.0 - 1.0;
  if (hm != NO_MAP) {
    uvec4 info = texelFetch(t_texinfo, int(hm));
    float du = 1.0 / float(info.y), dv = 1.0 / float(info.z);
    tn.x -= (tex_sample(int(hm), uv + vec2(du, 0.0)).x -
             tex_sample(int(hm), uv - vec2(du, 0.0)).x) * 0.5 * u_height_strength;
    tn.y -= (tex_sample(int(hm), uv + vec2(0.0, dv)).x -
             tex_sample(int(hm), uv - vec2(0.0, dv)).x) * 0.5 * u_height_strength;
  }
  return normalize(t * tn.x + b * tn.y + n * tn.z);
}

// A material's emission at `uv`: its emissive map or colour, times its
// strength (resolve_material in src/path_trace_shading.cpp).
// m12.x is the painted strength map (0..1 of kTraceEmissionStrengthRange).
vec3 emission_of(uvec4 m2, uvec4 m3, vec4 m4, uvec4 m12, vec2 uv) {
  uint em = map_of(m2, m3, 5);
  vec3 emission = em != NO_MAP ? to_linear(tex_sample(int(em), uv).rgb) : m4.rgb;
  // Premultiplied: an unpainted texel is the material's own strength.
  float strength = m4.a;
  if (m12.x != NO_MAP) {
    vec4 s = tex_sample(int(m12.x), uv);
    strength = s.r * 10.0 + m4.a * (1.0 - s.a);
  }
  return emission * (strength * u_emission_strength);
}

// The emission of triangle `i` at barycentrics (u, v), as resolve finds it.
vec3 triangle_emission(int i, float u, float v) {
  uvec4 s0 = texelFetch(t_shading, i * 5);
  uvec4 s3 = texelFetch(t_shading, i * 5 + 3);
  uvec4 s4 = texelFetch(t_shading, i * 5 + 4);
  vec2 uv = uintBitsToFloat(s3.xy) * (1.0 - u - v) +
            uintBitsToFloat(s3.zw) * u + uintBitsToFloat(s4.xy) * v;
  int m = int(s0.w) * MATERIAL_TEXELS;
  return emission_of(texelFetch(t_materials, m + 2), texelFetch(t_materials, m + 3),
                     uintBitsToFloat(texelFetch(t_materials, m + 4)),
                     texelFetch(t_materials, m + 12), uv);
}

// Voxel paint a mesh carries (GpuScenePack::paint): word 0 the triangles it
// covers (0 when nothing is painted), word 1 where the detail patterns'
// heights start, words 2 and 3 where the custom relief's table and tiles
// start (path_trace_relief.glsl), then a word per triangle, the index of its paint or
// NO_MAP, then PAINT_WORDS per painted triangle: its three corners'
// PreviewVertexMaterial (five words each), their positions and normals in
// the object's space, and the object's normal matrix. Blended over the
// resolved material by its painted weight, as apply_paint in
// src/path_trace_shading.cpp; its detail as dcc::detail_normal bends it.
const int PAINT_WORDS = 42;
vec4 paint_bytes(int at) {
  // By hand: GLSL 3.30, the OpenGL walk's, has no unpackUnorm4x8.
  uint b = paint_word(at);
  return vec4(float(b & 255u), float((b >> 8u) & 255u), float((b >> 16u) & 255u),
              float(b >> 24u)) * (1.0 / 255.0);
}
vec3 paint_vec3(int at) {
  return vec3(uintBitsToFloat(paint_word(at)), uintBitsToFloat(paint_word(at + 1)),
              uintBitsToFloat(paint_word(at + 2)));
}
// A pattern's height at texel (x, y), wrapping, 0..1.
float detail_texel(int base, int pattern, int x, int y) {
  x &= 255;
  y &= 255;
  int i = y * 256 + x;
  uint word = paint_word(base + (pattern - 1) * 16384 + i / 4);
  return float((word >> uint((i & 3) * 8)) & 255u) * (1.0 / 255.0);
}
float detail_height(int base, int pattern, float u, float v) {
  float fx = u * 256.0 - 0.5, fy = v * 256.0 - 0.5;
  float ix = floor(fx), iy = floor(fy);
  float tx = fx - ix, ty = fy - iy;
  int x = int(ix), y = int(iy);
  float a = detail_texel(base, pattern, x, y), b = detail_texel(base, pattern, x + 1, y);
  float c = detail_texel(base, pattern, x, y + 1), d = detail_texel(base, pattern, x + 1, y + 1);
  return mix(mix(a, b, tx), mix(c, d, tx), ty);
}
vec2 detail_gradient(int base, int pattern, vec2 uv) {
  float e = 1.0 / 256.0;
  return vec2(detail_height(base, pattern, uv.x + e, uv.y) - detail_height(base, pattern, uv.x - e, uv.y),
              detail_height(base, pattern, uv.x, uv.y + e) - detail_height(base, pattern, uv.x, uv.y - e)) /
         (2.0 * e);
}
void apply_paint(int tri, float w, float u, float v, inout Surface p) {
  int covered = int(paint_word(0));
  if (tri >= covered) return;
  uint at = paint_word(4 + tri);
  if (at == NO_MAP) return;
  int c0 = 4 + covered + int(at) * PAINT_WORDS;
  // Custom relief first, painted or not: the last corner's layer, bent in
  // the object's own space as dcc::ReliefSampler bends it.
  uint layer = paint_word(c0 + 14) >> 24u;
  // Its paint too, laid over the voxels' below.
  vec4 rpaint = vec4(0.0);
  vec2 rrm = vec2(0.0);
  if (layer != 0u && paint_word(2) != 0u) {
    vec3 rp = paint_vec3(c0 + 15) * w + paint_vec3(c0 + 18) * u + paint_vec3(c0 + 21) * v;
    vec3 rn = paint_vec3(c0 + 24) * w + paint_vec3(c0 + 27) * u + paint_vec3(c0 + 30) * v;
    if (dot(rn, rn) > 1e-20) {
      rn = normalize(rn);
      rpaint = relief_paint(layer, rp, rn, rrm);
      vec3 bent = relief_bend(layer, rp, rn);
      mat3 rel_world = mat3(paint_vec3(c0 + 33), paint_vec3(c0 + 36), paint_vec3(c0 + 39));
      vec3 rfrom = normalize(rel_world * rn);
      vec3 rdelta = normalize(rel_world * bent) - rfrom;
      if (dot(p.n, rfrom) < 0.0) rdelta = -rdelta;
      p.n = normalize(p.n + rdelta);
    }
  }
  vec4 b0 = paint_bytes(c0) * w + paint_bytes(c0 + 5) * u + paint_bytes(c0 + 10) * v;
  vec4 b1 = paint_bytes(c0 + 1) * w + paint_bytes(c0 + 6) * u + paint_bytes(c0 + 11) * v;
  vec4 b2 = paint_bytes(c0 + 2) * w + paint_bytes(c0 + 7) * u + paint_bytes(c0 + 12) * v;
  vec4 b3 = paint_bytes(c0 + 3) * w + paint_bytes(c0 + 8) * u + paint_bytes(c0 + 13) * v;
  float weight = clamp(b1.z, 0.0, 1.0);
  if (weight > 0.0) {
    p.base = mix(p.base, to_linear(b0.rgb), weight);
    p.rough = clamp(mix(p.rough, b1.y, weight), 0.045, 1.0);
    float own_sss = p.metal < 1.0 ? p.sss / (1.0 - p.metal) : 0.0;
    p.metal = clamp(mix(p.metal, b1.x, weight), 0.0, 1.0);
    p.emission = mix(p.emission, to_linear(b2.rgb) * (b2.a * 10.0 * u_emission_strength), weight);
    p.sss = clamp(mix(own_sss, b3.x, weight), 0.0, 1.0) * (1.0 - p.metal);
    p.sss_radius = mix(p.sss_radius, b3.yzw * (b1.w * u_sss_scale), weight);
  }
  // Relief paint over all of it, as dcc's apply_relief_paint lays it.
  if (rpaint.a > 0.0) {
    p.base = mix(p.base, to_linear(rpaint.rgb), rpaint.a);
    p.rough = clamp(mix(p.rough, max(rrm.x, 0.045), rpaint.a), 0.045, 1.0);
    float before = p.metal;
    p.metal = clamp(mix(before, rrm.y, rpaint.a), 0.0, 1.0);
    if (before < 1.0) p.sss *= (1.0 - p.metal) / (1.0 - before);
  }
  if (!(weight > 0.0)) return;
  // Detail: the last corner's pattern, depth and size (the viewport's flat
  // attribute), triplanar in the object's own space.
  int base = int(paint_word(1));
  uint lead = paint_word(c0 + 14);
  int pattern = int(lead & 255u);
  if (base == 0 || pattern == 0) return;
  float depth = floor(float((lead >> 8u) & 255u) * weight + 0.5);
  float tile = 0.002 * exp2(float((lead >> 16u) & 255u) / 24.0);
  float k = depth * (1.0 / 255.0) * (1.2 / 16.0);
  if (!(k > 0.0)) return;
  vec3 lp = paint_vec3(c0 + 15) * w + paint_vec3(c0 + 18) * u + paint_vec3(c0 + 21) * v;
  vec3 n = paint_vec3(c0 + 24) * w + paint_vec3(c0 + 27) * u + paint_vec3(c0 + 30) * v;
  if (!(dot(n, n) > 1e-20)) return;
  n = normalize(n);
  vec3 wt = n * n;
  wt *= wt;
  wt /= max(wt.x + wt.y + wt.z, 1e-12);
  vec3 q = lp / tile;
  vec3 g = vec3(0.0);
  vec2 d = detail_gradient(base, pattern, q.yz);
  g.y += wt.x * d.x; g.z += wt.x * d.y;
  d = detail_gradient(base, pattern, q.xz);
  g.x += wt.y * d.x; g.z += wt.y * d.y;
  d = detail_gradient(base, pattern, q.xy);
  g.x += wt.z * d.x; g.y += wt.z * d.y;
  g -= dot(g, n) * n;
  vec3 bent = normalize(n - k * g);
  mat3 to_world = mat3(paint_vec3(c0 + 33), paint_vec3(c0 + 36), paint_vec3(c0 + 39));
  vec3 from = normalize(to_world * n);
  vec3 delta = normalize(to_world * bent) - from;
  if (dot(p.n, from) < 0.0) delta = -delta;
  p.n = normalize(p.n + delta);
}
Surface resolve(vec3 d, Hit h) {
  int i = h.tri;
  vec3 v0 = f3(texelFetch(t_tris, i * 3));
  vec3 e1 = f3(texelFetch(t_tris, i * 3 + 1));
  vec3 e2 = f3(texelFetch(t_tris, i * 3 + 2));
  uvec4 s0 = texelFetch(t_shading, i * 5);
  uvec4 s3 = texelFetch(t_shading, i * 5 + 3);
  uvec4 s4 = texelFetch(t_shading, i * 5 + 4);
  vec3 n0 = f3(s0);
  vec3 n1 = f3(texelFetch(t_shading, i * 5 + 1));
  vec3 n2 = f3(texelFetch(t_shading, i * 5 + 2));
  vec2 uv0 = uintBitsToFloat(s3.xy), uv1 = uintBitsToFloat(s3.zw);
  vec2 uv2 = uintBitsToFloat(s4.xy);
  float w = 1.0 - h.u - h.v;
  Surface p;
  p.pos = v0 + e1 * h.u + e2 * h.v;
  vec3 ng = normalize(cross(e1, e2));
  p.ng = dot(ng, d) > 0.0 ? -ng : ng;
  vec3 n = normalize(n0 * w + n1 * h.u + n2 * h.v);
  p.inside = dot(n, d) > 0.0;
  if (dot(n, p.ng) < 0.0) n = -n;
  int m = int(s0.w) * MATERIAL_TEXELS;
  uvec4 m0 = texelFetch(t_materials, m);
  uvec4 m1 = texelFetch(t_materials, m + 1);
  uvec4 m2 = texelFetch(t_materials, m + 2);
  uvec4 m3 = texelFetch(t_materials, m + 3);
  vec4 m4 = uintBitsToFloat(texelFetch(t_materials, m + 4));
  uvec4 m5 = texelFetch(t_materials, m + 5);
  vec4 m6 = uintBitsToFloat(texelFetch(t_materials, m + 6));
  vec4 m7 = uintBitsToFloat(texelFetch(t_materials, m + 7));
  vec4 m8 = uintBitsToFloat(texelFetch(t_materials, m + 8));
  uvec4 m12 = texelFetch(t_materials, m + 12);
  vec2 uv = uv0 * w + uv1 * h.u + uv2 * h.v;
  if (map_of(m2, m3, 3) != NO_MAP || map_of(m2, m3, 4) != NO_MAP)
    n = perturbed(m2, m3, uv, n, e1, e2, uv1 - uv0, uv2 - uv0);
  if (dot(n, -d) < 1e-3) n = p.ng;
  p.n = n;
  uint bm = map_of(m2, m3, 0), rm = map_of(m2, m3, 1), mm = map_of(m2, m3, 2);
  uint sm = map_of(m2, m3, 6);
  vec4 base_texel = bm != NO_MAP ? tex_sample(int(bm), uv) : vec4(1.0);
  p.base = bm != NO_MAP ? to_linear(base_texel.rgb) : f3(m0);
  p.alpha = clamp(uintBitsToFloat(m5.x) * base_texel.a, 0.0, 1.0);
  p.alpha_mode = int(m5.y);
  p.alpha_cutoff = uintBitsToFloat(m5.z);
  float rough = rm != NO_MAP ? tex_sample(int(rm), uv).r : uintBitsToFloat(m0.w);
  p.rough = clamp(rough, 0.045, 1.0);
  float metal = mm != NO_MAP ? tex_sample(int(mm), uv).r : uintBitsToFloat(m1.x);
  p.metal = clamp(metal, 0.0, 1.0);
  p.emission = emission_of(m2, m3, m4, m12, uv);
  // Words the material table spares: m1.yzw the subsurface radius, m3.w
  // its weight where no map is painted.
  float sss = sm != NO_MAP ? tex_sample(int(sm), uv).r : uintBitsToFloat(m3.w);
  p.sss = clamp(sss, 0.0, 1.0) * (1.0 - p.metal);
  // Painted radius (m12.y, a colour) and scale (m12.z, 0..1 of
  // kTraceSubsurfaceScaleRange); either alone takes the other from the
  // material's radius (resolve_material in src/path_trace_shading.cpp).
  vec3 radius = uintBitsToFloat(m1.yzw);
  if (m12.y != NO_MAP || m12.z != NO_MAP) {
    float top = max(max(radius.x, radius.y), max(radius.z, 0.0));
    vec3 colour = top > 0.0 ? radius / top : vec3(1.0, 0.2, 0.1);
    float scale = top;
    if (m12.y != NO_MAP) {
      vec4 t = tex_sample(int(m12.y), uv);
      colour = t.rgb + colour * (1.0 - t.a);
    }
    if (m12.z != NO_MAP) {
      vec4 t = tex_sample(int(m12.z), uv);
      scale = t.r + scale * (1.0 - t.a);
    }
    radius = colour * scale;
  }
  p.sss_radius = radius * u_sss_scale;
  apply_paint(i, w, h.u, h.v, p);
  p.diffuse_only = false;
  float ior = max(m6.x, 1.0001);
  float r = (m6.x - 1.0) / (m6.x + 1.0);
  p.f0_d = clamp(m8.yzw * (r * r * 2.0 * m8.x), vec3(0.0), vec3(1.0));
  p.transmission = clamp(uintBitsToFloat(m5.w), 0.0, 1.0);
  p.eta = p.inside ? 1.0 / ior : ior;
  p.coat = clamp(m6.y, 0.0, 1.0);
  float coat_rough = clamp(m6.z, 0.045, 1.0);
  p.coat_alpha = max(coat_rough * coat_rough, 1e-3);
  p.sheen = clamp(m6.w, 0.0, 1.0);
  float sheen_rough = clamp(m7.x, 0.07, 1.0);
  p.sheen_alpha = sheen_rough * sheen_rough;
  p.sheen_tint = m7.yzw;
  p.material = int(s0.w);
  for (int i = 0; i < 4; ++i) p.media[i] = 0;
  p.media_count = 0;
  p.medium = false;
  p.anisotropy = 0.0;
  p.catcher = false;
  return p;
}

bool alpha_passes(Surface p, float u) {
  if (p.alpha_mode == 1) return p.alpha < p.alpha_cutoff;
  if (p.alpha_mode == 2) return u >= p.alpha;
  return false;
}

// ---- BSDF ------------------------------------------------------------------
vec3 schlick(float c, vec3 f0) {
  float m = clamp(1.0 - c, 0.0, 1.0);
  float m5 = m * m * m * m * m;
  return f0 + (vec3(1.0) - f0) * m5;
}
float ggx_d(float noh, float a) {
  float a2 = a * a;
  float d = noh * noh * (a2 - 1.0) + 1.0;
  return a2 / max(PI * d * d, 1e-12);
}
float smith_vis(float nov, float nol, float a) {
  float a2 = a * a;
  float gv = nol * sqrt(nov * nov * (1.0 - a2) + a2);
  float gl = nov * sqrt(nol * nol * (1.0 - a2) + a2);
  return 0.5 / max(gv + gl, 1e-8);
}
float smith_g1(float nov, float a) {
  float a2 = a * a;
  return 2.0 * nov / (nov + sqrt(a2 + (1.0 - a2) * nov * nov));
}

float schlick1(float c, float f0) {
  float m = clamp(1.0 - c, 0.0, 1.0);
  float m5 = m * m * m * m * m;
  return f0 + (1.0 - f0) * m5;
}

float fresnel_dielectric(float cos_i, float eta) {
  cos_i = clamp(cos_i, -1.0, 1.0);
  if (cos_i < 0.0) {
    eta = 1.0 / eta;
    cos_i = -cos_i;
  }
  float sin2_t = (1.0 - cos_i * cos_i) / (eta * eta);
  if (sin2_t >= 1.0) return 1.0;
  float cos_t = sqrt(1.0 - sin2_t);
  float pa = (eta * cos_i - cos_t) / (eta * cos_i + cos_t);
  float pe = (cos_i - eta * cos_t) / (cos_i + eta * cos_t);
  return 0.5 * (pa * pa + pe * pe);
}

bool refract_m(vec3 wo, vec3 m, float eta, out vec3 wi) {
  float cos_i = dot(m, wo);
  if (cos_i < 0.0) {
    eta = 1.0 / eta;
    cos_i = -cos_i;
    m = -m;
  }
  float sin2_t = max(1.0 - cos_i * cos_i, 0.0) / (eta * eta);
  wi = vec3(0.0);
  if (sin2_t >= 1.0) return false;
  float cos_t = sqrt(1.0 - sin2_t);
  wi = wo * (-1.0 / eta) + m * (cos_i / eta - cos_t);
  return true;
}

const float COAT_F0 = 0.04;

float charlie_d(float noh, float a) {
  float inv = 1.0 / a;
  float sin2 = max(1.0 - noh * noh, 0.0);
  return (2.0 + inv) * pow(sin2, inv * 0.5) / (2.0 * PI);
}
float neubelt_v(float nov, float nol) {
  return 1.0 / max(4.0 * (nol + nov - nol * nov), 1e-6);
}

struct Lobes {
  vec3 f0, dalb, fv;
  float alpha, under, opaque;
  float spec, diff, sss, transmit, coat, sheen;
};

Lobes lobes(Surface p, float nov) {
  Lobes w;
  float dielectric = 1.0 - p.metal;
  float opaque_dielectric = dielectric * (1.0 - p.transmission);
  w.opaque = p.metal + opaque_dielectric;
  w.f0 = w.opaque > 0.0 ? (p.f0_d * opaque_dielectric + p.base * p.metal) * (1.0 / w.opaque)
                        : p.f0_d;
  w.dalb = p.base * opaque_dielectric;
  w.fv = schlick(nov, w.f0);
  w.alpha = max(p.rough * p.rough, 1e-3);
  w.under = 1.0 - p.coat * schlick1(nov, COAT_F0);
  float base = lum(w.dalb * (vec3(1.0) - w.fv));
  w.spec = max(lum(w.fv) * w.opaque, 1e-3) * w.under;
  w.diff = base * (1.0 - p.sss) * w.under;
  w.sss = base * p.sss * w.under;
  w.transmit = 0.0;
  if (p.transmission > 0.0) {
    float r = fresnel_dielectric(nov, p.eta);
    w.transmit = dielectric * p.transmission * w.under * (r + (1.0 - r) * max(lum(p.base), 0.05));
  }
  w.coat = p.coat * schlick1(nov, COAT_F0);
  w.sheen = p.sheen * lum(p.sheen_tint) * 0.25 * w.under;
  float total = w.spec + w.diff + w.sss + w.transmit + w.coat + w.sheen;
  w.spec /= total;
  w.diff /= total;
  w.sss /= total;
  w.transmit /= total;
  w.coat /= total;
  w.sheen /= total;
  return w;
}

bool dielectric_only(Surface p) { return p.inside && p.transmission > 0.0; }

vec3 transmission_tint(Surface p) { return p.inside ? vec3(1.0) : p.base; }

float reflect_probability(float r, vec3 tint) {
  float through = (1.0 - r) * max(lum(tint), 0.05);
  return r / max(r + through, 1e-12);
}

// pbrt-v4's rough dielectric, as eval_dielectric in path_trace_shading.cpp.
vec4 eval_dielectric(Surface p, vec3 wo, vec3 wi, float a, vec3 tint) {
  vec3 n = p.n;
  float cos_o = dot(n, wo), cos_i = dot(n, wi);
  if (cos_o <= 0.0 || cos_i == 0.0) return vec4(0.0);
  bool refl = cos_i > 0.0;
  float etap = refl ? 1.0 : p.eta;
  vec3 m = wi * etap + wo;
  if (dot(m, m) <= 1e-20) return vec4(0.0);
  m = normalize(m);
  if (dot(m, n) < 0.0) m = -m;
  if (dot(m, wi) * cos_i < 0.0 || dot(m, wo) * cos_o < 0.0) return vec4(0.0);
  float r = fresnel_dielectric(dot(wo, m), p.eta);
  float pr = reflect_probability(r, tint);
  float d = ggx_d(dot(n, m), a);
  float g1o = smith_g1(cos_o, a);
  float g = g1o * smith_g1(abs(cos_i), a);
  float d_vis = g1o / cos_o * d * abs(dot(wo, m));
  if (refl) {
    float f = d * g * r / (4.0 * cos_i * cos_o);
    return vec4(vec3(f * cos_i), d_vis / (4.0 * abs(dot(wo, m))) * pr);
  }
  float root = dot(wi, m) + dot(wo, m) / etap;
  float denom = root * root;
  if (denom <= 1e-20) return vec4(0.0);
  float t = 1.0 - r;
  float ft = t * d * g * abs(dot(wi, m) * dot(wo, m) / (cos_i * cos_o * denom)) / (etap * etap);
  return vec4(tint * (ft * abs(cos_i)), d_vis * abs(dot(wi, m)) / denom * (1.0 - pr));
}

// The part of the last eval_bsdf's value from the diffuse, sheen and
// subsurface lobes (BsdfEval::diffuse), for the passes.
vec3 g_eval_diffuse;
// The part of its pdf from lobes sampled as diffuse rays
// (BsdfEval::pdf_diffuse).
float g_eval_pdf_diffuse;

// henyey_greenstein in src/path_trace_shading.cpp.
float henyey_greenstein(float cos_theta, float g) {
  float denom = 1.0 + g * g + 2.0 * g * cos_theta;
  return (1.0 - g * g) / (4.0 * PI * denom * sqrt(max(denom, 1e-12)));
}

// f * cos in .rgb, pdf in .a
vec4 eval_bsdf(Surface p, vec3 wo, vec3 wi) {
  g_eval_diffuse = vec3(0.0);
  g_eval_pdf_diffuse = 0.0;
  if (p.medium) {
    float f = henyey_greenstein(dot(wo, wi), p.anisotropy);
    g_eval_diffuse = vec3(f);
    g_eval_pdf_diffuse = f;
    return vec4(vec3(f), f);
  }
  float nov = dot(p.n, wo), nol = dot(p.n, wi), ngl = dot(p.ng, wi);
  bool upper = nol > 0.0 && ngl > 0.0;
  bool lower = nol < 0.0 && ngl < 0.0;
  if (nov <= 0.0 || !(upper || lower)) return vec4(0.0);
  if (p.diffuse_only) {
    if (!upper) return vec4(0.0);
    float d = nol * INV_PI;
    g_eval_diffuse = vec3(d);
    g_eval_pdf_diffuse = d;
    return vec4(d, d, d, d);
  }
  float a = max(p.rough * p.rough, 1e-3);
  if (dielectric_only(p)) return eval_dielectric(p, wo, wi, a, transmission_tint(p));
  Lobes w = lobes(p, nov);
  vec4 o = vec4(0.0);
  if (w.transmit > 0.0) {
    vec4 t = eval_dielectric(p, wo, wi, w.alpha, transmission_tint(p));
    o.rgb += t.rgb * ((1.0 - p.metal) * p.transmission * w.under);
    o.a += w.transmit * t.a;
  }
  if (!upper) return o;
  vec3 h = normalize(wo + wi);
  float noh = max(dot(p.n, h), 0.0);
  float voh = max(dot(wo, h), 0.0);
  vec3 f = schlick(voh, w.f0);
  float d = ggx_d(noh, w.alpha);
  vec3 spec = f * (d * smith_vis(nov, nol, w.alpha) * w.opaque * w.under);
  vec3 diff = (vec3(1.0) - f) * w.dalb * (INV_PI * (1.0 - p.sss) * w.under);
  float pdf_spec = smith_g1(nov, w.alpha) * d / (4.0 * nov);
  float pdf_diff = nol * INV_PI;
  o.rgb += (spec + diff) * nol;
  g_eval_diffuse = diff * nol;
  o.a += w.spec * pdf_spec + w.diff * pdf_diff;
  g_eval_pdf_diffuse += w.diff * pdf_diff;
  if (p.coat > 0.0) {
    float fc = schlick1(voh, COAT_F0);
    float dc = ggx_d(noh, p.coat_alpha);
    o.rgb += vec3(p.coat * fc * dc * smith_vis(nov, nol, p.coat_alpha) * nol);
    o.a += w.coat * smith_g1(nov, p.coat_alpha) * dc / (4.0 * nov);
  }
  if (p.sheen > 0.0) {
    float sh = p.sheen * w.under * charlie_d(noh, p.sheen_alpha) * neubelt_v(nov, nol);
    o.rgb += p.sheen_tint * (sh * nol);
    g_eval_diffuse += p.sheen_tint * (sh * nol);
    o.a += w.sheen * nol * INV_PI;
    g_eval_pdf_diffuse += w.sheen * nol * INV_PI;
  }
  return o;
}

vec3 sample_cosine(float u1, float u2) {
  float r = sqrt(u1);
  float phi = 2.0 * PI * u2;
  return vec3(r * cos(phi), r * sin(phi), sqrt(max(1.0 - u1, 0.0)));
}

vec3 sample_ggx_visible(vec3 wo, float a, float u1, float u2) {
  vec3 vh = normalize(vec3(a * wo.x, a * wo.y, wo.z));
  float lensq = vh.x * vh.x + vh.y * vh.y;
  vec3 t1 = lensq > 0.0 ? vec3(-vh.y, vh.x, 0.0) / sqrt(lensq) : vec3(1.0, 0.0, 0.0);
  vec3 t2 = cross(vh, t1);
  float r = sqrt(u1);
  float phi = 2.0 * PI * u2;
  float p1 = r * cos(phi);
  float s = 0.5 * (1.0 + vh.z);
  float p2 = (1.0 - s) * sqrt(max(1.0 - p1 * p1, 0.0)) + s * r * sin(phi);
  float p3 = sqrt(max(1.0 - p1 * p1 - p2 * p2, 0.0));
  vec3 nh = t1 * p1 + t2 * p2 + vh * p3;
  return normalize(vec3(a * nh.x, a * nh.y, max(nh.z, 0.0)));
}

vec3 reflect_ggx(vec3 wo, vec3 n, float a, float u1, float u2) {
  vec3 lwo = to_local(wo, n);
  vec3 m = sample_ggx_visible(lwo, a, u1, u2);
  return to_world(m * (2.0 * dot(lwo, m)) - lwo, n);
}

vec3 sample_dielectric(Surface p, vec3 wo, float a, float u1, float u2, float u3) {
  vec3 m = to_world(sample_ggx_visible(to_local(wo, p.n), a, u1, u2), p.n);
  float r = fresnel_dielectric(dot(wo, m), p.eta);
  vec3 wi;
  if (u3 >= reflect_probability(r, transmission_tint(p)) && refract_m(wo, m, p.eta, wi))
    return normalize(wi);
  return m * (2.0 * dot(wo, m)) - wo;
}

const int LOBE_NONE = 0;
const int LOBE_REFLECT = 1;
const int LOBE_SSS = 2;
const int LOBE_TRANSMIT = 3;

struct BsdfSample {
  int lobe;
  vec3 wi, weight;
  float pdf;
  uint ray;
  vec3 share; // the diffuse share of weight (BsdfSample::diffuse_share)
  float pdf_diffuse; // BsdfSample::pdf_diffuse
};

vec3 share_of(vec3 part, vec3 whole) {
  return vec3(whole.x > 0.0 ? clamp(part.x / whole.x, 0.0, 1.0) : 0.0,
              whole.y > 0.0 ? clamp(part.y / whole.y, 0.0, 1.0) : 0.0,
              whole.z > 0.0 ? clamp(part.z / whole.z, 0.0, 1.0) : 0.0);
}

BsdfSample weigh(Surface p, vec3 wo, vec3 wi, bool diffuse) {
  BsdfSample out_s;
  out_s.lobe = LOBE_NONE;
  out_s.ray = 4u;
  out_s.wi = wi;
  out_s.weight = vec3(0.0);
  out_s.pdf = 0.0;
  out_s.share = vec3(0.0);
  out_s.pdf_diffuse = 0.0;
  vec4 e = eval_bsdf(p, wo, wi);
  if (e.a <= 0.0 || maxc(e.rgb) <= 0.0) return out_s;
  out_s.lobe = dot(p.ng, wi) < 0.0 ? LOBE_TRANSMIT : LOBE_REFLECT;
  out_s.ray = out_s.lobe == LOBE_TRANSMIT ? 8u : diffuse ? 2u : 4u;
  out_s.pdf = e.a;
  out_s.weight = e.rgb / e.a;
  out_s.share = share_of(g_eval_diffuse, e.rgb);
  out_s.pdf_diffuse = g_eval_pdf_diffuse;
  return out_s;
}

BsdfSample sample_bsdf(Surface p, vec3 wo) {
  BsdfSample out_s;
  out_s.lobe = LOBE_NONE;
  out_s.ray = 4u;
  out_s.wi = vec3(0.0);
  out_s.weight = vec3(0.0);
  out_s.pdf = 0.0;
  out_s.share = vec3(1.0);
  out_s.pdf_diffuse = 0.0;
  if (p.medium) {
    // sample_bsdf's Henyey-Greenstein inversion; weight 1.
    float u1 = rnd(), u2 = rnd();
    float g = p.anisotropy;
    float cos_theta = 1.0 - 2.0 * u1;
    if (abs(g) >= 1e-3) {
      float sq = (1.0 - g * g) / (1.0 + g - 2.0 * g * u1);
      cos_theta = clamp(-(1.0 + g * g - sq * sq) / (2.0 * g), -1.0, 1.0);
    }
    float sin_theta = sqrt(max(1.0 - cos_theta * cos_theta, 0.0));
    float phi = 2.0 * PI * u2;
    out_s.lobe = LOBE_REFLECT;
    out_s.ray = 32u;
    out_s.wi = to_world(vec3(sin_theta * cos(phi), sin_theta * sin(phi), cos_theta), wo);
    out_s.weight = vec3(1.0);
    out_s.pdf = henyey_greenstein(cos_theta, g);
    out_s.pdf_diffuse = out_s.pdf;
    return out_s;
  }
  float nov = dot(p.n, wo);
  if (nov <= 0.0) return out_s;
  if (p.diffuse_only) {
    float u1 = rnd(), u2 = rnd();
    vec3 wi = to_world(sample_cosine(u1, u2), p.n);
    vec4 e = eval_bsdf(p, wo, wi);
    if (e.a <= 0.0) return out_s;
    out_s.lobe = LOBE_REFLECT;
    out_s.ray = 2u;
    out_s.wi = wi;
    out_s.weight = vec3(1.0);
    out_s.pdf = e.a;
    out_s.pdf_diffuse = e.a;
    return out_s;
  }
  float a = max(p.rough * p.rough, 1e-3);
  if (dielectric_only(p)) {
    float u1 = rnd(), u2 = rnd(), u3 = rnd();
    return weigh(p, wo, sample_dielectric(p, wo, a, u1, u2, u3), false);
  }
  Lobes w = lobes(p, nov);
  float pick = rnd();
  float u1 = rnd(), u2 = rnd();
  if (pick < w.sss) {
    out_s.lobe = LOBE_SSS;
    out_s.ray = 2u;
    out_s.wi = -to_world(sample_cosine(u1, u2), p.n);
    out_s.weight = (vec3(1.0) - w.fv) * (p.sss * (1.0 - p.transmission) * w.under / w.sss);
    return out_s;
  }
  float edge = w.sss + w.spec;
  if (pick < edge) return weigh(p, wo, reflect_ggx(wo, p.n, w.alpha, u1, u2), false);
  edge += w.transmit;
  if (pick < edge) return weigh(p, wo, sample_dielectric(p, wo, w.alpha, u1, u2, rnd()), false);
  edge += w.coat;
  if (pick < edge) return weigh(p, wo, reflect_ggx(wo, p.n, p.coat_alpha, u1, u2), false);
  return weigh(p, wo, to_world(sample_cosine(u1, u2), p.n), true);
}

// ---- lights ----------------------------------------------------------------
vec3 spawn(vec3 pos, vec3 ng, vec3 dir) {
  return pos + ng * (dot(ng, dir) >= 0.0 ? u_epsilon : -u_epsilon);
}

float power_heuristic(float a, float b) {
  float a2 = a * a;
  return a2 / max(a2 + b * b, 1e-30);
}

// cross_boundary: a ray through a volume material's surface enters it from
// outside and leaves it from inside.
void cross_boundary(Surface p, inout int media[4], inout int count) {
  if (p.material < 0 || !material_has_volume(p.material)) return;
  if (p.inside) media_leave(media, count, p.material);
  else media_enter(media, count, p.material);
}

// transmittance in src/path_trace.cpp: what of a shadow ray's light
// reaches its end, through alpha, volume boundaries and the volumes.
vec3 transmittance(vec3 o, vec3 d, float tmax, int media[4], int count, uint mask) {
  if (u_has_alpha == 0 && u_has_volume == 0)
    return occluded_masked(o, d, tmax, mask) ? vec3(0.0) : vec3(1.0);
  vec3 tr = vec3(1.0);
  for (int skip = 0; skip <= min(u_transparent_bounces, 1024); ++skip) {
    Hit h = intersect_masked(o, d, tmax, mask);
    if (count > 0) {
      vec3 ss, st, em;
      medium_sum(media, count, ss, st, em);
      tr *= exp(-st * (h.tri >= 0 ? h.t : tmax));
      if (!(maxc(tr) > 1e-8)) return vec3(0.0);
    }
    if (h.tri < 0) return tr;
    Surface s = resolve(d, h);
    bool through = !material_has_surface(s.material) ||
                   (s.alpha_mode != 0 && alpha_passes(s, s.alpha_mode == 2 ? rnd() : 0.0));
    if (!through || skip >= u_transparent_bounces) return vec3(0.0);
    cross_boundary(s, media, count);
    o = o + d * h.t - s.ng * u_epsilon;
    tmax -= h.t;
  }
  return vec3(0.0);
}

// What the last shadow_transmittance found with only shadow catchers in the
// way (Shadows::catchers in src/path_trace.cpp); the same as its result
// unless `p` is a catcher being measured.
vec3 g_catcher_tr;

// shadow_transmittance: from `p`, crossing its surface if `d` does.
vec3 shadow_transmittance(Surface p, vec3 o, vec3 d, float tmax) {
  int media[4] = p.media;
  int count = p.media_count;
  if (!p.medium && dot(p.ng, d) < 0.0) cross_boundary(p, media, count);
  // One call site in a loop the compiler keeps: every copy of
  // transmittance is a copy of the material evaluation, and the driver's
  // compile time grew with each.
  vec3 tr = vec3(0.0), catcher_tr = vec3(0.0);
  int runs = p.catcher ? 2 : 1;
  DONT_UNROLL for (int k = 0; k < runs; ++k) {
    vec3 t = transmittance(o, d, tmax, media, count, k == 0 ? 16u << 8u : 64u << 8u);
    if (k == 0) tr = t;
    else catcher_tr = t;
  }
  g_catcher_tr = p.catcher ? catcher_tr : tr;
  return tr;
}

// What the direct_* functions' light the diffuse lobes reflect (Direct in
// src/path_trace.cpp), and, at a catcher being measured, their light with
// only catchers in the way (Direct::unshadowed).
vec3 g_direct_diffuse;
vec3 g_direct_unshadowed;

// trace::Light, as GpuScenePack::lights holds it.
struct Light {
  uint type; // 0 sun, 1 point, 2 spot, 3 area
  float inner_cos, outer_cos;
  bool ellipse;
  vec3 radiance;
  float radius;
  vec3 position;
  float cos_angle;
  vec3 direction;
  float area;
  vec3 half_u, half_v, emitted;
};

Light load_light(int i) {
  int at = i * LIGHT_TEXELS;
  uvec4 t0 = texelFetch(t_lights, at);
  vec4 t1 = uintBitsToFloat(texelFetch(t_lights, at + 1));
  vec4 t2 = uintBitsToFloat(texelFetch(t_lights, at + 2));
  vec4 t3 = uintBitsToFloat(texelFetch(t_lights, at + 3));
  Light l;
  l.type = t0.x;
  l.inner_cos = uintBitsToFloat(t0.y);
  l.outer_cos = uintBitsToFloat(t0.z);
  l.ellipse = t0.w != 0u;
  l.radiance = t1.xyz;
  l.radius = t1.w;
  l.position = t2.xyz;
  l.cos_angle = t2.w;
  l.direction = t3.xyz;
  l.area = t3.w;
  l.half_u = f3(texelFetch(t_lights, at + 4));
  l.half_v = f3(texelFetch(t_lights, at + 5));
  l.emitted = f3(texelFetch(t_lights, at + 6));
  return l;
}

bool has_size(Light l) { return l.type == 3u || l.radius > 0.0 || l.cos_angle < 1.0; }

float spot_falloff(Light l, vec3 from_light) {
  if (l.type != 2u) return 1.0;
  float t = clamp((dot(from_light, l.direction) - l.outer_cos) / max(l.inner_cos - l.outer_cos, 1e-6),
                  0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}

float cone_pdf(float cos_max) { return 1.0 / (2.0 * PI * max(1.0 - cos_max, 1e-12)); }

vec3 sample_cone(vec3 axis, float cos_max, float u1, float u2) {
  float c = 1.0 - u1 * (1.0 - cos_max);
  float s = sqrt(max(1.0 - c * c, 0.0));
  float phi = 2.0 * PI * u2;
  return to_world(vec3(s * cos(phi), s * sin(phi), c), axis);
}

float sphere_cos_max(Light l, vec3 pos) {
  vec3 to = l.position - pos;
  float d2 = dot(to, to), r2 = l.radius * l.radius;
  if (d2 <= r2 * 1.0001) return 1.0;
  float c = sqrt(1.0 - r2 / d2);
  return c > 0.9999999 ? 1.0 : c;
}

float panel_hit(Light l, vec3 o, vec3 d) {
  float facing = dot(d, l.direction);
  if (facing >= 0.0) return 0.0;
  float t = dot(l.position - o, l.direction) / facing;
  if (!(t > 0.0)) return 0.0;
  vec3 local = o + d * t - l.position;
  float a = dot(local, l.half_u) / dot(l.half_u, l.half_u);
  float b = dot(local, l.half_v) / dot(l.half_v, l.half_v);
  bool inside = l.ellipse ? a * a + b * b <= 1.0 : abs(a) <= 1.0 && abs(b) <= 1.0;
  return inside ? t : 0.0;
}

float sphere_hit(Light l, vec3 o, vec3 d) {
  vec3 to = l.position - o;
  float b = dot(to, d);
  float disc = b * b - (dot(to, to) - l.radius * l.radius);
  if (disc < 0.0) return 0.0;
  float root = sqrt(disc);
  float t = b - root > 0.0 ? b - root : b + root;
  return t > 0.0 ? t : 0.0;
}

bool solid_angle_sampled(float area) { return area > 3e-4 && area < 6.22; }

// SphericalRect, spherical_rect and sample_spherical_rect in
// src/path_trace.cpp (Urena et al. 2013).
struct SphericalRect {
  vec3 x, y, z;
  float x0, x1, y0, y1, z0, b0, b1, k, solid_angle;
};

SphericalRect spherical_rect(Light l, vec3 pos) {
  SphericalRect r;
  r.solid_angle = 0.0;
  float lu = length(l.half_u), lv = length(l.half_v);
  if (l.ellipse || !(lu > 0.0) || !(lv > 0.0)) return r;
  r.x = l.half_u / lu;
  r.y = l.half_v / lv;
  if (abs(dot(r.x, r.y)) > 1e-3) return r;
  r.z = cross(r.x, r.y);
  vec3 d = l.position - l.half_u - l.half_v - pos;
  r.z0 = dot(d, r.z);
  if (r.z0 > 0.0) {
    r.z = -r.z;
    r.z0 = -r.z0;
  }
  r.x0 = dot(d, r.x);
  r.y0 = dot(d, r.y);
  r.x1 = r.x0 + 2.0 * lu;
  r.y1 = r.y0 + 2.0 * lv;
  vec3 v00 = vec3(r.x0, r.y0, r.z0), v01 = vec3(r.x0, r.y1, r.z0);
  vec3 v10 = vec3(r.x1, r.y0, r.z0), v11 = vec3(r.x1, r.y1, r.z0);
  vec3 n0 = normalize(cross(v00, v10)), n1 = normalize(cross(v10, v11));
  vec3 n2 = normalize(cross(v11, v01)), n3 = normalize(cross(v01, v00));
  float g0 = acos(clamp(-dot(n0, n1), -1.0, 1.0));
  float g1 = acos(clamp(-dot(n1, n2), -1.0, 1.0));
  float g2 = acos(clamp(-dot(n2, n3), -1.0, 1.0));
  float g3 = acos(clamp(-dot(n3, n0), -1.0, 1.0));
  r.b0 = n0.z;
  r.b1 = n2.z;
  r.k = 2.0 * PI - g2 - g3;
  float s = g0 + g1 - r.k;
  r.solid_angle = !isnan(s) && !isinf(s) && solid_angle_sampled(s) ? s : 0.0;
  return r;
}

vec3 sample_spherical_rect(SphericalRect r, float u1, float u2) {
  float au = u1 * r.solid_angle + r.k;
  float fu = (cos(au) * r.b0 - r.b1) / sin(au);
  float cu = clamp((fu < 0.0 ? -1.0 : 1.0) / sqrt(fu * fu + r.b0 * r.b0), -1.0, 1.0);
  float xu = clamp(-(cu * r.z0) / max(sqrt(1.0 - cu * cu), 1e-7), r.x0, r.x1);
  float d = sqrt(xu * xu + r.z0 * r.z0);
  float h0 = r.y0 / sqrt(d * d + r.y0 * r.y0);
  float h1 = r.y1 / sqrt(d * d + r.y1 * r.y1);
  float hv = h0 + u2 * (h1 - h0), hv2 = hv * hv;
  float yv = hv2 < 1.0 - 1e-6 ? hv * d / sqrt(1.0 - hv2) : r.y1;
  return r.x * xu + r.y * yv + r.z * r.z0;
}

// light_sample in src/path_trace.cpp: the direction, its light, how far
// to look and its solid-angle density (0 for a point or a direction).
vec3 sample_light(Light l, vec3 pos, out vec3 dir, out float dist, out float pdf) {
  dist = 1e30;
  pdf = 0.0;
  if (l.type == 0u) {
    if (l.cos_angle >= 1.0) {
      dir = -l.direction;
      return l.radiance;
    }
    float u1 = rnd(), u2 = rnd();
    dir = sample_cone(-l.direction, l.cos_angle, u1, u2);
    pdf = cone_pdf(l.cos_angle);
    return l.emitted;
  }
  if (l.type == 3u) {
    SphericalRect rect = spherical_rect(l, pos);
    if (rect.solid_angle > 0.0) {
      dir = vec3(0.0, 0.0, 1.0);
      if (dot(pos - l.position, l.direction) <= 0.0) return vec3(0.0);
      float u1 = rnd(), u2 = rnd();
      vec3 to = sample_spherical_rect(rect, u1, u2);
      dist = length(to);
      if (!(dist > 1e-6)) return vec3(0.0);
      dir = to / dist;
      pdf = 1.0 / rect.solid_angle;
      return l.emitted;
    }
    float a = rnd() * 2.0 - 1.0, b = rnd() * 2.0 - 1.0;
    if (l.ellipse) {
      bool wide = abs(a) > abs(b);
      float r = wide ? a : b;
      float phi = wide ? PI * 0.25 * (b / (a != 0.0 ? a : 1.0))
                       : PI * 0.5 - PI * 0.25 * (a / (b != 0.0 ? b : 1.0));
      a = r * cos(phi);
      b = r * sin(phi);
    }
    vec3 to = l.position + l.half_u * a + l.half_v * b - pos;
    float d2 = dot(to, to);
    dir = vec3(0.0, 0.0, 1.0);
    if (d2 <= 1e-12) return vec3(0.0);
    dist = sqrt(d2);
    dir = to / dist;
    float cos_light = -dot(dir, l.direction);
    if (cos_light <= 0.0) return vec3(0.0);
    pdf = d2 / (max(l.area, 1e-12) * cos_light);
    return l.emitted;
  }
  vec3 to_light = l.position - pos;
  float d2 = max(dot(to_light, to_light), 1e-12);
  dist = sqrt(d2);
  vec3 toward = to_light / dist;
  float cos_max = l.radius > 0.0 ? sphere_cos_max(l, pos) : 1.0;
  if (cos_max >= 1.0) {
    dir = toward;
    return l.radiance * (spot_falloff(l, -toward) / (4.0 * PI * max(d2, 0.04)));
  }
  float u1 = rnd(), u2 = rnd();
  dir = sample_cone(toward, cos_max, u1, u2);
  dist = sphere_hit(l, pos, dir);
  pdf = cone_pdf(cos_max);
  return l.emitted * spot_falloff(l, -toward);
}

float light_pdf(Light l, vec3 pos, vec3 d, float t) {
  if (l.type == 0u) return cone_pdf(l.cos_angle);
  if (l.type == 3u) {
    SphericalRect rect = spherical_rect(l, pos);
    if (rect.solid_angle > 0.0) return 1.0 / rect.solid_angle;
    return t * t / (max(l.area, 1e-12) * max(-dot(d, l.direction), 1e-6));
  }
  return cone_pdf(sphere_cos_max(l, pos));
}

// Budget, continuable_pdf, light_weight and hit_weight in
// src/path_trace.cpp: `budget` is whether a BSDF sample may still continue
// as a diffuse, glossy or transmission ray, all false at the total limit.
float continuable_pdf(bvec4 budget, Surface p, vec3 wi, float pdf, float pdf_diffuse) {
  if (p.medium) return budget.w ? pdf : 0.0;
  if (dot(p.ng, wi) < 0.0) return budget.z ? pdf : 0.0;
  return (budget.x ? pdf_diffuse : 0.0) + (budget.y ? max(pdf - pdf_diffuse, 0.0) : 0.0);
}

float light_weight(float light, float continuable) {
  return continuable > 0.0 ? power_heuristic(light, continuable) : 1.0;
}

float hit_weight(float bsdf, float continuable, float light) {
  if (bsdf <= 0.0 || light <= 0.0) return 1.0;
  return bsdf * continuable / max(continuable * continuable + light * light, 1e-30);
}

// ---- the light tree (src/path_trace_light_tree.cpp) ----------------------
const uint NO_LEAF = 0xFFFFFFFFu;

// trace::LightReceiver.
struct Receiver {
  vec3 pos, n;
  bool two_sided;
  bool volume; // a point in a volume: no receiver cosine
};

Receiver receiver_of(Surface p) {
  Receiver r;
  r.pos = p.pos;
  r.n = p.n;
  r.two_sided = p.transmission > 0.0;
  r.volume = p.medium;
  return r;
}

float angle_of(vec3 a, vec3 b) { return acos(clamp(dot(a, b), -1.0, 1.0)); }

// Node n's fourth texel: theta_e, parent, kind (0 interior, 1 light,
// 2 emitter), index.
uvec4 tree_link(int n) { return texelFetch(t_lights, u_tree_base + n * 4 + 3); }
int tree_child(int n) { return int(texelFetch(t_lights, u_tree_base + n * 4 + 1).w); }

// light_tree_importance.
float tree_importance(int n, Receiver r) {
  int at = u_tree_base + n * 4;
  vec4 t0 = uintBitsToFloat(texelFetch(t_lights, at));
  vec3 hi = f3(texelFetch(t_lights, at + 1));
  vec4 t2 = uintBitsToFloat(texelFetch(t_lights, at + 2));
  float theta_e = uintBitsToFloat(texelFetch(t_lights, at + 3).x);
  if (!(t0.w > 0.0)) return 0.0;
  vec3 centre = (t0.xyz + hi) * 0.5;
  float radius = length(hi - t0.xyz) * 0.5;
  vec3 to = centre - r.pos;
  float d2 = dot(to, to);
  if (d2 <= radius * radius) return t0.w / max(radius * radius, 1e-12);
  float d = sqrt(d2);
  vec3 dir = to / d;
  float theta_u = asin(min(radius / d, 1.0));
  float theta_p = max(angle_of(t2.xyz, -dir) - t2.w - theta_u, 0.0);
  if (theta_p >= theta_e) return 0.0;
  if (r.volume) return t0.w * cos(theta_p) / max(d2, 1e-12);
  float theta_i = angle_of(r.n, dir);
  if (r.two_sided) theta_i = min(theta_i, PI - theta_i);
  float theta_ip = max(theta_i - theta_u, 0.0);
  if (theta_ip >= PI * 0.5) return 0.0;
  return t0.w * cos(theta_ip) * cos(theta_p) / max(d2, 1e-12);
}

// sample_light_tree: the leaf `u` descends to, -1 for none; its chance in
// `pmf`.
int sample_tree(Receiver r, float u, out float pmf) {
  pmf = 0.0;
  if (u_tree_nodes <= 0) return -1;
  int n = 0;
  float chance = 1.0;
  for (int guard = 0; guard < u_tree_nodes && tree_link(n).z == 0u; ++guard) {
    int c = tree_child(n);
    float a = tree_importance(c, r), b = tree_importance(c + 1, r);
    if (!(a + b > 0.0)) return -1;
    float pa = a / (a + b);
    if (u < pa || pa >= 1.0) {
      u = min(u / pa, 0.99999994);
      n = c;
      chance *= pa;
    } else {
      u = min((u - pa) / (1.0 - pa), 0.99999994);
      n = c + 1;
      chance *= 1.0 - pa;
    }
  }
  if (tree_link(n).z == 0u) return -1;
  pmf = chance;
  return n;
}

// light_tree_pmf.
float tree_pmf(int leaf, Receiver r) {
  if (u_tree_nodes <= 0 || leaf < 0) return 0.0;
  float chance = 1.0;
  int n = leaf;
  for (int guard = 0; guard < u_tree_nodes; ++guard) {
    uint parent = tree_link(n).y;
    if (parent == NO_LEAF) break;
    int c = tree_child(int(parent));
    float a = tree_importance(n, r), b = tree_importance(n == c ? c + 1 : c, r);
    if (!(a + b > 0.0)) return 0.0;
    chance *= a / (a + b);
    n = int(parent);
  }
  return chance;
}

int light_leaf(int i) {
  uint leaf = texelFetch(t_lights, i * LIGHT_TEXELS + 4).w;
  return leaf == NO_LEAF ? -1 : int(leaf);
}

// light_chance in src/path_trace.cpp.
float light_chance(int i, Receiver from) {
  int leaf = u_tree_nodes > 0 ? light_leaf(i) : -1;
  return leaf < 0 ? 1.0 : tree_pmf(leaf, from);
}

// A light sample waiting to be connected to the shading point: where it
// is, what it brings, and how it was chosen (form 0 a light, chosen with
// probability `chosen`; 1 the environment; 2 an emissive triangle, its pdf
// already including the choice). Every kind of light is sampled into one
// and connected by connect_light, so the BSDF evaluation and the shadow
// ray -- most of the tracer's code -- appear once in the shader instead of
// once per kind of light.
struct LightSample {
  vec3 dir;
  float tmax;
  vec3 radiance;
  float pdf;
  float chosen;
  int form;
};

// one_light in src/path_trace.cpp, up to the connection.
bool sample_one_light(Surface p, Light l, float chosen, out LightSample c) {
  float dist;
  c.radiance = sample_light(l, p.pos, c.dir, dist, c.pdf);
  c.tmax = dist - 2.0 * u_epsilon;
  c.chosen = chosen;
  c.form = 0;
  return maxc(c.radiance) > 0.0;
}

// The connection one_light, direct_environment and one_emitter share: the
// BSDF toward the sample, its shadow, and the MIS weight against BSDF
// sampling.
vec3 connect_light(Surface p, vec3 wo, bvec4 budget, LightSample c) {
  vec4 e = eval_bsdf(p, wo, c.dir);
  vec3 diffuse = g_eval_diffuse;
  float pdf_diffuse = g_eval_pdf_diffuse;
  if (maxc(e.rgb) <= 0.0) return vec3(0.0);
  vec3 tr = shadow_transmittance(p, spawn(p.pos, p.ng, c.dir), c.dir, c.tmax);
  vec3 tr0 = g_catcher_tr;
  if (maxc(tr) <= 0.0 && maxc(tr0) <= 0.0) return vec3(0.0);
  float cont = continuable_pdf(budget, p, c.dir, e.a, pdf_diffuse);
  vec3 li = c.radiance;
  if (c.form == 0) {
    float total = c.pdf * c.chosen;
    li *= c.pdf > 0.0 ? light_weight(total, cont) / total : 1.0 / c.chosen;
  } else if (c.form == 1) {
    li = c.radiance * (u_env_exposure * light_weight(c.pdf, cont) / c.pdf);
  } else {
    li = c.radiance * (light_weight(c.pdf, cont) / c.pdf);
  }
  g_direct_unshadowed += e.rgb * li * tr0;
  li *= tr;
  g_direct_diffuse += diffuse * li;
  return e.rgb * li;
}

// lights_along in src/path_trace.cpp.
// The emission integral along a stretch `end` long: (1 - e^-sigma end) /
// sigma, or the length where nothing attenuates.
float segment_integral(float sigma, float end) {
  return sigma > 0.0 ? (1.0 - exp(-sigma * end)) / sigma : (end < 1e30 ? end : 0.0);
}

// Segment::pass_weight: the transmittance to `t` over the chance a drawn
// scattering distance passes it; `pick` the channel probabilities.
vec3 pass_weight(vec3 st, vec3 pick, float t) {
  vec3 tr = exp(-st * t);
  float p = dot(pick, tr);
  return p > 0.0 ? tr / p : vec3(0.0);
}

vec3 lights_along(vec3 o, vec3 d, float tmax, float bsdf_pdf, float continue_pdf, Receiver from,
                  bool camera, bool in_medium, vec3 seg_st, vec3 seg_pick) {
  vec3 sum = vec3(0.0);
  for (int i = 0; i < u_light_count; ++i) {
    Light l = load_light(i);
    if (!has_size(l) || maxc(l.emitted) <= 0.0) continue;
    float t;
    vec3 seen = l.emitted;
    if (l.type == 0u) {
      if (camera || tmax < 1e30 || dot(d, -l.direction) < l.cos_angle) continue;
      t = 1e30;
    } else if (l.type == 3u) {
      t = panel_hit(l, o, d);
    } else {
      t = sphere_hit(l, o, d);
      seen *= spot_falloff(l, normalize(o - l.position));
    }
    if (!(t > 0.0) || (t >= tmax && tmax < 1e30)) continue;
    float w = bsdf_pdf > 0.0
                  ? hit_weight(bsdf_pdf, continue_pdf, light_pdf(l, o, d, t) * light_chance(i, from))
                  : 1.0;
    sum += seen * w * (in_medium ? pass_weight(seg_st, seg_pick, t) : vec3(1.0));
  }
  return sum;
}

// direct_environment in src/path_trace.cpp, up to the connection.
bool sample_environment(out LightSample c) {
  vec3 radiance;
  float pdf;
  if (!sample_env(c.dir, radiance, pdf) || maxc(radiance) <= 0.0) return false;
  c.radiance = radiance;
  c.pdf = pdf;
  c.tmax = 1e30;
  c.chosen = 1.0;
  c.form = 1;
  return true;
}

// SphericalTriangle and the functions after it in src/path_trace.cpp.
struct SphericalTriangle {
  vec3 a, b, c;
  float alpha, area;
};

float angle_between(vec3 u, vec3 v) {
  return dot(u, v) < 0.0 ? PI - 2.0 * asin(min(length(u + v) * 0.5, 1.0))
                         : 2.0 * asin(min(length(v - u) * 0.5, 1.0));
}

SphericalTriangle spherical_triangle(vec3 v0, vec3 e1, vec3 e2, vec3 p) {
  SphericalTriangle s;
  s.alpha = 0.0;
  s.area = 0.0;
  vec3 to0 = v0 - p, to1 = v0 + e1 - p, to2 = v0 + e2 - p;
  if (!(dot(to0, to0) > 0.0) || !(dot(to1, to1) > 0.0) || !(dot(to2, to2) > 0.0)) return s;
  s.a = normalize(to0);
  s.b = normalize(to1);
  s.c = normalize(to2);
  vec3 n_ab = cross(s.a, s.b), n_bc = cross(s.b, s.c), n_ca = cross(s.c, s.a);
  if (!(dot(n_ab, n_ab) > 0.0) || !(dot(n_bc, n_bc) > 0.0) || !(dot(n_ca, n_ca) > 0.0)) return s;
  n_ab = normalize(n_ab);
  n_bc = normalize(n_bc);
  n_ca = normalize(n_ca);
  s.alpha = angle_between(n_ab, -n_ca);
  float beta = angle_between(n_bc, -n_ab);
  float gamma = angle_between(n_ca, -n_bc);
  s.area = max(s.alpha + beta + gamma - PI, 0.0);
  return s;
}


// triangle_point_pdf in src/path_trace.cpp.
float triangle_point_pdf(int tri, vec3 origin, vec3 to) {
  vec3 v0 = f3(texelFetch(t_tris, tri * 3));
  vec3 e1 = f3(texelFetch(t_tris, tri * 3 + 1));
  vec3 e2 = f3(texelFetch(t_tris, tri * 3 + 2));
  SphericalTriangle st = spherical_triangle(v0, e1, e2, origin);
  if (solid_angle_sampled(st.area)) return 1.0 / st.area;
  vec3 n = cross(e1, e2);
  float twice_area = length(n);
  vec3 d = to - origin;
  float d2 = dot(d, d);
  float cos_light = abs(dot(d, n)) / (twice_area * sqrt(d2));
  if (!(cos_light > 1e-6) || !(d2 > 1e-12)) return 0.0;
  return d2 / (0.5 * twice_area * cos_light);
}

// The flat table's entry for triangle `tri` (sorted by triangle): cdf,
// triangle, leaf, sampled faces.
uvec4 emitter_entry(int tri) {
  int base = u_light_count * LIGHT_TEXELS;
  int lo = 0, hi = u_emitter_count - 1;
  while (lo < hi) {
    int mid = (lo + hi) / 2;
    if (int(texelFetch(t_lights, base + mid).y) < tri) lo = mid + 1;
    else hi = mid;
  }
  return texelFetch(t_lights, base + lo);
}

// emitter_faces in src/path_trace_internal.hpp: whether `o` is on a face of
// triangle `tri` that `sides` samples (1 front, 2 back).
bool emitter_faces(uint sides, int tri, vec3 o) {
  vec3 v0 = f3(texelFetch(t_tris, tri * 3));
  vec3 e1 = f3(texelFetch(t_tris, tri * 3 + 1));
  vec3 e2 = f3(texelFetch(t_tris, tri * 3 + 2));
  float side = dot(o - v0, cross(e1, e2));
  return side > 0.0 ? (sides & 1u) != 0u : side < 0.0 ? (sides & 2u) != 0u : false;
}

// emitter_chance in src/path_trace.cpp.
float emitter_chance(int tri, Receiver from) {
  float flat_pmf = uintBitsToFloat(texelFetch(t_shading, tri * 5 + 4).w);
  if (flat_pmf <= 0.0) return 0.0;
  uvec4 e = emitter_entry(tri);
  if (int(e.y) != tri || !emitter_faces(e.w, tri, from.pos)) return 0.0;
  if (u_tree_nodes <= 0) return flat_pmf;
  return tree_pmf(e.z != NO_LEAF ? int(e.z) : -1, from);
}

vec3 sample_spherical_triangle(SphericalTriangle s, float u0, float u1) {
  float ap_pi = PI + u0 * s.area;
  float sin_alpha = sin(s.alpha), cos_alpha = cos(s.alpha);
  float sin_phi = sin(ap_pi) * cos_alpha - cos(ap_pi) * sin_alpha;
  float cos_phi = cos(ap_pi) * cos_alpha + sin(ap_pi) * sin_alpha;
  float k1 = cos_phi + cos_alpha;
  float k2 = sin_phi - sin_alpha * dot(s.a, s.b);
  float den = (k2 * sin_phi + k1 * cos_phi) * sin_alpha;
  if (abs(den) < 1e-12) den = den < 0.0 ? -1e-12 : 1e-12;
  float cos_bp = clamp((k2 + (k2 * cos_phi - k1 * sin_phi) * cos_alpha) / den, -1.0, 1.0);
  float sin_bp = sqrt(max(1.0 - cos_bp * cos_bp, 0.0));
  vec3 cp = s.a * cos_bp + normalize(s.c - s.a * dot(s.c, s.a)) * sin_bp;
  float cos_theta = 1.0 - u1 * (1.0 - dot(cp, s.b));
  float sin_theta = sqrt(max(1.0 - cos_theta * cos_theta, 0.0));
  return s.b * cos_theta + normalize(cp - s.b * dot(cp, s.b)) * sin_theta;
}

bool plane_barycentrics(vec3 v0, vec3 e1, vec3 e2, vec3 o, vec3 d, out float u, out float v) {
  u = 0.0;
  v = 0.0;
  vec3 n = cross(e1, e2);
  float facing = dot(d, n);
  if (facing == 0.0) return false;
  float t = dot(v0 - o, n) / facing;
  if (!(t > 0.0)) return false;
  vec3 q = o + d * t - v0;
  float inv = 1.0 / dot(n, n);
  u = max(dot(cross(q, e2), n) * inv, 0.0);
  v = max(dot(cross(e1, q), n) * inv, 0.0);
  if (u + v > 1.0) {
    float sum = u + v;
    u /= sum;
    v /= sum;
  }
  return true;
}

// one_emitter in src/path_trace.cpp, up to the connection: emissive triangle `tri`, chosen with
// probability `chosen`, a point on it drawn over its solid angle (or area).
bool sample_one_emitter(Surface p, int tri, uint sides, float chosen, out LightSample c) {
  float a = rnd(), b = rnd();
  if (!emitter_faces(sides, tri, p.pos)) return false;
  vec3 v0 = f3(texelFetch(t_tris, tri * 3));
  vec3 e1 = f3(texelFetch(t_tris, tri * 3 + 1));
  vec3 e2 = f3(texelFetch(t_tris, tri * 3 + 2));
  SphericalTriangle st = spherical_triangle(v0, e1, e2, p.pos);
  if (solid_angle_sampled(st.area)) {
    if (!plane_barycentrics(v0, e1, e2, p.pos, sample_spherical_triangle(st, a, b), a, b))
      return false;
  } else if (a + b > 1.0) {
    a = 1.0 - a;
    b = 1.0 - b;
  }
  vec3 at = v0 + e1 * a + e2 * b;
  float pdf = chosen * triangle_point_pdf(tri, p.pos, at);
  if (pdf <= 0.0) return false;
  vec3 to = at - p.pos;
  float dist = length(to);
  c.dir = to / dist;
  c.radiance = triangle_emission(tri, a, b) * u_env_exposure;
  c.pdf = pdf;
  c.tmax = dist - 2.0 * u_epsilon;
  c.chosen = 1.0;
  c.form = 2;
  return maxc(c.radiance) > 0.0;
}

// direct_light in src/path_trace.cpp: every light the tree does not choose,
// the environment, one emitter by power from the table after the lights
// (without the tree), and one light or emitter the tree picks -- in that
// order, drawing the same random numbers as the CPU tracer. Each stage
// samples into a LightSample and the one connect_light call takes it.
vec3 direct_light(Surface p, vec3 wo, bvec4 budget) {
  g_direct_diffuse = vec3(0.0);
  g_direct_unshadowed = vec3(0.0);
  vec3 sum = vec3(0.0);
  int stages = u_light_count + 3;
  DONT_UNROLL for (int k = 0; k < stages; ++k) {
    LightSample c;
    bool ok = false;
    int light = -1, tri = -1;
    uint sides = 0u;
    float chosen = 1.0;
    if (k < u_light_count) {
      if (u_tree_nodes <= 0 || light_leaf(k) < 0) light = k;
    } else if (k == u_light_count) {
      ok = sample_environment(c);
    } else if (k == u_light_count + 1) {
      if (u_emitter_count > 0 && u_tree_nodes <= 0) {
        float pick = rnd();
        int base = u_light_count * LIGHT_TEXELS;
        uvec4 e = texelFetch(t_lights, base + search(t_lights, base, u_emitter_count, pick));
        tri = int(e.y);
        sides = e.w;
        chosen = uintBitsToFloat(texelFetch(t_shading, tri * 5 + 4).w);
      }
    } else {
      float pmf;
      int leaf = sample_tree(receiver_of(p), rnd(), pmf);
      if (leaf >= 0) {
        uvec4 link = tree_link(leaf);
        if (link.z == 1u) {
          light = int(link.w);
          chosen = pmf;
        } else if (u_emitter_count > 0) {
          uvec4 e = texelFetch(t_lights, u_light_count * LIGHT_TEXELS + int(link.w));
          tri = int(e.y);
          sides = e.w;
          chosen = pmf;
        }
      }
    }
    if (light >= 0) ok = sample_one_light(p, load_light(light), chosen, c);
    else if (tri >= 0) ok = sample_one_emitter(p, tri, sides, chosen, c);
    if (ok) sum += connect_light(p, wo, budget, c);
  }
  return sum;
}

// ---- subsurface ------------------------------------------------------------
float single_scatter_albedo(float albedo) {
  float a = clamp(albedo, 0.0, 0.999);
  float s = 4.09712 + 4.20863 * a - sqrt(9.59217 + 41.6808 * a + 17.7126 * a * a);
  return clamp(1.0 - s * s, 0.0, 1.0);
}

vec3 sample_sphere(float u1, float u2) {
  float z = 1.0 - 2.0 * u1;
  float r = sqrt(max(1.0 - z * z, 0.0));
  float phi = 2.0 * PI * u2;
  return vec3(r * cos(phi), r * sin(phi), z);
}

float avg3(vec3 v) { return (v.x + v.y + v.z) * (1.0 / 3.0); }

// Returns true with `exit` set when the walk leaves the surface.
bool random_walk(Surface p, vec3 dir, out Surface exit_point, inout vec3 weight) {
  vec3 r = max(p.sss_radius, vec3(1e-5));
  vec3 sigma_t = vec3(1.0) / r;
  vec3 albedo = vec3(single_scatter_albedo(p.base.x), single_scatter_albedo(p.base.y),
                     single_scatter_albedo(p.base.z));
  vec3 o = spawn(p.pos, p.ng, dir);
  vec3 d = dir;
  for (int step = 0; step < MAX_WALK_STEPS; ++step) {
    float pick = rnd() * 3.0;
    float sigma = pick < 1.0 ? sigma_t.x : (pick < 2.0 ? sigma_t.y : sigma_t.z);
    float t = -log(max(1.0 - rnd(), 1e-12)) / sigma;
    Hit h = intersect(o, d, t);
    if (h.tri >= 0) {
      vec3 tr = exp(-sigma_t * h.t);
      weight *= tr / max(avg3(tr), 1e-30);
      exit_point = resolve(d, h);
      exit_point.ng = -exit_point.ng;
      exit_point.n = exit_point.ng;
      exit_point.emission = vec3(0.0);
      exit_point.diffuse_only = true;
      exit_point.media = p.media;
      exit_point.media_count = p.media_count;
      return true;
    }
    vec3 tr = exp(-sigma_t * t);
    vec3 density = sigma_t * tr;
    weight *= albedo * density / max(avg3(density), 1e-30);
    if (maxc(weight) < 1e-4) break;
    o = o + d * t;
    d = sample_sphere(rnd(), rnd());
  }
  exit_point = p;
  return false;
}

// sample_aperture in src/path_trace.cpp: a point on the unit disc, or on
// the regular polygon of u_blades corners, its x divided by the ratio.
vec2 sample_aperture(float u1, float u2) {
  vec2 p;
  if (u_blades < 3.0) {
    float r = sqrt(u1);
    float phi = 2.0 * PI * u2;
    p = vec2(r * cos(phi), r * sin(phi));
  } else {
    float corner = floor(u1 * u_blades);
    float s = sqrt(min(u1 * u_blades - corner, 1.0));
    float half_angle = PI / u_blades;
    float a = 1.0 - s, b = u2 * s;
    vec2 q = vec2((a + b) * cos(half_angle), (a - b) * sin(half_angle));
    float turn = u_blade_rotation + corner * 2.0 * half_angle;
    float c = cos(turn), sn = sin(turn);
    p = vec2(c * q.x - sn * q.y, sn * q.x + c * q.y);
  }
  p.x *= u_inv_ratio;
  return p;
}

// ---- integrator ------------------------------------------------------------
vec3 g_radiance;
vec3 g_throughput;
int g_depth;
// The passes, as TraceFilm::aovs lays them out: emission and AO; diffuse
// direct and the object index; diffuse indirect and the material index;
// glossy direct; glossy indirect; diffuse colour; glossy colour.
vec4 g_aov[7];
vec3 g_share; // the first bounce's diffuse share

vec3 add(vec3 c) {
  vec3 v = g_throughput * c;
  if (g_depth > 0 && u_indirect_clamp > 0.0) {
    float l = lum(v);
    if (l > u_indirect_clamp) v *= u_indirect_clamp / l;
  }
  g_radiance += v;
  return v;
}

void add_indirect(vec3 c) {
  vec3 v = add(c);
  g_aov[2].rgb += v * g_share;
  g_aov[4].rgb += v - v * g_share;
}

// add_found in src/path_trace.cpp: the camera's light is emission, the
// first bounce's direct, later ones indirect.
void add_found(vec3 c) {
  vec3 v = add(c);
  if (g_depth == 0) {
    g_aov[0].rgb += v;
    return;
  }
  int at = g_depth == 1 ? 1 : 2;
  g_aov[at].rgb += v * g_share;
  g_aov[at + 2].rgb += v - v * g_share;
}

// Light straight from the lights, with g_direct_diffuse its diffuse part.
void add_direct(vec3 c) {
  if (g_depth > 0) {
    add_indirect(c);
    return;
  }
  vec3 v = add(c);
  vec3 diffuse = v * share_of(g_direct_diffuse, c);
  g_aov[1].rgb += diffuse;
  g_aov[3].rgb += v - diffuse;
}

// pass_colors in src/path_trace_shading.cpp.
void pass_colors(Surface p, vec3 wo) {
  float nov = max(dot(p.n, wo), 0.0);
  Lobes w = lobes(p, max(nov, 1e-4));
  g_aov[5].rgb = w.dalb * w.under;
  float coat = p.coat * schlick1(nov, COAT_F0);
  vec3 glossy = w.fv * (w.opaque * w.under) + vec3(coat);
  if (p.transmission > 0.0) glossy += p.base * ((1.0 - p.metal) * p.transmission * w.under);
  g_aov[6].rgb = glossy;
}

// The AO pass's ray, on its own random numbers so the image's are as they
// were (ambient_occlusion in src/path_trace.cpp).
float ambient_occlusion(vec3 pos, vec3 ng, uint seed) {
  uint saved = g_rng;
  g_rng = pcg(seed ^ 0xA0A05EEDu);
  float u1 = rnd(), u2 = rnd();
  vec3 dir = to_world(sample_cosine(u1, u2), ng);
  int none[4] = int[4](0, 0, 0, 0);
  float open = maxc(transmittance(spawn(pos, ng, dir), dir, u_ao_distance, none, 0, 16u << 8u)) > 0.0 ? 1.0 : 0.0;
  g_rng = saved;
  return open;
}

// One sample for pixel (x, y), y counted from the top: radiance and
// coverage, first-hit albedo and distance, first-hit normal and luminance².
//
// With u_passes 1 it fills g_aov too; with 2 (the OpenGL tracer's second
// draw) only the colours, stopping at the first hit.
void trace_pixel(int x, int y, out vec4 out_color, out vec4 out_albedo, out vec4 out_normal) {
  g_rng = pcg(uint(x) + pcg(uint(y) + pcg(u_sample * 2654435769u + 1u)));
  uint seed = g_rng;
  for (int i = 0; i < 7; ++i) g_aov[i] = vec4(0.0);
  g_share = vec3(0.0);
  float px = (float(x) + rnd()) / float(u_size.x);
  float py = (float(y) + rnd()) / float(u_size.y);
  vec2 ndc = vec2(px * 2.0 - 1.0, 1.0 - py * 2.0);
  vec3 offset = u_cam_right * (ndc.x * u_half_w) + u_cam_up * (ndc.y * u_half_h);
  vec3 ro = u_ortho == 1 ? u_cam_pos + offset : u_cam_pos;
  vec3 rd = u_ortho == 1 ? u_cam_fwd : normalize(u_cam_fwd + offset);
  // The thin lens, as camera_ray in src/path_trace.cpp: a pinhole draws no
  // more random numbers.
  if (u_aperture > 0.0) {
    vec3 focus = u_ortho == 1 ? ro + u_cam_fwd * u_focus
                              : u_cam_pos + (u_cam_fwd + offset) * u_focus;
    float u1 = rnd(), u2 = rnd();
    vec2 lens = sample_aperture(u1, u2);
    ro += u_cam_right * (u_aperture * lens.x) + u_cam_up * (u_aperture * lens.y);
    rd = normalize(focus - ro);
  }

  g_radiance = vec3(0.0);
  g_throughput = vec3(1.0);
  float coverage = 0.0;
  vec3 albedo = vec3(1.0);
  vec3 normal = vec3(0.0);
  float distance = 0.0;
  float bsdf_pdf = 0.0;
  float continue_pdf = 0.0; // PathState::continue_pdf
  Receiver from;             // PathState::from
  from.pos = vec3(0.0);
  from.n = vec3(0.0, 0.0, 1.0);
  from.two_sided = false;
  from.volume = false;
  int max_depth = min(u_max_bounces,64);
  int diffuse_depth=0,glossy_depth=0,transmission_depth=0,transparent_depth=0,volume_depth=0;
  int media[4] = int[4](0, 0, 0, 0); // PathState::media
  int media_count = 0;
  bool caught = false;       // PathState::caught
  float catcher_shade = 1.0; // PathState::catcher_shade
  uint ray_type=1u;
  for (g_depth = 0; g_depth <= max_depth; ++g_depth) {
    uint hidden=(ray_type<<8u) | (ray_type == 1u ? 2u : 0u);
    // bounce in src/path_trace.cpp: stretches through the volumes the ray
    // is in, past what alpha and volume boundaries let through, to where it
    // scatters, stops at a surface or escapes.
    Hit h;
    Surface p;
    bool scattered = false, stop_path = false;
    float t_scatter = 0.0;
    vec3 m_ss = vec3(0.0), m_st = vec3(0.0), m_em = vec3(0.0);
    for (int skip = 0; skip <= 1025; ++skip) {
      h = intersect_masked(ro, rd, 1e30, hidden);
      float end_t = h.tri >= 0 ? h.t : 1e30;
      float stop_t = end_t;
      vec3 weight = vec3(1.0);
      vec3 pick = vec3(1.0 / 3.0);
      bool in_medium = media_count > 0;
      if (in_medium) {
        medium_sum(media, media_count, m_ss, m_st, m_em);
        if (maxc(m_em) > 0.0 && u_passes != 2)
          add_found(m_em * vec3(segment_integral(m_st.x, end_t), segment_integral(m_st.y, end_t),
                                segment_integral(m_st.z, end_t)));
        float sum = g_throughput.x + g_throughput.y + g_throughput.z;
        if (sum > 0.0) pick = g_throughput / sum;
        float uc = rnd(), ud = rnd();
        float sigma = uc < pick.x ? m_st.x : (uc < pick.x + pick.y ? m_st.y : m_st.z);
        float t = sigma > 0.0 ? -log(max(1.0 - ud, 1e-12)) / sigma : 1e30;
        if (t < end_t) {
          scattered = true;
          stop_t = t;
          vec3 tr = exp(-m_st * t);
          float pdf = dot(pick, m_st * tr);
          weight = pdf > 0.0 ? m_ss * tr / pdf : vec3(0.0);
        } else {
          weight = pass_weight(m_st, pick, end_t);
        }
      }
      // The lights with a size this stretch passes before it stops.
      if (u_passes != 2) {
        vec3 seen = lights_along(ro, rd, scattered || h.tri >= 0 ? stop_t : 1e30, bsdf_pdf,
                                 continue_pdf, from, g_depth == 0, in_medium, m_st, pick);
        if (maxc(seen) > 0.0) add_found(seen);
      }
      g_throughput *= weight;
      if (scattered) {
        t_scatter = stop_t;
        break;
      }
      if (h.tri < 0) break;
      p = resolve(rd, h);
      p.media = media;
      p.media_count = media_count;
      bool through = !material_has_surface(p.material) ||
                     (p.alpha_mode != 0 && alpha_passes(p, p.alpha_mode == 2 ? rnd() : 0.0));
      // catch_shadow: a camera ray's first shadow catcher measures the share
      // of its direct light the other objects leave it, then goes on through.
      if (!through && g_depth == 0 && !caught &&
          (texelFetch(t_shading, h.tri * 5 + 4).z & 4u) != 0u) {
        Surface q = p;
        q.catcher = true;
        float lit = lum(direct_light(q, -rd, bvec4(false)));
        float open = lum(g_direct_unshadowed);
        catcher_shade = open > 0.0 ? clamp(lit / open, 0.0, 1.0) : 1.0;
        caught = true;
        ro = spawn(p.pos, p.ng, rd);
        continue;
      }
      if (!through) break;
      if (transparent_depth >= min(u_transparent_bounces, 1024)) {
        stop_path = true;
        break;
      }
      ++transparent_depth;
      cross_boundary(p, media, media_count);
      ro = spawn(p.pos, p.ng, rd);
    }
    if (stop_path) break;
    vec3 wo = -rd;
    // budget_of in src/path_trace.cpp.
    bvec4 budget = g_depth < max_depth
                       ? bvec4(diffuse_depth < u_diffuse_bounces, glossy_depth < u_glossy_bounces,
                               transmission_depth < u_transmission_bounces,
                               volume_depth < u_volume_bounces)
                       : bvec4(false);
    BsdfSample b;
    if (scattered) {
      // scatter_in_volume: one of the volumes, by how much it scatters,
      // lends its phase function.
      if (maxc(g_throughput) <= 0.0) break;
      float total = 0.0;
      for (int i = 0; i < media_count; ++i) total += lum(sigma_s_of(media[i]));
      if (!(total > 0.0)) break;
      float pk = rnd() * total;
      int k = media[media_count - 1];
      for (int i = 0; i < media_count; ++i) {
        float w = lum(sigma_s_of(media[i]));
        if (pk < w || i + 1 == media_count) {
          k = media[i];
          break;
        }
        pk -= w;
      }
      vec3 ssk = sigma_s_of(k);
      g_throughput *= share_of(ssk, m_ss) / (lum(ssk) / total);
      p.pos = ro + rd * t_scatter;
      p.ng = vec3(0.0);
      p.n = wo;
      p.base = vec3(1.0);
      p.emission = vec3(0.0);
      p.transmission = 0.0;
      p.inside = false;
      p.diffuse_only = false;
      p.material = -1;
      p.media = media;
      p.media_count = media_count;
      p.medium = true;
      p.anisotropy = anisotropy_of(k);
      if (g_depth == 0) {
        coverage = 1.0;
        albedo = share_of(m_ss, m_st);
        normal = vec3(0.0);
        distance = t_scatter;
        if (u_passes != 0) {
          g_aov[5].rgb = vec3(1.0);
          g_aov[6].rgb = vec3(0.0);
          if (u_passes == 2) break;
          g_aov[0].a = ambient_occlusion(p.pos, wo, seed);
        }
      }
      add_direct(direct_light(p, wo, budget));
      if (g_depth >= max_depth) break;
      b = sample_bsdf(p, wo);
    } else {
      if (h.tri < 0) {
        vec3 sky = g_depth == 0 ? background_radiance(rd) : env_radiance(rd);
        if (g_depth == 0 && u_camera_bg > 0) {
          ivec2 at = ivec2(x, y);
          bool inside = true;
          if (u_aperture > 0.0 && u_ortho == 0) {
            float z = dot(rd, u_cam_fwd);
            vec2 uv = vec2(dot(rd, u_cam_right) / (z * u_half_w) * 0.5 + 0.5,
                           0.5 - dot(rd, u_cam_up) / (z * u_half_h) * 0.5);
            inside = z > 0.0 && all(greaterThanEqual(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)));
            at = ivec2(floor(uv * vec2(u_size)));
          }
          if (inside)
            sky = f3(texelFetch(t_env, u_camera_bg - 1 + at.y * u_size.x + at.x));
        }
        vec3 le = sky * u_env_exposure;
        if (g_depth == 0) {
          if (u_show_env == 1) {
            g_radiance += le;
            coverage = 1.0;
          }
        } else {
          float w = hit_weight(bsdf_pdf, continue_pdf, env_pdf(rd));
          add_found(le * w);
        }
        break;
      }
      // A holdout is a hole in the image: nothing of it, and no coverage.
      if (g_depth == 0 && (texelFetch(t_shading, h.tri * 5 + 4).z & 1u) != 0u) {
        coverage = 0.0;
        break;
      }
      if (g_depth == 0) {
        coverage = 1.0;
        albedo = p.base;
        normal = p.n;
        distance = h.t;
        if (u_passes != 0) {
          pass_colors(p, wo);
          g_aov[5].a = float(texelFetch(t_shading, h.tri * 5 + 1).w);
          g_aov[6].a = float(texelFetch(t_shading, h.tri * 5 + 2).w);
          if (u_passes == 2) break;
          g_aov[0].a = ambient_occlusion(p.pos, p.ng, seed);
          if (u_sample == 0u) {
            g_aov[1].a = float(texelFetch(t_shading, h.tri * 5 + 1).w);
            g_aov[2].a = float(texelFetch(t_shading, h.tri * 5 + 2).w);
          }
        }
      }
      // Emission a BSDF ray met, weighted against direct_emitters
      // (emission_weight in src/path_trace.cpp).
      if (maxc(p.emission) > 0.0) {
        float chance = bsdf_pdf > 0.0 && u_emitter_count > 0 ? emitter_chance(h.tri, from) : 0.0;
        float lp = chance > 0.0 ? chance * triangle_point_pdf(h.tri, from.pos, p.pos) : 0.0;
        add_found(p.emission * (u_env_exposure * hit_weight(bsdf_pdf, continue_pdf, lp)));
      }
      if (dot(p.n, wo) <= 0.0) break;
      add_direct(direct_light(p, wo, budget));
      if (g_depth >= max_depth) break;
      b = sample_bsdf(p, wo);
      if (b.lobe == LOBE_SSS) {
        if (diffuse_depth >= u_diffuse_bounces) break;
        Surface exit_point;
        vec3 walk = vec3(1.0);
        if (!random_walk(p, b.wi, exit_point, walk)) break;
        g_throughput *= b.weight * walk;
        vec3 exit_wo = exit_point.n;
        add_direct(direct_light(exit_point, exit_wo, budget));
        b = sample_bsdf(exit_point, exit_wo);
        p = exit_point;
      }
    }
    if (b.lobe != LOBE_REFLECT && b.lobe != LOBE_TRANSMIT) break;
    float b_continue_pdf = continuable_pdf(budget, p, b.wi, b.pdf, b.pdf_diffuse);
    if (b.ray == 2u) {if (diffuse_depth >= u_diffuse_bounces) break; ++diffuse_depth;}
    else if (b.ray == 8u) {if (transmission_depth >= u_transmission_bounces) break; ++transmission_depth;}
    else if (b.ray == 32u) {if (volume_depth >= u_volume_bounces) break; ++volume_depth;}
    else {if (glossy_depth >= u_glossy_bounces) break; ++glossy_depth;}
    ray_type=b.ray;
    g_throughput *= b.weight;
    if (g_depth == 0) g_share = b.share;
    ro = spawn(p.pos, p.ng, b.wi);
    rd = b.wi;
    // media_toward: the path's volumes change where it crosses a surface.
    if (!p.medium && dot(p.ng, b.wi) < 0.0) cross_boundary(p, media, media_count);
    bsdf_pdf = b.pdf;
    continue_pdf = b_continue_pdf;
    from = receiver_of(p);
    if (g_depth >= ROULETTE_DEPTH) {
      float q = clamp(maxc(g_throughput), 0.05, 1.0);
      if (rnd() >= q) break;
      g_throughput /= q;
    }
  }
  if (any(isnan(g_radiance)) || any(isinf(g_radiance))) g_radiance = vec3(0.0);
  // trace_path: what is behind a catcher, darkened by its shadow, over the
  // shadow as black with alpha.
  if (caught) {
    g_radiance *= catcher_shade;
    for (int i = 0; i < 5; ++i) g_aov[i].rgb *= catcher_shade;
    coverage = (1.0 - catcher_shade) + coverage * catcher_shade;
  }
  float l = lum(g_radiance);
  out_color = vec4(g_radiance, coverage);
  out_albedo = vec4(albedo, distance);
  out_normal = vec4(normal, l * l);
}
