// Custom surface relief (dcc/surface_relief.hpp), shared by the viewport's
// mesh shader and both GPU tracers. The includer defines
// `uint relief_t(uint i)` and `uint relief_w(uint i)`, reading word i of a
// ReliefPack's table and tiles. Mirrors dcc::ReliefSampler::bend and
// dcc::ReliefSampler::paint.
vec2 relief_unpack(uint w) {
  return vec2(float(int(w << 16) >> 16), float(int(w) >> 16)) / 4096.0;
}
// Bilinear slopes of one projection at fraction f of the cell.
vec2 relief_slope(uint base, vec2 f) {
  vec2 x = f * 8.0 + 0.5;
  vec2 lo = clamp(floor(x), 0.0, 8.0);
  vec2 t = x - lo;
  uint i0 = base + uint(lo.y) * 10u + uint(lo.x);
  vec2 a = relief_unpack(relief_w(i0));
  vec2 b = relief_unpack(relief_w(i0 + 1u));
  vec2 c = relief_unpack(relief_w(i0 + 10u));
  vec2 d = relief_unpack(relief_w(i0 + 11u));
  vec2 top = a + (b - a) * t.x;
  vec2 bottom = c + (d - c) * t.x;
  return top + (bottom - top) * t.y;
}
// The tile `p` reads in layer `layer` (1-based): its first word, or
// 0xFFFFFFFF; `tile0` the layer's first tile word, `f` the fraction of the
// cell. p in the relief's space.
uint relief_find(uint layer, vec3 p, out uint tile0, out vec3 f) {
  tile0 = 0u;
  f = vec3(0.0);
  if (layer == 0u || layer > relief_t(0u)) return 0xFFFFFFFFu;
  uint h = 1u + 4u * (layer - 1u);
  uint toff = relief_t(h);
  uint mask = relief_t(h + 1u);
  tile0 = relief_t(h + 2u);
  float cell = uintBitsToFloat(relief_t(h + 3u));
  if (!(cell > 0.0)) return 0xFFFFFFFFu;
  vec3 q = p / cell;
  vec3 fl = floor(q);
  ivec3 c = ivec3(fl);
  f = q - fl;
  uint slot = (uint(c.x) * 73856093u ^ uint(c.y) * 19349663u ^
               uint(c.z) * 83492791u) & mask;
  for (uint k = 0u; k <= mask; ++k) {
    uint e = toff + slot * 4u;
    uint t = relief_t(e + 3u);
    if (t == 0xFFFFFFFFu) break;
    if (int(relief_t(e)) == c.x && int(relief_t(e + 1u)) == c.y &&
        int(relief_t(e + 2u)) == c.z)
      return tile0 + t;
    slot = (slot + 1u) & mask;
  }
  return 0xFFFFFFFFu;
}
vec3 relief_weights(vec3 n) {
  vec3 w = n * n;
  w *= w;
  return w / max(w.x + w.y + w.z, 1e-12);
}
// dcc::ReliefSampler::bend: layer (1-based), point and unit normal in the
// relief's space.
vec3 relief_bend(uint layer, vec3 p, vec3 n) {
  uint tile0;
  vec3 f;
  uint base = relief_find(layer, p, tile0, f);
  if (base == 0xFFFFFFFFu) return n;
  vec3 w = relief_weights(n);
  vec3 g = vec3(0.0);
  vec2 d = relief_slope(base, f.yz);
  g.y += w.x * d.x;
  g.z += w.x * d.y;
  d = relief_slope(base + 100u, f.xz);
  g.x += w.y * d.x;
  g.z += w.y * d.y;
  d = relief_slope(base + 200u, f.xy);
  g.x += w.z * d.x;
  g.y += w.z * d.y;
  g -= dot(g, n) * n;
  vec3 bent = n - g;
  float len = length(bent);
  return len > 0.0 ? bent / len : n;
}
// One projection's paint, every texel weighed by its bilinear share, its
// coverage and the projection's weight, added into `sum` (colour and
// roughness, metallic) and `covered`.
void relief_paint_axis(uint at0, float weight, vec2 f, inout vec3 colour,
                       inout vec2 rm, inout float covered) {
  if (!(weight > 0.0)) return;
  vec2 x = f * 8.0 + 0.5;
  vec2 lo = clamp(floor(x), 0.0, 8.0);
  vec2 t = x - lo;
  uint at = at0 + 2u * (uint(lo.y) * 10u + uint(lo.x));
  uint taps[4] = uint[4](at, at + 2u, at + 20u, at + 22u);
  float share[4] = float[4]((1.0 - t.x) * (1.0 - t.y), t.x * (1.0 - t.y),
                            (1.0 - t.x) * t.y, t.x * t.y);
  for (int k = 0; k < 4; ++k) {
    uint c = relief_w(taps[k]);
    uint m = relief_w(taps[k] + 1u);
    float cw = weight * share[k] * float(c >> 24u) / 255.0;
    if (!(cw > 0.0)) continue;
    colour += cw * vec3(float(c & 255u), float((c >> 8u) & 255u),
                        float((c >> 16u) & 255u));
    rm += cw * vec2(float(m & 255u), float((m >> 8u) & 255u));
    covered += cw;
  }
}
// dcc::ReliefSampler::paint: the relief's paint at p (sRGB colour 0..1 and
// coverage), its roughness and metallic in `rough_metal`.
vec4 relief_paint(uint layer, vec3 p, vec3 n, out vec2 rough_metal) {
  rough_metal = vec2(0.0);
  uint tile0;
  vec3 f;
  uint base = relief_find(layer, p, tile0, f);
  if (base == 0xFFFFFFFFu) return vec4(0.0);
  uint link = relief_w(base + 300u);
  if (link == 0xFFFFFFFFu) return vec4(0.0);
  uint block = tile0 + link;
  vec3 w = relief_weights(n);
  vec3 colour = vec3(0.0);
  vec2 rm = vec2(0.0);
  float covered = 0.0;
  relief_paint_axis(block, w.x, f.yz, colour, rm, covered);
  relief_paint_axis(block + 200u, w.y, f.xz, colour, rm, covered);
  relief_paint_axis(block + 400u, w.z, f.xy, colour, rm, covered);
  if (!(covered > 0.0)) return vec4(0.0);
  float scale = 1.0 / (covered * 255.0);
  rough_metal = rm * scale;
  return vec4(colour * scale, min(covered, 1.0));
}
