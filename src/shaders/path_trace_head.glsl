// Shared by both GPU tracers: constants, random numbers, small helpers.
const float PI = 3.14159265358979;
const float INV_PI = 0.318309886183791;
const uint NO_MAP = 0xFFFFFFFFu;
const int MAX_WALK_STEPS = 256;
const int ROULETTE_DEPTH = 3;
const int MATERIAL_TEXELS = 13; // trace::kGpuMaterialTexels
const int MAX_ALPHA_SKIPS = 64;
const int LIGHT_TEXELS = 7; // GpuScenePack::lights

// ---- random numbers --------------------------------------------------------
uint g_rng;
uint pcg(uint v) {
  uint s = v * 747796405u + 2891336453u;
  uint w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
  return (w >> 22u) ^ w;
}
float rnd() {
  g_rng = pcg(g_rng);
  return float(g_rng >> 8u) * (1.0 / 16777216.0);
}

vec3 f3(uvec4 v) { return uintBitsToFloat(v.xyz); }
float lum(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
float maxc(vec3 v) { return max(v.x, max(v.y, v.z)); }

// Duff et al. orthonormal basis, as trace::Frame.
void basis(vec3 n, out vec3 t, out vec3 b) {
  float s = n.z >= 0.0 ? 1.0 : -1.0;
  float a = -1.0 / (s + n.z);
  float c = n.x * n.y * a;
  t = vec3(1.0 + s * n.x * n.x * a, s * c, -s * n.x);
  b = vec3(c, s + n.y * n.y * a, -n.y);
}
vec3 to_world(vec3 v, vec3 n) {
  vec3 t, b;
  basis(n, t, b);
  return t * v.x + b * v.y + n * v.z;
}
vec3 to_local(vec3 v, vec3 n) {
  vec3 t, b;
  basis(n, t, b);
  return vec3(dot(v, t), dot(v, b), dot(v, n));
}

