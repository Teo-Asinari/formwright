// Shader programs, render targets and the GPU side of paint sessions.
#include "dcc/brush_dynamics.hpp"
#include "dcc/brush_image.hpp"
#include "dcc/surface_relief.hpp"
#include "viewport_common.hpp"

namespace formwright_viewport {

GLuint shader(GLenum type, const char *source) {
    const GLuint id = glCreateShader(type);
    glShaderSource(id, 1, &source, nullptr);
    glCompileShader(id);
    GLint ok{};
    glGetShaderiv(id, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        std::array<char, 1024> log{};
        glGetShaderInfoLog(id, static_cast<GLsizei>(log.size()), nullptr,
                           log.data());
        throw std::runtime_error(std::string("shader compile: ") + log.data());
    }
    return id;
}
GLuint link_program(const char *vs_src, const char *fs_src,
                    bool mesh_attribs) {
    const auto v = shader(GL_VERTEX_SHADER, vs_src);
    const auto f = shader(GL_FRAGMENT_SHADER, fs_src);
    const auto p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    if (mesh_attribs) {
        glBindAttribLocation(p, 0, "a_position");
        glBindAttribLocation(p, 1, "a_normal");
        glBindAttribLocation(p, 2, "a_uv");
    } else {
        glBindAttribLocation(p, 0, "a_position");
        glBindAttribLocation(p, 1, "a_color");
    }
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok{};
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok)
        throw std::runtime_error("shader link failed");
    return p;
}

constexpr auto kProject = R"(
uniform vec3 camera_pos;
uniform vec3 camera_target;
uniform float aspect;
uniform int ortho;
uniform float ortho_scale;
uniform float view_half;
// Clip planes, scaled with the orbit so neither a close look nor a far one
// cuts the scene or the grid; 0 falls back to the old fixed 0.05 and 100.
uniform float near_clip;
uniform float far_clip;
// Off-axis: the view's centre moved to the middle of the unobstructed
// area (Viewport::view_shift), in NDC.
uniform vec2 view_shift;
vec4 project_world_centred(vec3 world);
vec4 project_world(vec3 world) {
  vec4 p = project_world_centred(world);
  p.xy += view_shift * p.w;
  return p;
}
vec4 project_world_centred(vec3 world) {
  vec3 f = normalize(camera_target - camera_pos);
  vec3 world_up = abs(f.y) > 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
  vec3 s = normalize(cross(f, world_up));
  vec3 u = cross(s, f);
  vec3 rel = world - camera_pos;
  vec3 cam = vec3(dot(s, rel), dot(u, rel), -dot(f, rel));
  float persp = 1.0 / tan(max(view_half, 0.01));
  float near_p = far_clip > 0.0 ? near_clip : 0.05;
  float far_p = far_clip > 0.0 ? far_clip : 100.0;
  float A = (far_p + near_p) / (near_p - far_p);
  float B = (2.0 * far_p * near_p) / (near_p - far_p);
  if (ortho == 1) {
    // Orthographic depth is linear, and spans both sides of the eye the way
    // Blender's does. The perspective A/B above assume a divide by -cam.z;
    // without it everything past ~1 unit from the eye fell outside the
    // depth range and ortho view drew nothing.
    float sxy = ortho_scale;
    return vec4(cam.x * sxy / aspect, cam.y * sxy, -cam.z / far_p, 1.0);
  }
  return vec4(cam.x * persp / aspect, cam.y * persp, cam.z * A + B, -cam.z);
}
)";
// Shared by the mesh shader, which reads normal maps through it, and the
// tri-planar fill, which writes them through its inverse: the two must agree.
constexpr auto kCotangentFrame = R"(
// There is no tangent attribute, so the frame comes from screen-space
// derivatives of position and UV (Mikkelsen's cotangent frame).
mat3 cotangent_frame(vec3 n, vec3 dp1, vec3 dp2, vec2 duv1, vec2 duv2) {
  vec3 dp2perp = cross(dp2, n);
  vec3 dp1perp = cross(n, dp1);
  vec3 t = dp2perp * duv1.x + dp1perp * duv2.x;
  vec3 b = dp2perp * duv1.y + dp1perp * duv2.y;
  float m = max(dot(t, t), dot(b, b));
  if (m < 1e-16) return mat3(1.0);
  return mat3(t * inversesqrt(m), b * inversesqrt(m), n);
}
)";

GLuint mesh_program() {
    const std::string vs = std::string("#version 330 core\n") +
                           R"(layout(location=0) in vec3 a_position;
layout(location=1) in vec3 a_normal;
layout(location=2) in vec2 a_uv;
// Surface sculpting's face set per vertex; 0, the default for every other
// mesh, is none.
layout(location=3) in uint a_face_set;
// Volumetric voxel paint, per vertex: colour (sRGB) and metallic,
// roughness, painted weight; read where vertex_material is set.
layout(location=4) in vec4 a_material;
layout(location=5) in vec4 a_metal_rough;
// Emission colour (sRGB) and strength (of 10); subsurface weight and radius.
layout(location=6) in vec4 a_emission;
layout(location=7) in vec4 a_subsurface;
// Surface detail: pattern, depth, size (dcc/detail_maps.hpp), as bytes.
layout(location=8) in vec4 a_detail;
out vec3 v_pos;
out vec3 v_normal;
out vec2 v_uv;
flat out uint v_face_set;
out vec4 v_material;
out vec4 v_metal_rough;
out vec4 v_emission;
out vec4 v_subsurface;
flat out vec3 v_detail;
// Custom surface relief's layer (dcc/surface_relief.hpp), 0 none.
flat out uint v_relief;
out vec3 v_detail_pos;
out vec3 v_detail_n;
uniform mat4 model;
// From the vertices' space to the object's own, where detail is laid: the
// identity for scene meshes, the object's inverse for the live sculpt.
uniform mat4 detail_space;
uniform mat3 normal_matrix;
)" + kProject + R"(
void main() {
  vec3 world = (model * vec4(a_position, 1.0)).xyz;
  v_pos = world;
  v_normal = normal_matrix * a_normal;
  v_uv = a_uv;
  v_face_set = a_face_set;
  v_material = a_material;
  v_metal_rough = a_metal_rough;
  v_emission = a_emission;
  v_subsurface = a_subsurface;
  v_detail = a_detail.xyz;
  v_relief = uint(a_detail.w * 255.0 + 0.5);
  v_detail_pos = (detail_space * vec4(a_position, 1.0)).xyz;
  v_detail_n = mat3(detail_space) * a_normal;
  gl_Position = project_world(world);
}
)";
    const std::string fs =
        std::string(R"(#version 330 core
in vec3 v_pos;
in vec3 v_normal;
in vec2 v_uv;
flat in uint v_face_set;
in vec4 v_material;
in vec4 v_metal_rough;
in vec4 v_emission;
in vec4 v_subsurface;
flat in vec3 v_detail;
flat in uint v_relief;
in vec3 v_detail_pos;
// Every relief layer's table and tiles (dcc::ReliefPack).
uniform usamplerBuffer relief_table;
uniform usamplerBuffer relief_tiles;
in vec3 v_detail_n;
// The patterns, one layer each (dcc::detail_heights), and the object's
// normal matrix, from its own space to the world's.
uniform sampler2DArray detail_maps;
uniform mat3 detail_to_world;
// 1: the live voxel sculpt, every vertex its paint. 2: a mesh carrying voxel
// paint, blended over the draw's own material by each vertex's painted
// weight (PreviewVertexMaterial). 0: none.
uniform int vertex_material;
out vec4 color;
uniform vec3 albedo;
// Tint surface sculpt face sets, each its own hue.
uniform int face_sets;
// Tint what the hand sculpted (the face set's top bit).
uniform int hand_marks;
uniform sampler2D base_color_map;
uniform sampler2D roughness_map;
uniform sampler2D metallic_map;
uniform sampler2D normal_map;
uniform sampler2D height_map;
uniform sampler2D emissive_map;
uniform sampler2D subsurface_map;
// Painted subchannels, read only where has_sub_maps says one is painted:
// emission strength (x, 0..1 of kEmissionStrengthRange), subsurface radius
// (y, a colour) and scale (z, 0..1 of kSubsurfaceScaleRange). Premultiplied:
// where a texel is not fully painted the material's own value shows through.
uniform sampler2D emission_strength_map;
uniform sampler2D subsurface_radius_map;
uniform sampler2D subsurface_scale_map;
uniform ivec3 has_sub_maps;
uniform sampler2D brdf_lut;
uniform sampler2D env_map;
uniform sampler2D shadow_map;
uniform int use_maps;
// The draw's BsdfInputs (dcc/preview_io.hpp): emission colour and strength;
// alpha, alpha mode (0 opaque, 1 clip, 2 blend), cutoff, transmission; IOR,
// coat, coat roughness, sheen; sheen roughness and tint; specular level and
// tint. An emissive map stands for the emission colour.
uniform vec4 emission;
uniform int has_emissive_map;
uniform vec4 bsdf_alpha;
uniform vec4 bsdf_layers;
uniform vec4 bsdf_sheen;
uniform vec4 bsdf_specular;
uniform int has_normal_map;
uniform int has_height_map;
uniform int env_mip_count;
uniform float env_exposure;
uniform vec3 sh_probe[9];
uniform vec3 camera_pos;
uniform vec3 camera_target;
uniform vec3 ambient;
uniform float exposure;
uniform int selected;
uniform float object_alpha;
uniform float flash;
uniform int shade_mode;
// Flat shading: the triangle's own normal from screen-space derivatives,
// turned to the side the interpolated normal faces.
uniform int flat_shading;
// Surface sculpting carries each vertex's mask in the UV slot's first
// component; masked clay reads darker.
uniform int mask_shade;
// The texel-density checker, and how many squares it lays across the unit
// square. Sized so one square is a fixed number of texels, which is what makes
// an uneven square mean something.
uniform int checker;
uniform float checker_squares;
// The paint freeze over the painted object: frozen areas read dimmed and
// hatched in cold blue, so what a stroke cannot reach is plain to see.
uniform int freeze_shade;
uniform sampler2D freeze_map;
uniform int light_count;
uniform vec3 light_color[8];
uniform vec3 light_position[8];
uniform vec3 light_direction[8];
uniform vec4 light_params[8];
uniform int shadow_light;
uniform mat4 shadow_matrix;
uniform float shadow_texel;
uniform float shadow_bias;
const float PI = 3.14159265359;
vec3 to_linear(vec3 c){ return pow(max(c, vec3(0.0)), vec3(2.2)); }
vec3 to_srgb(vec3 c){ return pow(clamp(c, 0.0, 1.0), vec3(0.45454545)); }
// World is Y-up; the probe frame dcc::sh9_project_equirect uses is Z-up, with
// row 0 at the +Z pole and phi sweeping +X toward +Y. Getting this wrong tips
// the sky on its side, so the conversion lives in one place.
vec3 to_probe(vec3 d){ return vec3(d.x, -d.z, d.y); }
vec2 equirect_uv(vec3 world_dir) {
  vec3 d = normalize(to_probe(world_dir));
  float phi = atan(d.y, d.x);
  if (phi < 0.0) phi += 6.28318530718;
  float theta = acos(clamp(d.z, -1.0, 1.0));
  return vec2(phi * 0.159154943, theta * 0.318309886);
}
// Mirrors dcc::sh9_irradiance: convolving with the clamped-cosine lobe leaves
// one constant per band (pi, 2pi/3, pi/4).
vec3 sh_irradiance(vec3 n) {
  vec3 d = normalize(to_probe(n));
  float b[9] = float[9](0.282095, 0.488603 * d.y, 0.488603 * d.z, 0.488603
      * d.x,
                        1.092548 * d.x * d.y, 1.092548 * d.y * d.z,
                        0.315392 * (3.0 * d.z * d.z - 1.0), 1.092548 * d.x
                            * d.z,
                        0.546274 * (d.x * d.x - d.y * d.y));
  const float band[9] = float[9](PI, 2.0943951, 2.0943951, 2.0943951,
      0.7853982,
                                 0.7853982, 0.7853982, 0.7853982, 0.7853982);
  vec3 total = vec3(0.0);
  for (int i = 0; i < 9; ++i) total += sh_probe[i] * (band[i] * b[i]);
  return max(total, vec3(0.0));
}
float d_ggx(float noh, float a) {
  float a2 = a * a;
  float d = noh * noh * (a2 - 1.0) + 1.0;
  return a2 / max(PI * d * d, 1e-8);
}
// Height-correlated Smith, already carrying the 1 / (4 NoV NoL) denominator.
float v_smith(float nov, float nol, float a) {
  float a2 = a * a;
  float gv = nol * sqrt(nov * nov * (1.0 - a2) + a2);
  float gl = nov * sqrt(nol * nol * (1.0 - a2) + a2);
  return 0.5 / max(gv + gl, 1e-6);
}
vec3 f_schlick(float u, vec3 f0) { return f0 + (1.0 - f0) * pow(1.0 - u,
    5.0); }
// Charlie sheen with Neubelt's visibility, as the path tracer has it.
float d_charlie(float noh, float a) {
  float inv = 1.0 / a;
  return (2.0 + inv) * pow(max(1.0 - noh * noh, 0.0), inv * 0.5) / (2.0 * PI);
}
float v_neubelt(float nov, float nol) {
  return 1.0 / max(4.0 * (nol + nov - nol * nov), 1e-6);
}
// A per-pixel threshold for hashed alpha, stable while the view holds still.
float alpha_hash(vec2 p) {
  return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}
)") + kCotangentFrame +
        dcc::relief_glsl("texelFetch(relief_table, int(i)).r",
                         "texelFetch(relief_tiles, int(i)).r") +
        R"(
float shadow_factor(vec3 world, float nol) {
  vec4 lc = shadow_matrix * vec4(world, 1.0);
  vec3 p = lc.xyz / max(lc.w, 1e-6);
  if (any(lessThan(p, vec3(-1.0))) || any(greaterThan(p,
      vec3(1.0)))) return 1.0;
  vec2 uv = p.xy * 0.5 + 0.5;
  float depth = p.z * 0.5 + 0.5;
  // Slope scaling: a surface nearly edge-on to the light spans many texels of
  // depth inside one shadow-map sample, so a flat bias would acne it.
  float bias = shadow_bias * (1.0 + 3.0 * (1.0 - nol));
  float sum = 0.0;
  for (int y = -1; y <= 1; ++y)
    for (int x = -1; x <= 1; ++x) {
      float d = texture(shadow_map, uv + vec2(float(x), float(y))
          * shadow_texel).r;
      sum += (depth - bias) <= d ? 1.0 : 0.0;
    }
  return sum / 9.0;
}
void main(){
  vec4 base_texel = texture(base_color_map, v_uv);
  vec3 base = use_maps == 1 ? to_linear(base_texel.rgb) : to_linear(albedo);
  float paint_w = vertex_material == 1 ? 1.0
                 : vertex_material == 2 ? v_metal_rough.z : 0.0;
  if (paint_w > 0.0) base = mix(base, to_linear(v_material.rgb), paint_w);
  // Relief paint: the surface finish finer than the voxels, over their
  // paint by its coverage, as dcc::ReliefSampler::paint reads it.
  vec2 relief_rm = vec2(0.0);
  float relief_cov = 0.0;
  if (vertex_material != 0 && v_relief != 0u) {
    vec4 rp = relief_paint(v_relief, v_detail_pos, normalize(v_detail_n),
                           relief_rm);
    relief_cov = rp.a;
    if (relief_cov > 0.0) base = mix(base, to_linear(rp.rgb), relief_cov);
  }
  // Alpha in Material and Rendered: clip at the cutoff; blend hashed, as
  // EEVEE's Hashed mode draws it, so nothing has to be sorted.
  if (use_maps == 1 && bsdf_alpha.y > 0.5) {
    float alpha = clamp(bsdf_alpha.x * base_texel.a, 0.0, 1.0);
    float cut = bsdf_alpha.y < 1.5 ? bsdf_alpha.z
                                   : alpha_hash(gl_FragCoord.xy);
    if (alpha < cut || alpha <= 0.0) discard;
  }
  uint face_set = v_face_set & 0x7FFFFFFFu;
  if (mask_shade == 1 && face_sets == 1 && face_set != 0u) {
    // Golden-ratio hues, so neighbouring ids never look alike, at pastel
    // saturation over the clay.
    float hue = fract(float(face_set) * 0.61803399);
    vec3 tint = clamp(abs(fract(hue + vec3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0
        - 3.0) - 1.0, 0.0, 1.0);
    base = mix(base, to_linear(mix(vec3(1.0), tint, 0.55)) * base * 1.35, 0.8);
  }
  if (mask_shade == 1 && hand_marks == 1 && v_face_set >= 0x80000000u)
    // A cool wash: the clay stays readable, and it is neither the mask's dark
    // nor the pose's orange.
    base = mix(base, vec3(0.20, 0.62, 0.80), 0.45);
  if (mask_shade == 1) {
    base *= 1.0 - 0.6 * clamp(v_uv.x, 0.0, 1.0);
    // Surface pose marking shares the otherwise unused second UV component.
    // A warm overlay remains readable on both the clay and its dark mask.
    base = mix(base, vec3(1.0, 0.24, 0.055),
               0.78 * clamp(v_uv.y, 0.0, 1.0));
  }
  // Texel density, read off the same UVs painting uses. Squares that look even
  // and square carry even density; one stretched long is surface spending too
  // few texels in that direction, one shrunk is surface hoarding them. It
  // replaces the base colour rather than tinting it, so nothing painted can be
  // mistaken for the measurement. Surface sculpting parks its mask in the UV
  // slot, so there is no real UV to read and the checker stays off there.
  if (checker == 1 && mask_shade == 0) {
    vec2 p = v_uv * checker_squares;
    // Box-filtered rather than sampled: squares smaller than a pixel would
    // otherwise alias into moire, and moire on a dense mesh reads as density
    // variation that is not there. Integrating the square wave over the pixel
    // footprint fades them to flat grey instead, which reads as "too fine to
    // judge here" -- the honest answer.
    vec2 w = max(fwidth(p), vec2(1e-5));
    vec2 i = 2.0 * (abs(fract((p - 0.5 * w) * 0.5) - 0.5) -
                    abs(fract((p + 0.5 * w) * 0.5) - 0.5)) / w;
    float pattern = 0.5 - 0.5 * i.x * i.y;
    base = to_linear(mix(vec3(0.17, 0.18, 0.21), vec3(0.83, 0.84, 0.87),
        pattern));
  }
  if (freeze_shade == 1) {
    float frozen = texture(freeze_map, v_uv).r;
    float hatch = step(0.5, fract((gl_FragCoord.x + gl_FragCoord.y) / 14.0));
    vec3 cold = base * 0.35 + to_linear(vec3(0.22, 0.42, 0.85)) * (0.18 + 0.22 * hatch);
    base = mix(base, cold, frozen);
  }
  if (shade_mode == 0) {
    vec3 solid = mix(to_srgb(base), vec3(0.78), 0.2);
    color = vec4(solid, object_alpha);
    return;
  }
  vec3 N = normalize(v_normal);
  if (flat_shading != 0) {
    vec3 face = cross(dFdx(v_pos), dFdy(v_pos));
    if (dot(face, face) > 1e-20) {
      face = normalize(face);
      N = dot(face, N) < 0.0 ? -face : face;
    }
  }
  // Custom relief painted on the voxels, before the detail (as the tracers
  // order them), in the object's own space, as
  // dcc::ReliefSampler bends it; whether or not the vertex is painted.
  if (vertex_material != 0 && v_relief != 0u) {
    vec3 n = normalize(v_detail_n);
    vec3 bent = relief_bend(v_relief, v_detail_pos, n);
    vec3 from = normalize(detail_to_world * n);
    vec3 delta = normalize(detail_to_world * bent) - from;
    if (dot(N, from) < 0.0) delta = -delta;
    N = normalize(N + delta);
  }
  // Voxel paint's surface detail, triplanar in the object's own space, as
  // dcc::detail_normal bends it (and the tracers after it).
  float pattern = floor(v_detail.x * 255.0 + 0.5);
  if (paint_w > 0.0 && pattern > 0.5) {
    float tile = 0.002 * exp2(v_detail.z * 255.0 / 24.0);
    float k = floor(v_detail.y * 255.0 * paint_w + 0.5) * (1.0 / 255.0)
              * (1.2 / 16.0);
    vec3 n = normalize(v_detail_n);
    vec3 w = n * n;
    w *= w;
    w /= max(w.x + w.y + w.z, 1e-12);
    float layer = pattern - 1.0;
    float e = 1.0 / 256.0;
    vec3 p = v_detail_pos / tile;
    vec3 g = vec3(0.0);
    vec2 uv;
    uv = p.yz;
    g.y += w.x * (texture(detail_maps, vec3(uv + vec2(e, 0.0), layer)).r -
                  texture(detail_maps, vec3(uv - vec2(e, 0.0), layer)).r) / (2.0 * e);
    g.z += w.x * (texture(detail_maps, vec3(uv + vec2(0.0, e), layer)).r -
                  texture(detail_maps, vec3(uv - vec2(0.0, e), layer)).r) / (2.0 * e);
    uv = p.xz;
    g.x += w.y * (texture(detail_maps, vec3(uv + vec2(e, 0.0), layer)).r -
                  texture(detail_maps, vec3(uv - vec2(e, 0.0), layer)).r) / (2.0 * e);
    g.z += w.y * (texture(detail_maps, vec3(uv + vec2(0.0, e), layer)).r -
                  texture(detail_maps, vec3(uv - vec2(0.0, e), layer)).r) / (2.0 * e);
    uv = p.xy;
    g.x += w.z * (texture(detail_maps, vec3(uv + vec2(e, 0.0), layer)).r -
                  texture(detail_maps, vec3(uv - vec2(e, 0.0), layer)).r) / (2.0 * e);
    g.y += w.z * (texture(detail_maps, vec3(uv + vec2(0.0, e), layer)).r -
                  texture(detail_maps, vec3(uv - vec2(0.0, e), layer)).r) / (2.0 * e);
    g -= dot(g, n) * n;
    vec3 bent = normalize(n - k * g);
    vec3 from = normalize(detail_to_world * n);
    vec3 delta = normalize(detail_to_world * bent) - from;
    if (dot(N, from) < 0.0) delta = -delta;
    N = normalize(N + delta);
  }
  if (shade_mode == 1) {
    vec3 forward = normalize(camera_target - camera_pos);
    vec3 world_up = abs(forward.y) > 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(0.0,
        1.0, 0.0);
    vec3 right = normalize(cross(forward, world_up));
    vec3 up = cross(right, forward);
    vec3 L_key = normalize(forward * 0.48 + up * 0.72 + right * -0.42);
    vec3 L_fill = normalize(forward * 0.22 + up * 0.18 + right * 0.82);
    vec3 L_rim = normalize(-forward * 0.20 + up * 0.88);
    float key = clamp(dot(N, L_key) * 0.5 + 0.5, 0.0, 1.0);
    float fill = clamp(dot(N, L_fill) * 0.5 + 0.5, 0.0, 1.0);
    float rim = pow(clamp(dot(N, L_rim), 0.0, 1.0), 2.0);
    // Painted voxels show their colour; plain clay keeps the neutral rig.
    vec3 clay = mix(to_linear(vec3(0.58, 0.59, 0.61)), base,
                    mix(0.28, 0.9, max(paint_w, relief_cov)));
    vec3 lit = clay * (0.20 + 0.58 * key + 0.30 * fill) + vec3(0.05) * rim;
    if (flash > 0.0) lit = mix(lit, vec3(0.62, 0.74, 1.0), flash);
    color = vec4(to_srgb(lit), object_alpha);
    return;
  }
  // Derivatives and the height lookup stay inside the branch. On a dense
  // mesh they otherwise run for every pixel even when both maps are absent,
  // which is what made orbit stall after a painted file was opened.
  float rough = clamp(paint_w >= 1.0 ? v_metal_rough.y
                         : mix(texture(roughness_map, v_uv).r, v_metal_rough.y,
                               paint_w), 0.045, 1.0);
  float metal = clamp(paint_w >= 1.0 ? v_metal_rough.x
                          : mix(texture(metallic_map, v_uv).r, v_metal_rough.x,
                                paint_w), 0.0, 1.0);
  rough = mix(rough, clamp(relief_rm.x, 0.045, 1.0), relief_cov);
  metal = mix(metal, relief_rm.y, relief_cov);
  float strength = emission.a;
  if (has_sub_maps.x == 1) {
    vec4 s = texture(emission_strength_map, v_uv);
    strength = s.r * 10.0 + emission.a * (1.0 - s.a);
  }
  vec3 emissive = (has_emissive_map == 1 ? to_linear(texture(emissive_map,
      v_uv).rgb) : emission.rgb) * strength;
  if (paint_w > 0.0)
    emissive = mix(emissive, to_linear(v_emission.rgb) * v_emission.a * 10.0,
                   paint_w);
  float transmission = clamp(bsdf_alpha.w, 0.0, 1.0);
  float ior = max(bsdf_layers.x, 1.0001);
  float coat = clamp(bsdf_layers.y, 0.0, 1.0);
  float coat_rough = clamp(bsdf_layers.z, 0.045, 1.0);
  float sheen = clamp(bsdf_layers.w, 0.0, 1.0);
  if (has_normal_map == 1 || has_height_map == 1) {
    vec3 dp1 = dFdx(v_pos), dp2 = dFdy(v_pos);
    vec2 duv1 = dFdx(v_uv), duv2 = dFdy(v_uv);
    mat3 tbn = cotangent_frame(N, dp1, dp2, duv1, duv2);
    vec3 tn = vec3(0.0, 0.0, 1.0);
    if (has_normal_map == 1) tn = texture(normal_map, v_uv).xyz * 2.0 - 1.0;
    // Painted height gets its relief from a screen-space gradient: it costs no
    // extra pass and reads correctly at the scale the stroke was made.
    if (has_height_map == 1) {
      float height = texture(height_map, v_uv).r;
      vec2 height_gradient = vec2(dFdx(height), dFdy(height));
      tn.xy -= height_gradient * 12.0;
    }
    N = normalize(tbn * normalize(tn));
  }
  vec3 V = normalize(camera_pos - v_pos);
  float nov = clamp(dot(N, V), 1e-4, 1.0);
  float r_ior = (bsdf_layers.x - 1.0) / (bsdf_layers.x + 1.0);
  vec3 f0_d = clamp(bsdf_specular.yzw
                        * (r_ior * r_ior * 2.0 * bsdf_specular.x),
                    0.0, 1.0);
  vec3 f0 = mix(f0_d, base, metal);
  vec3 diffuse_albedo = base * (1.0 - metal) * (1.0 - transmission);
  // What the coat leaves for everything under it.
  float under = 1.0 - coat * (0.04 + 0.96 * pow(1.0 - nov, 5.0));
  float subsurface = clamp(paint_w >= 1.0 ? v_subsurface.x
                               : mix(texture(subsurface_map, v_uv).r,
                                     v_subsurface.x, paint_w), 0.0, 1.0)
      * (1.0 - metal);
  // Image-based lighting. Material Preview is environment-only, the way
  // Blender's is; Rendered adds the scene lights on top.
  // The far side's irradiance only matters under painted subsurface, so
  // unpainted clay pays for one probe evaluation, not three.
  vec3 irradiance = sh_irradiance(N);
  if (subsurface > 0.0) {
    // A painted radius tints how far each colour wraps; a painted scale
    // saturates toward full wrap (0.05 units, Blender's default, is ~2/3).
    vec3 reach = mix(vec3(1.0), v_subsurface.yzw, paint_w);
    if (has_sub_maps.y == 1) {
      vec4 r = texture(subsurface_radius_map, v_uv);
      reach = r.rgb + vec3(1.0 - r.a);
    }
    if (has_sub_maps.z == 1) {
      vec4 k = texture(subsurface_scale_map, v_uv);
      float scale = k.a > 0.0 ? k.r / k.a : 0.0;
      reach *= mix(1.0, 1.0 - exp(-20.0 * scale), k.a);
    }
    irradiance = mix(irradiance, (irradiance + sh_irradiance(-N)) * 0.5,
                     subsurface * reach);
  }
  vec3 ibl_diffuse = irradiance * diffuse_albedo / PI;
  vec3 R = reflect(-V, N);
  float top_mip = float(max(env_mip_count - 1, 1));
  vec3 prefiltered = textureLod(env_map, equirect_uv(R), clamp(rough, 0.0,
      1.0) * top_mip).rgb;
  vec2 ab = texture(brdf_lut, vec2(nov, rough)).rg;
  vec3 ibl = ibl_diffuse + prefiltered * (f0 * ab.x + vec3(ab.y));
  // Glass sees the environment through itself, bent by its IOR and tinted
  // by the base colour; objects behind it are not refracted, as in EEVEE
  // without screen-space refraction.
  if (transmission > 0.0) {
    vec3 T = refract(-V, N, 1.0 / ior);
    if (dot(T, T) > 0.0) {
      vec3 through = textureLod(env_map, equirect_uv(T), clamp(rough, 0.0,
          1.0) * top_mip).rgb;
      ibl += through * base * (transmission * (1.0 - metal)) *
             (1.0 - (f0_d.x * ab.x + ab.y));
    }
  }
  if (sheen > 0.0)
    ibl += irradiance * bsdf_sheen.yzw * (sheen * 0.2 / PI);
  ibl *= under;
  if (coat > 0.0) {
    vec2 cab = texture(brdf_lut, vec2(nov, coat_rough)).rg;
    vec3 coat_env = textureLod(env_map, equirect_uv(R), coat_rough *
        top_mip).rgb;
    ibl += coat_env * (coat * (0.04 * cab.x + cab.y));
  }
  vec3 lit = (emissive + ambient * base * under + ibl) * env_exposure;
  // Material and Rendered both take scene lights. Material used to be
  // environment-only, so a light in the view lit nothing. Intensity is the
  // brightness on the light itself; the old exposure scale left a power of
  // 2 looking dark beside the environment.
  if (shade_mode >= 2) {
    float a = max(rough * rough, 1e-3);
    vec3 direct = vec3(0.0);
    for (int i = 0; i < 8; ++i) {
      if (i >= light_count) break;
      int type = int(light_params[i].x);
      vec3 L;
      float atten = light_params[i].y;
      if (type == 0) {
        L = normalize(-light_direction[i]);
      } else {
        vec3 toL = light_position[i] - v_pos;
        float dist2 = max(dot(toL, toL), 0.04);
        L = toL * inversesqrt(dist2);
        atten *= 1.0 / (12.5663706 * dist2);
        if (type == 2) {
          float c = dot(-L, normalize(light_direction[i]));
          atten *= smoothstep(light_params[i].w, light_params[i].z, c);
        }
        // An area light's panel, as a point lit to one side: its power
        // over pi, times the cosine, where a point's is over 4 pi.
        if (type == 3)
          atten *= 4.0 * max(dot(-L, normalize(light_direction[i])), 0.0);
      }
      float nol = max(dot(N, L), 0.0);
      // Local wrapped-diffuse approximation: painted weight softens the
      // terminator.
      // This is not a thickness-aware diffusion solve.
      float wrapped = max((dot(N, L) + 0.5) / 1.5, 0.0) / 1.5;
      float diffuse_nol = mix(nol, wrapped, subsurface);
      if (diffuse_nol <= 0.0) continue;
      vec3 H = normalize(V + L);
      float noh = max(dot(N, H), 0.0);
      float voh = max(dot(V, H), 0.0);
      vec3 F = f_schlick(voh, f0);
      vec3 spec = F * (d_ggx(noh, a) * v_smith(nov, nol, a));
      vec3 diff = (vec3(1.0) - F) * diffuse_albedo / PI;
      float visibility = (i == shadow_light) ? shadow_factor(v_pos, nol) : 1.0;
      vec3 layered = (diff * diffuse_nol + spec * nol) * under;
      if (sheen > 0.0) {
        float sa = max(bsdf_sheen.x * bsdf_sheen.x, 0.0049);
        layered += bsdf_sheen.yzw * (sheen * under * d_charlie(noh, sa) *
                                     v_neubelt(nov, nol) * nol);
      }
      if (coat > 0.0) {
        float ca = max(coat_rough * coat_rough, 1e-3);
        float fc = 0.04 + 0.96 * pow(1.0 - voh, 5.0);
        layered += vec3(coat * fc * d_ggx(noh, ca) * v_smith(nov, nol, ca) *
                        nol);
      }
      direct += light_color[i] * (atten * visibility) * layered;
    }
    lit += direct;
  }
  if (flash > 0.0) lit = mix(lit, vec3(0.62, 0.74, 1.0), flash);
  color = vec4(to_srgb(lit), object_alpha);
})";
    return link_program(vs.c_str(), fs.c_str(), true);
}

// Blender's viewport grid: power-of-ten levels picked per pixel from how far
// apart the lines land on screen, the finest fading out as it crowds and the
// next taking its place, so zooming never pops or turns the floor to mush.
// It fades with distance toward the horizon and at grazing angles; axes are
// drawn over it in their colours.
namespace {
// The grid's quad, shared by the grid itself and its cached copy.
std::string grid_vertex_source() {
    return std::string("#version 330 core\n") +
           R"(layout(location=0) in vec3 a_position;
out vec3 v_pos;
uniform vec3 grid_origin;
uniform float extent;
)" + kProject +
           R"(
void main() {
  // The strip is built 100 units across each way; extent scales it.
  vec3 world = a_position * (extent / 100.0) + grid_origin;
  v_pos = world;
  gl_Position = project_world(world);
}
)";
}
} // namespace

// The floor drawn from its cached image (render_scene): the same quad, so
// the depth test still hides it behind the meshes sample by sample, but each
// pixel is one fetch instead of the grid's sums.
GLuint grid_cached_program() {
    const std::string vs = grid_vertex_source();
    constexpr auto fs = R"(#version 330 core
in vec3 v_pos;
uniform sampler2D grid_cache;
out vec4 color;
void main() {
  color = texelFetch(grid_cache, ivec2(gl_FragCoord.xy), 0);
  if (color.a < 0.004) discard;
}
)";
    return link_program(vs.c_str(), fs, false);
}

GLuint grid_program(bool backdrop) {
    const std::string vs = grid_vertex_source();
    // Two builds: the axis views' backdrop writes its depth, and the floor
    // does not -- a shader that writes gl_FragDepth at all loses the early
    // depth test, so the floor ran its whole shader under every object.
    const std::string fs = std::string("#version 330 core\n#define "
                                       "GRID_BACKDROP ") +
                           (backdrop ? "1" : "0") + R"(
in vec3 v_pos;
out vec4 color;
uniform vec3 camera_pos;
uniform vec3 grid_origin;
uniform vec3 color_minor;
uniform vec3 color_major;
uniform vec3 color_axis_x;
uniform vec3 color_axis_y;
uniform vec3 color_axis_z;
uniform float extent;
uniform float fade_distance; // perspective: where the floor has faded out
uniform int plane;
// Axis views draw the grid as a backdrop (GRID_BACKDROP): at the far plane,
// so it shows only where nothing is, rather than as a floor or wall objects
// can sit behind.
// Physical pixels between the finest lines drawn before they start to fade:
// a spacing in logical pixels times the display's pixel ratio, so a 4K panel
// at 200% draws the same grid a 1080p one does rather than twice as many.
uniform float line_pixels;
// Coverage of lines `spacing` apart, about one pixel wide.
// Line widths in physical pixels, from the theme; 1 is the original look.
uniform float line_width;
uniform float axis_width;
// `fw` is fwidth(uv), taken once in main before anything is discarded.
float lines(vec2 uv, float spacing, vec2 fw) {
  vec2 coord = uv / spacing;
  // The pixel's footprint from uv, not from coord: the spacing is chosen per
  // pixel, and where it steps tenfold between neighbours the derivative of
  // coord jumped with it, which drew specks along every such boundary.
  vec2 w = max(fw / spacing, vec2(1e-8));
  vec2 d = abs(fract(coord - 0.5) - 0.5) / w;
  float core = max(line_width - 1.0, 0.0) * 0.5;
  return 1.0 - smoothstep(core, core + 1.0, min(d.x, d.y));
}
float axis_aa(float coord, float fw) {
  float core = max(axis_width - 1.0, 0.0) * 0.5;
  return 1.0 - smoothstep(core, core + 1.6, abs(coord) / max(fw, 1e-8));
}
void main() {
  float u, v, coord_a, coord_b, toward;
  vec3 axis_a, axis_b;
  vec3 to_eye = camera_pos - v_pos;
  if (plane == 1) {
    u = v_pos.x; v = v_pos.y; toward = to_eye.z;
    axis_a = color_axis_x; coord_a = v_pos.y;
    axis_b = color_axis_z; coord_b = v_pos.x;
  } else if (plane == 2) {
    u = v_pos.y; v = v_pos.z; toward = to_eye.x;
    axis_a = color_axis_z; coord_a = v_pos.z;
    axis_b = color_axis_y; coord_b = v_pos.y;
  } else {
    u = v_pos.x; v = v_pos.z; toward = to_eye.y;
    axis_a = color_axis_x; coord_a = v_pos.z;
    axis_b = color_axis_y; coord_b = v_pos.x;
  }
  vec2 uv = vec2(u, v);
  // Every derivative first, while the whole quad of pixels is still here:
  // a derivative taken after a neighbour has discarded is undefined.
  vec2 fw = fwidth(uv);
  float fw_a = fwidth(coord_a), fw_b = fwidth(coord_b);
  vec2 du = vec2(dFdx(u), dFdy(u)), dv = vec2(dFdx(v), dFdy(v));
  // Then whatever has faded out -- far off, or seen edge-on -- leaves
  // before any line is worked out; near the horizon that is most pixels.
  float dist = length(to_eye);
  float facing = abs(toward) / max(dist, 1e-20);
  float visible = (1.0 - smoothstep(0.3, 1.0,
                                    dist / max(fade_distance, 1e-4))) *
                  smoothstep(0.02, 0.14, facing);
  if (visible < 0.004) discard;
  // World units one pixel spans here, and the level whose lines would sit
  // kLinePixels apart; `blend` is how far toward the next level it is.
  // (log2 and exp2 are the GPU's own; log10 and pow are built from them.)
  float per_pixel = max(max(length(du), length(dv)), 1e-7);
  float level = log2(per_pixel * line_pixels) * 0.30102999566;
  float base = floor(level);
  float blend = level - base;
  float s0 = exp2(base * 3.32192809489);
  float fine = lines(uv, s0, fw) * (1.0 - blend);
  float mid = lines(uv, s0 * 10.0, fw);
  float coarse = lines(uv, s0 * 100.0, fw);
  float axis_a_w = axis_aa(coord_a, fw_a);
  float axis_b_w = axis_aa(coord_b, fw_b);
  // Every spacing brightens continuously as it becomes relatively coarser,
  // so a line keeps its weight across a level boundary: at blend 1 the mid
  // lines are at 0.30, exactly what they are as the next level's fine lines
  // at blend 0. The weights used to run the other way, and zooming across a
  // boundary dropped a whole set of lines from 0.48 to 0.30 and from major
  // to minor colour -- the hard darker bands across the floor.
  float alpha = fine * 0.30;
  alpha = max(alpha, mid * mix(0.48, 0.30, blend));
  alpha = max(alpha, coarse * mix(0.58, 0.48, blend));
  alpha = max(alpha, max(axis_a_w, axis_b_w) * 0.85);
  alpha *= visible;
  // Most of the floor lies between lines: those pixels leave before any
  // colour is mixed.
  if (alpha < 0.004) discard;
  vec3 rgb = mix(color_minor, color_major,
                 clamp(max(coarse, mid * (1.0 - blend)), 0.0, 1.0));
  rgb = mix(rgb, axis_a, axis_a_w);
  rgb = mix(rgb, axis_b, axis_b_w);
#if GRID_BACKDROP
  gl_FragDepth = 0.9999999;
#endif
  color = vec4(rgb, alpha);
}
)";
    return link_program(vs.c_str(), fs.c_str(), false);
}

GLuint ui_program() {
    constexpr auto vs = R"(#version 330 core
layout(location=0) in vec2 a_position;
layout(location=1) in vec2 a_uv;
layout(location=2) in vec4 a_color;
layout(location=3) in float a_mode;
layout(location=4) in vec4 a_shape;
uniform vec2 screen;
out vec2 v_uv;
out vec4 v_color;
out float v_mode;
out vec4 v_shape;
void main() {
  v_uv = a_uv;
  v_color = a_color;
  v_mode = a_mode;
  v_shape = a_shape;
  gl_Position = vec4(2.0 * a_position.x / screen.x - 1.0,
                     1.0 - 2.0 * a_position.y / screen.y, 0.0, 1.0);
}
)";
    constexpr auto fs = R"(#version 330 core
in vec2 v_uv;
in vec4 v_color;
in float v_mode;
in vec4 v_shape;
uniform sampler2D ui_atlas;
uniform sampler2D icon_atlas;
uniform sampler2D blur_map;
uniform sampler2D splash_map;
// Brush material spheres (Viewport::brush_preview_atlas), mode 10.
uniform sampler2D preview_map;
// The brush alpha's and the stencil's masks (R8), modes 11 and 12.
uniform sampler2D alpha_thumb;
uniform sampler2D stencil_thumb;
// Physical pixels: the glass samples the frame at the fragment's own pixel,
// while positions above are logical.
uniform vec2 framebuffer;
uniform float panel_dim;     // the theme's frosted-panel look
uniform float panel_opacity;
out vec4 color;
uniform sampler2D scene_map; // the frame behind the UI, mipmapped
uniform vec2 screen_size;    // logical pixels
uniform vec2 pointer;        // logical pixels, y down
// Liquid glass (GlassLook in viewport_common.hpp).
uniform vec4 glass_a; // frost, refraction, thickness, dispersion
uniform vec4 glass_b; // adapt, glint, glint size, rim
uniform vec4 glass_c; // bevel, shadow, shadow size, unused
float glass_box(vec2 p, vec2 half_size, float r) {
  vec2 q = abs(p) - half_size + vec2(r);
  return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}
vec4 liquid_glass() {
  vec2 p = v_uv;
  vec2 hs = v_shape.xy;
  float r = v_shape.z;
  float d = glass_box(p, hs, r);
  float aa = max(fwidth(d), 1e-3);
  float cover = clamp(0.5 - d / aa, 0.0, 1.0);
  // Docked panes decorate only their exposed vertical edge. Their top
  // joins the header without a rim, shadow or lens seam.
  bool right_edge = v_mode > 6.5 && v_mode < 7.5;
  bool left_edge = v_mode > 7.5;
  bool side_edge = right_edge || left_edge;
  bool raised = v_mode < 4.5;
  float side_distance = right_edge ? hs.x - p.x : p.x + hs.x;
  float optical_inside = side_edge ? max(side_distance, 0.0) : max(-d, 0.0);
  // The shadow, below and around a floating panel, or at one dock edge.
  float fall = glass_box(p - vec2(0.0, glass_c.z * 0.25), hs, r);
  float shadow = v_mode > 4.5 ? 0.0 :
      glass_c.y * exp(-max(fall, 0.0) / max(glass_c.z * 0.35, 1.0));
  if (side_edge) {
    float outside = max(-side_distance, 0.0);
    shadow = side_distance < 0.0 && abs(p.y) <= hs.y
        ? glass_c.y * exp(-outside / max(glass_c.z * 0.35, 1.0)) : 0.0;
  }
  if (cover <= 0.0)
    return vec4(0.0, 0.0, 0.0, shadow);
  vec2 n = vec2(0.0);
  if (raised) {
    // Distance-field gradients flip axes along inner corner diagonals.
    // A curved blend lets lensing and highlights turn without a seam.
    vec2 edge_distance = hs - abs(p);
    float curve = max(r, min(glass_a.z * 0.25, min(hs.x, hs.y) * 0.45));
    curve = max(curve, 1.0);
    float nearest_edge = min(edge_distance.x, edge_distance.y);
    vec2 weights = exp(-(edge_distance - vec2(nearest_edge)) / curve);
    vec2 direction = p / sqrt(p * p + vec2(curve * curve));
    vec2 field = direction * weights;
    n = field / max(length(field), 1.0);
  } else if (side_edge) {
    n = right_edge ? vec2(1.0, 0.0) : vec2(-1.0, 0.0);
  }
  // Lensing: strongest at the rim, gone `thickness` in, like a thick pane
  // with a rounded edge.
  float lens = raised || side_edge
      ? 1.0 - smoothstep(0.0, max(glass_a.z, 1.0), optical_inside) : 0.0;
  float frost = smoothstep(0.0, 3.0, glass_a.x);
  // Rough glass scatters the image instead of acting as a clear edge lens.
  // This also softens existing saved themes, not just the default theme.
  vec2 bend = -n * lens * lens * glass_a.y * (1.0 - 0.85 * frost);
  vec2 to_uv = vec2(1.0, -1.0) / screen_size;   // to framebuffer uv
  vec2 uv = gl_FragCoord.xy / max(framebuffer, vec2(1.0));
  float k = glass_a.w * (1.0 - frost);
  // Frost from the prefiltered diffuse frame the frosted panels already
  // use, made once a frame: 0 is the sharp scene, 3 or more fully that
  // blur. Four reads a pixel. A spiral of twelve taps (36 reads, for the
  // three colour channels) cost the large panels -- the outliner, the
  // status bar -- several milliseconds; reading one coarse mip level
  // instead magnified its texels into blocks.
  vec2 off_r = bend * (1.0 + k) * to_uv, off_g = bend * to_uv,
       off_b = bend * (1.0 - k) * to_uv;
  vec3 sharp = vec3(textureLod(scene_map, uv + off_r, 0.0).r,
                    textureLod(scene_map, uv + off_g, 0.0).g,
                    textureLod(scene_map, uv + off_b, 0.0).b);
  // Scattered light stays colour-aligned; dispersion belongs only to the
  // clear component, otherwise even a frosted pane has coloured edge ghosts.
  vec3 soft = texture(blur_map, uv + off_g).rgb;
  vec3 seen = mix(sharp, soft, frost);
  vec3 c = mix(seen * panel_dim, v_color.rgb,
               clamp(v_color.a * panel_opacity, 0.0, 1.0));
  // Adapt: over a bright background the glass darkens, so its text reads.
  float lum = dot(seen, vec3(0.2126, 0.7152, 0.0722));
  c *= 1.0 - glass_b.x * smoothstep(0.25, 0.75, lum);
  // The rim: a hairline, a bevel lit from above-left, and a glint facing
  // the pointer.
  // Mode 5 joins docked chrome without lens seams or edge sheen.
  if (raised || side_edge) {
    float edge = 1.0 - smoothstep(0.0, 1.5, optical_inside);
    float band = 1.0 - smoothstep(0.0, max(glass_b.z, 1.0), optical_inside);
    vec2 here = vec2(gl_FragCoord.x, framebuffer.y - gl_FragCoord.y) *
                (screen_size / max(framebuffer, vec2(1.0)));
    vec2 to_pointer = normalize(pointer - (here - p) + 1e-6);
    float glint = glass_b.y * pow(max(dot(n, to_pointer), 0.0), 6.0) * band;
    float lit = dot(n, normalize(vec2(-0.6, -0.8)));
    c += vec3(1.0) * edge * (glass_b.w + glass_c.x * max(lit, 0.0));
    c *= 1.0 - edge * glass_c.x * 0.6 * max(-lit, 0.0);
    c += vec3(1.0) * glint;
  }
  float alpha = cover + shadow * (1.0 - cover);
  return vec4(c * cover / max(alpha, 1e-4), alpha);
}
void main() {
  if (v_mode > 12.5) {
    // The brush alpha at the pointer: only where it paints, in the tint;
    // v_shape.x stretches a dark alpha to its brightest value.
    // v_shape.yz: the image's scale on each axis, in brush radii. The dab
    // reaches only its round footprint, so nothing past it is shown.
    vec2 q = (v_uv * 2.0 - 1.0) * v_shape.yz;
    if (dot(q, q) > 1.0) discard;
    float k = clamp(texture(alpha_thumb, v_uv).r * v_shape.x, 0.0, 1.0);
    color = vec4(v_color.rgb, v_color.a * k);
  } else if (v_mode > 10.5) {
    float k = v_mode > 11.5 ? texture(stencil_thumb, v_uv).r
                            : texture(alpha_thumb, v_uv).r;
    color = vec4(min(vec3(k) * v_color.rgb, vec3(1.0)), v_color.a);
  } else if (v_mode > 9.5) {
    color = texture(preview_map, v_uv) * v_color;
  } else if (v_mode > 8.5) {
    // A flat colour in a rounded box with antialiased edges
    // (ui_soft_round_rect): small marks keep smooth ends.
    float d = glass_box(v_uv, v_shape.xy, v_shape.z);
    float aa = max(fwidth(d), 1e-3);
    color = vec4(v_color.rgb, v_color.a * clamp(0.5 - d / aa, 0.0, 1.0));
  } else if (v_mode > 3.5) {
    color = liquid_glass();
  } else if (v_mode > 2.5) {
    color = texture(splash_map, v_uv) * v_color;
  } else if (v_mode > 1.5) {
    vec2 uv = gl_FragCoord.xy / max(framebuffer, vec2(1.0));
    vec3 blurred = texture(blur_map, uv).rgb;
    vec3 smoked = mix(blurred * panel_dim, v_color.rgb,
                      clamp(v_color.a * panel_opacity, 0.0, 1.0));
    color = vec4(smoked, 1.0);
  } else if (v_mode > 0.5) {
    vec4 t = texture(icon_atlas, v_uv);
    color = vec4(t.rgb * v_color.rgb, t.a * v_color.a);
  } else {
    float coverage = texture(ui_atlas, v_uv).r;
    color = vec4(v_color.rgb, v_color.a * coverage);
  }
}
)";
    const auto v = shader(GL_VERTEX_SHADER, vs);
    const auto f = shader(GL_FRAGMENT_SHADER, fs);
    const auto p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "a_position");
    glBindAttribLocation(p, 1, "a_uv");
    glBindAttribLocation(p, 2, "a_color");
    glBindAttribLocation(p, 3, "a_mode");
    glBindAttribLocation(p, 4, "a_shape");
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok{};
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok)
        throw std::runtime_error("shader link failed");
    return p;
}

// The loading screen's backdrop and card in one full-window pass: a
// backdrop (flat, or the splash blurred and dimmed, with optional glows) and
// a rounded pane drawn by its signed distance, so its edge, shadow and rim
// are exact at any size. The pane is a solid colour, frosted glass, or a mix
// (`glass`); its rim catches light from above-left and falls into shade
// below-right, which reads as a bevel. Every strength is a uniform set from
// the theme (viewport_theme.hpp), and the fragment stage can be replaced at
// run time from glass_card.frag in the theme folder. Text and bar are the
// ordinary UI batch, drawn on top.
const char *glass_card_fragment_default() {
    return R"(#version 330 core
uniform sampler2D backdrop;
uniform vec2 backdrop_size; // texels
uniform vec2 screen;        // logical pixels
uniform vec2 framebuffer;   // physical pixels
uniform vec4 card;          // x, y, w, h in logical pixels, y down
uniform float radius;
uniform float time;
uniform vec3 backdrop_colour;
uniform float backdrop_image; // 0 flat colour .. 1 the blurred splash
uniform float backdrop_blur;  // mip level
uniform float glow;
uniform vec3 card_colour;
uniform float glass;          // 0 solid card colour .. 1 frosted glass
uniform float glass_blur;     // mip level
uniform float glass_tint;     // mix toward white
uniform float refraction;     // pixels of bend at the rim
uniform float bevel;
uniform float rim;
uniform float shadow;
uniform float shadow_offset;
uniform float sheen;
out vec4 color;

float box(vec2 p, vec2 half_size, float r) {
  vec2 q = abs(p) - half_size + vec2(r);
  return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}
// The splash covering the window, as CSS's background-size: cover.
vec2 cover(vec2 p) {
  float s = max(screen.x / backdrop_size.x, screen.y / backdrop_size.y);
  return (p - 0.5 * screen) / (backdrop_size * s) + 0.5;
}
// A soft blur from a ring of mip samples.
vec3 blurred(vec2 uv, float lod, float spread) {
  vec3 sum = textureLod(backdrop, uv, lod).rgb * 2.0;
  float weight = 2.0;
  for (int i = 0; i < 12; ++i) {
    float a = float(i) * 0.5235988;
    float ring = (i % 2 == 0) ? 1.0 : 0.55;
    vec2 o = vec2(cos(a), sin(a)) * ring * spread / backdrop_size;
    sum += textureLod(backdrop, uv + o, lod).rgb;
    weight += 1.0;
  }
  return sum / weight;
}
// Two slow glows, brand red and accent blue.
vec3 glows(vec2 p) {
  vec2 a = screen * vec2(0.28 + 0.03 * sin(time * 0.31), 0.30);
  vec2 b = screen * vec2(0.74, 0.70 + 0.03 * cos(time * 0.27));
  float ra = exp(-dot(p - a, p - a) / (0.10 * screen.x * screen.x));
  float rb = exp(-dot(p - b, p - b) / (0.12 * screen.x * screen.x));
  return (vec3(0.78, 0.16, 0.14) * ra + vec3(0.30, 0.45, 0.95) * rb) * glow;
}
vec3 behind(vec2 p, float lod, float spread) {
  vec3 image = blurred(cover(p), lod, spread);
  return mix(backdrop_colour, image * 0.45, backdrop_image) + glows(p);
}

void main() {
  vec2 p = vec2(gl_FragCoord.x, framebuffer.y - gl_FragCoord.y) *
           (screen / max(framebuffer, vec2(1.0)));
  vec3 back = behind(p, backdrop_blur, 10.0);

  vec2 centre = card.xy + 0.5 * card.zw;
  vec2 half_size = 0.5 * card.zw;
  float d = box(p - centre, half_size, radius);
  float fall = box(p - centre - vec2(0.0, shadow_offset), half_size, radius);
  back *= 1.0 - shadow * exp(-max(fall, 0.0) / 28.0);

  vec2 e = vec2(1.0, 0.0);
  vec2 n = normalize(vec2(box(p - centre + e.xy, half_size, radius) -
                              box(p - centre - e.xy, half_size, radius),
                          box(p - centre + e.yx, half_size, radius) -
                              box(p - centre - e.yx, half_size, radius)) +
                     1e-6);
  float inside = max(-d, 0.0);
  float lens = 1.0 - smoothstep(0.0, 28.0, inside);
  vec2 bent = p - n * lens * lens * refraction;
  vec3 frosted = mix(behind(bent, glass_blur, 16.0), vec3(1.0), glass_tint);
  vec3 pane = mix(card_colour, frosted, glass);
  float top = clamp((p.y - card.y) / card.w, 0.0, 1.0);
  pane += vec3(1.0) * sheen * (1.0 - smoothstep(0.0, 0.55, top));
  vec2 light = normalize(vec2(-0.6, -0.8));
  float edge = 1.0 - smoothstep(0.0, 2.2, inside);
  float facing = dot(n, light);
  pane += vec3(1.0) * edge * (rim + bevel * max(facing, 0.0));
  pane *= 1.0 - edge * bevel * 0.7 * max(-facing, 0.0);

  float coverage = clamp(0.5 - d, 0.0, 1.0);
  color = vec4(mix(back, pane, coverage), 1.0);
}
)";
}

GLuint glass_card_program(const char *fragment) {
    constexpr auto vs = R"(#version 330 core
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
    return link_program(vs, fragment, true);
}

GLuint blur_program() {
    constexpr auto vs = R"(#version 330 core
out vec2 v_uv;
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  v_uv = p;
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
    constexpr auto fs = R"(#version 330 core
in vec2 v_uv;
uniform sampler2D src;
uniform vec2 texel;
uniform float offset;
uniform int box; // 1: the 4x4 average of a full-size frame, a quarter size
uniform vec2 axis;
out vec4 color;
void main() {
  if (box == 1) {
    // Four bilinear taps, each the mean of a 2x2 block, cover the 4x4 block
    // under this quarter-size pixel exactly.
    vec3 c = texture(src, v_uv + texel * vec2(-1.0, -1.0)).rgb;
    c += texture(src, v_uv + texel * vec2(1.0, -1.0)).rgb;
    c += texture(src, v_uv + texel * vec2(-1.0, 1.0)).rgb;
    c += texture(src, v_uv + texel * vec2(1.0, 1.0)).rgb;
    color = vec4(c * 0.25, 1.0);
    return;
  }
  // Separable diffusion: bilinear pairs provide a nine-tap Gaussian with
  // five reads. Two axes spread fine detail without diagonal image ghosts.
  vec2 o = texel * offset * axis;
  vec3 c = texture(src, v_uv).rgb * 0.2270270270;
  c += texture(src, v_uv + o * 1.3846153846).rgb * 0.3162162162;
  c += texture(src, v_uv - o * 1.3846153846).rgb * 0.3162162162;
  c += texture(src, v_uv + o * 3.2307692308).rgb * 0.0702702703;
  c += texture(src, v_uv - o * 3.2307692308).rgb * 0.0702702703;
  color = vec4(c, 1.0);
}
)";
    const auto v = shader(GL_VERTEX_SHADER, vs);
    const auto f = shader(GL_FRAGMENT_SHADER, fs);
    const auto p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok{};
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok)
        throw std::runtime_error("shader link failed");
    return p;
}

// Like make_color_target, plus a depth buffer. The mask pass needs real depth:
// without it a selected object hidden behind another would still be outlined.
void make_mask_target(GLuint &fbo, GLuint &tex, GLuint &depth, int w, int h) {
    if (tex != 0)
        glDeleteTextures(1, &tex);
    if (depth != 0)
        glDeleteRenderbuffers(1, &depth);
    if (fbo != 0)
        glDeleteFramebuffers(1, &fbo);
    tex = 0;
    fbo = 0;
    depth = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);
    // Linear, because the composite samples this at full resolution while it
    // is stored at half: nearest would step the outline along pixel stairs.
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenRenderbuffers(1, &depth);
    glBindRenderbuffer(GL_RENDERBUFFER, depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           tex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                              GL_RENDERBUFFER, depth);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        throw std::runtime_error("selection outline framebuffer incomplete");
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void make_color_target(GLuint &fbo, GLuint &tex, int w, int h) {
    if (tex != 0)
        glDeleteTextures(1, &tex);
    if (fbo != 0)
        glDeleteFramebuffers(1, &fbo);
    tex = 0;
    fbo = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           tex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        throw std::runtime_error("glass framebuffer incomplete");
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}
GLuint upload_font_atlas() {
    GLuint id{};
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, kFontAtlasW, kFontAtlasH, 0, GL_RED,
                 GL_UNSIGNED_BYTE, kFontAtlas);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return id;
}
GLuint upload_icon_atlas() {
    GLuint id{};
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kIconAtlasW, kIconAtlasH, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, icon_atlas_pixels());
    // Icons are rasterized at 96 px so they stay sharp on a scaled display,
    // and drawn smaller than that at 1x: mipmaps keep the reduction clean.
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                    GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return id;
}

// Unlit world-space lines for transform gizmos and bounding boxes. Alpha lets
// the guide fade behind geometry without a second depth pass.
// The atlas view. One attribute pair -- a UV and a key -- covers both passes:
// for the fill the key is the island, for the borders it is what kind of
// border it is. Zoom and pan are uniforms, so neither rebuilds anything.
// Keep gl_PointCoord out of triangle programs: some desktop drivers lose
// triangle varyings when a shared fragment program also reads point sprites.
GLuint uv_atlas_program(bool points) {
    constexpr auto vs = R"(#version 330 core
layout(location=0) in vec2 a_uv;
layout(location=1) in float a_key;
layout(location=2) in vec3 a_data;
uniform float point_size;
uniform vec2 screen;
uniform vec2 panel_origin;
uniform float panel_side;
uniform vec2 view_centre;
uniform float view_zoom;
out AtlasData { float key; vec2 metric; float spacing; } atlas;
void main() {
  atlas.key = a_key;
  atlas.metric = a_data.xy;
  atlas.spacing = a_data.z * view_zoom * panel_side;
  gl_PointSize = point_size;
  // UV to panel: the view centre sits in the middle of the panel, and v runs
  // up in UV where the panel's y runs down.
  vec2 view = (a_uv - view_centre) * view_zoom + vec2(0.5);
  vec2 pixel = panel_origin + vec2(view.x, 1.0 - view.y) * panel_side;
  gl_Position = vec4(2.0 * pixel.x / screen.x - 1.0, 1.0 - 2.0 * pixel.y
      / screen.y, 0.0, 1.0);
}
)";
    // The island palette is the one the 3D overlay uses (uv_island_color), so
    // a colour means the same island on the model and in the atlas.
    const std::string fs = std::string("#version 330 core\n") +
                           (points ? "#define UV_POINTS\n" : "") + R"(
in AtlasData { float key; vec2 metric; float spacing; } atlas;
uniform int draw_mode; // fill, wire, black dots, selected dots
uniform int diagnostic_mode;
uniform float density_reference;
uniform int selected;   // island drawn as selected, or -1
uniform float alpha;
uniform vec4 island_look; // hue start, hue span (degrees), saturation, value
uniform vec2 fill_look;   // picked brighten, picked fill boost
uniform float shade_step; // second and third islands darker by this
out vec4 color;
// uv_island_hue (dcc/uv_overlay_style.hpp): the theme's hues spread over the
// circle less the band around the seam colour (9 degrees, 50 either side).
float island_hue(float degrees) {
  float along = mod(degrees - 59.0, 360.0);
  return mod(59.0 + along * (260.0 / 360.0), 360.0) / 360.0;
}
// uv_density_tint (dcc/texture_paint.hpp): white at the reference, blue
// below and red above, saturating two octaves off.
vec3 density_tint(float density) {
  if (density <= 0.0 || density_reference <= 0.0) return vec3(1.0);
  float t = clamp(log2(density / density_reference) / 2.0, -1.0, 1.0);
  return mix(vec3(1.0), t < 0.0 ? vec3(0.45, 0.62, 1.0)
                                : vec3(1.0, 0.5, 0.42), abs(t));
}
vec3 island_tint(float id) {
  if (diagnostic_mode == 1) return density_tint(atlas.metric.x);
  float h = island_hue(island_look.x +
                       island_look.y * fract(id * 0.61803398875));
  float s = island_look.z;
  float v = island_look.w - shade_step * mod(id, 3.0);
  if (diagnostic_mode == 2)
    v = clamp(1.0 - 0.205 * log2(max(atlas.metric.y, 1.0)), 0.18, 1.0);
  float x = v * s * (1.0 - abs(mod(h * 6.0, 2.0) - 1.0));
  float m = v * (1.0 - s);
  int sector = int(h * 6.0) % 6;
  if (sector == 0) return vec3(v, x + m, m);
  if (sector == 1) return vec3(x + m, v, m);
  if (sector == 2) return vec3(m, v, x + m);
  if (sector == 3) return vec3(m, x + m, v);
  if (sector == 4) return vec3(x + m, m, v);
  return vec3(v, m, x + m);
}
void main() {
  bool picked = atlas.key < 0.0;
  float island = picked ? -atlas.key - 1.0 : atlas.key;
  if (draw_mode > 0) {
    float opacity = smoothstep(1.0, 3.0, atlas.spacing);
    if (draw_mode >= 2) {
#ifdef UV_POINTS
      vec2 d = gl_PointCoord - vec2(0.5);
      if (dot(d,d) > 0.25) discard;
#endif
      if (atlas.spacing < 5.0 ||
          ((draw_mode == 3) != picked)) discard;
      opacity = 1.0;
    }
    color = vec4(picked ? vec3(0.15,0.85,1.0) : vec3(0.0), opacity);
    return;
  }
  vec3 tint = island_tint(island);
  if (diagnostic_mode != 0 && (atlas.metric.x <= 0.0 || atlas.metric.y <= 0.0))
    tint = vec3(1.0,0.05,0.65);
  // The selected island reads as picked up: brighter, and opaque enough to
  // separate it from the rest at any zoom.
  vec3 shown = picked && diagnostic_mode == 0
      ? mix(tint, vec3(1.0), fill_look.x) : tint;
  color = vec4(shown, diagnostic_mode == 0
      ? (picked ? min(alpha * fill_look.y, 1.0) : alpha) : 1.0);
}
)";
    return link_program(vs, fs.c_str(), false);
}

// The atlas's lines -- borders, the unit square, the handles -- as
// anti-aliased quads of any width. Each instance is one segment, read from
// the same {u, v, key} pairs the lines were built as; the six vertices of
// its quad come from gl_VertexID.
GLuint uv_atlas_line_program() {
    constexpr auto vs = R"(#version 330 core
layout(location=0) in vec2 a_from;
layout(location=1) in float a_key;
layout(location=2) in vec2 a_to;
uniform vec2 screen;
uniform vec2 panel_origin;
uniform float panel_side;
uniform vec2 view_centre;
uniform float view_zoom;
uniform float width; // pixels
uniform float soft;  // pixels of fade at each edge
out float v_key;
out float v_across;
vec2 to_pixel(vec2 uv) {
  vec2 view = (uv - view_centre) * view_zoom + vec2(0.5);
  return panel_origin + vec2(view.x, 1.0 - view.y) * panel_side;
}
void main() {
  v_key = a_key;
  vec2 p0 = to_pixel(a_from), p1 = to_pixel(a_to);
  vec2 d = p1 - p0;
  float len = length(d);
  vec2 along = len > 1e-4 ? d / len : vec2(1.0, 0.0);
  vec2 normal = vec2(-along.y, along.x);
  float half_w = 0.5 * width + soft;
  // Corners: t along the segment, s across it.
  int c = gl_VertexID;
  float t = (c == 1 || c == 2 || c == 4) ? 1.0 : 0.0;
  float s = (c == 2 || c == 4 || c == 5) ? 1.0 : -1.0;
  vec2 pixel = mix(p0, p1, t) + along * (t * 2.0 - 1.0) * half_w * 0.5
      + normal * s * half_w;
  v_across = s * half_w;
  gl_Position = vec4(2.0 * pixel.x / screen.x - 1.0, 1.0 - 2.0 * pixel.y
      / screen.y, 0.0, 1.0);
}
)";
    constexpr auto fs = R"(#version 330 core
in float v_key;
in float v_across;
uniform int mode;   // 1 borders, 2 a tint with the key as opacity
uniform vec3 tint;
uniform vec3 cut_colour, boundary_colour, seam_colour;
uniform vec3 line_opacity; // cut, boundary, marked seam
uniform float width;
uniform float soft;
out vec4 color;
void main() {
  float d = abs(v_across);
  float core = 0.5 * width;
  float cover = soft > 0.001 ? clamp((core + 0.5 * soft - d) / soft, 0.0, 1.0)
                             : step(d, core);
  // A hairline thinner than a pixel fades rather than shimmering.
  cover *= min(width + soft, 1.0);
  if (mode == 1) {
    // 0 an open mesh boundary, 1 a seam the unwrap cut, 2 a seam marked by
    // hand: the user's own, so the one that takes a colour by default.
    vec3 c = v_key >= 3.0 ? vec3(0.15,0.85,1.0)
           : v_key >= 1.5 ? seam_colour
           : v_key >= 0.5 ? cut_colour : boundary_colour;
    float a = v_key >= 3.0 ? 1.0
            : v_key >= 1.5 ? line_opacity.z
            : v_key >= 0.5 ? line_opacity.x : line_opacity.y;
    color = vec4(c, a * cover);
  } else {
    color = vec4(tint, v_key * cover);
  }
}
)";
    return link_program(vs, fs, false);
}

namespace {
GLuint overlay_link(const std::string &vs, bool points, bool uv_attributes);
} // namespace

GLuint overlay_program(bool points) {
    const std::string vs = std::string("#version 330 core\n") +
                           R"(layout(location=0) in vec3 a_position;
layout(location=1) in vec4 a_color;
layout(location=2) in vec2 a_uv;
out vec4 v_color;
out vec2 v_uv;
uniform float uv_point_size;
)" + kProject + R"(
void main() {
  v_color = a_color;
  v_uv = a_uv;
  gl_PointSize = uv_point_size;
  gl_Position = project_world(a_position);
}
)";
    return overlay_link(vs, points, false);
}

// The UV overlay's cached parts (UvOverlayVertex), stored in world space
// once and fitted to the camera here: nudged toward the eye against
// z-fighting, borders widened to a fixed number of pixels and turned to
// face the view, and the wire and corner dots faded by how many pixels a
// triangle's shortest edge covers. Orbiting then needs no rebuild.
GLuint uv_overlay_program(bool points) {
    const std::string vs = std::string("#version 330 core\n") +
                           R"(layout(location=0) in vec3 a_position;
layout(location=1) in vec4 a_color;
layout(location=2) in vec2 a_uv;
// A border's other end, or a fill's first corner (what its spacing is
// measured at).
layout(location=3) in vec3 a_other;
// A border corner's signed half width in pixels; 0 for fills and dots.
layout(location=4) in float a_side;
out vec4 v_color;
out vec2 v_uv;
uniform float uv_point_size;
uniform int uv_pass;
// World units per pixel: per unit of depth in perspective, or fixed when
// orthographic (then > 0).
uniform float uv_wpp_persp;
uniform float uv_wpp_ortho;
)" + kProject + R"(
vec3 lift(vec3 p) {
  vec3 to_eye = camera_pos - p;
  return length(to_eye) > 1e-6 ? p + to_eye * 0.0025 : p;
}
float wpp(vec3 p) {
  if (uv_wpp_ortho > 0.0) return uv_wpp_ortho;
  vec3 f = normalize(camera_target - camera_pos);
  return max(dot(p - camera_pos, f), 1e-3) * uv_wpp_persp;
}
void main() {
  vec3 p = lift(a_position);
  v_color = a_color;
  v_uv = a_uv;
  gl_PointSize = uv_point_size;
  if (a_side != 0.0) {
    vec3 along = lift(a_other) - p;
    vec3 side = cross(along, camera_pos - p);
    if (length(side) <= 1e-9) side = cross(along, vec3(0.0, 1.0, 0.0));
    if (length(side) <= 1e-9) side = cross(along, vec3(1.0, 0.0, 0.0));
    if (length(side) > 1e-9) p += normalize(side) * a_side * wpp(p);
  } else if (uv_pass == 1 || uv_pass == 2) {
    float spacing = abs(a_color.a) / max(wpp(a_other), 1e-10);
    v_color.a = (a_color.a < 0.0 ? -1.0 : 1.0) * max(spacing, 0.001);
  } else if (uv_pass == 3) {
    v_color.a = a_color.a < 0.0 ? -1.0 : 1.0;
    if (abs(a_color.a) / max(wpp(a_other), 1e-10) < 5.0) {
      gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
      return;
    }
  }
  gl_Position = project_world(p);
}
)";
    return overlay_link(vs, points, true);
}

namespace {
GLuint overlay_link(const std::string &vs, bool points, bool uv_attributes) {
    const std::string fs = std::string("#version 330 core\n") +
                           (points ? "#define UV_POINTS\n" : "") + R"(
in vec4 v_color;
in vec2 v_uv;
out vec4 color;
uniform int uv_pass; // ordinary, UV fill, UV wire, UV dots
uniform float uv_fill_alpha;
// Texel Density: checker squares per UV unit over the fill, or 0 for none.
uniform float uv_checker;
void main() {
  if (uv_pass == 0) { color = v_color; return; }
  if (uv_pass == 1) {
    if (dot(v_color.rgb,vec3(1.0)) == 0.0) discard;
    vec3 fill = v_color.rgb;
    if (uv_checker > 0.0) {
      // Box-filtered like the Shift+T checker: squares finer than a pixel
      // fade to the mid shade instead of aliasing into false moire.
      vec2 p = v_uv * uv_checker;
      vec2 w = max(fwidth(p), vec2(1e-5));
      vec2 i = 2.0 * (abs(fract((p - 0.5 * w) * 0.5) - 0.5) -
                      abs(fract((p + 0.5 * w) * 0.5) - 0.5)) / w;
      fill *= mix(0.35, 0.85, 0.5 - 0.5 * i.x * i.y);
    }
    color = vec4(fill, uv_fill_alpha); return;
  }
#ifdef UV_POINTS
  vec2 d = gl_PointCoord - vec2(0.5);
  if (dot(d,d) > 0.25) discard;
#endif
  bool selected = v_color.a < 0.0;
  float opacity = uv_pass == 3 ? 1.0
      : smoothstep(1.0,3.0,abs(v_color.a));
  color = vec4(selected ? vec3(0.15,0.85,1.0) : vec3(0.0), opacity);
}
)";
    const GLuint program = glCreateProgram();
    const GLuint v = shader(GL_VERTEX_SHADER, vs.c_str());
    const GLuint f = shader(GL_FRAGMENT_SHADER, fs.c_str());
    glAttachShader(program, v);
    glAttachShader(program, f);
    glBindAttribLocation(program, 0, "a_position");
    glBindAttribLocation(program, 1, "a_color");
    glBindAttribLocation(program, 2, "a_uv");
    if (uv_attributes) {
        glBindAttribLocation(program, 3, "a_other");
        glBindAttribLocation(program, 4, "a_side");
    }
    glLinkProgram(program);
    GLint ok = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (ok != GL_TRUE) {
        char log[1024]{};
        glGetProgramInfoLog(program, sizeof log - 1, nullptr, log);
        throw std::runtime_error(std::string("overlay link failed: ") + log);
    }
    glDeleteShader(v);
    glDeleteShader(f);
    return program;
}
} // namespace

GLuint upload_texture(const dcc::PreviewTexture &tex) {
    GLuint id{};
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    // The driver reads width x height texels from the pointer, whatever the
    // vector holds; a short one is a read past its end inside the driver.
    static const std::array<std::uint8_t, 4> kGrey{128, 128, 128, 255};
    const bool whole =
        tex.width > 0 && tex.height > 0 &&
        tex.rgba.size() >= std::size_t{tex.width} * tex.height * 4;
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8,
                 whole ? static_cast<GLsizei>(tex.width) : 1,
                 whole ? static_cast<GLsizei>(tex.height) : 1, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, whole ? tex.rgba.data() : kGrey.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                    GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glGenerateMipmap(GL_TEXTURE_2D);
    return id;
}

Environment build_environment() {
    Environment env;
    upload_environment(env, dcc::build_procedural_env(kEnvWidth, kEnvHeight));
    const auto lut = dcc::build_brdf_lut(kBrdfLutSize, kBrdfLutSamples);
    glGenTextures(1, &env.brdf_lut);
    glBindTexture(GL_TEXTURE_2D, env.brdf_lut);
    glTexImage2D(
        GL_TEXTURE_2D, 0, GL_RG16F, static_cast<GLsizei>(kBrdfLutSize),
        static_cast<GLsizei>(kBrdfLutSize), 0, GL_RG, GL_FLOAT, lut.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    // The table is a function of N.V and roughness; edges must not wrap.
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return env;
}

// Replaces env's prefiltered chain and diffuse probe with `base`, an equirect
// of environment_size() texels (empty means black).
void upload_environment(Environment &env, std::vector<float> base) {
    base.resize(static_cast<std::size_t>(kEnvWidth) * kEnvHeight * 3, 0.F);
    env.probe = dcc::sh9_project_equirect(base.data(), kEnvWidth, kEnvHeight);
    if (env.map != 0)
        glDeleteTextures(1, &env.map);
    glGenTextures(1, &env.map);
    glBindTexture(GL_TEXTURE_2D, env.map);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (std::uint32_t level = 0; level < kEnvMips; ++level) {
        const std::uint32_t w = std::max(kEnvWidth >> level, 1U);
        const std::uint32_t h = std::max(kEnvHeight >> level, 1U);
        // Level 0 is the mirror level, so it is the environment itself.
        const std::vector<float> pixels =
            level == 0 ? base
                       : dcc::prefilter_env_level(
                             base.data(), kEnvWidth, kEnvHeight, w, h,
                             dcc::prefilter_roughness(level, kEnvMips));
        glTexImage2D(GL_TEXTURE_2D, static_cast<GLint>(level), GL_RGB16F,
                     static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0,
                     GL_RGB, GL_FLOAT, pixels.data());
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL,
                    static_cast<GLint>(kEnvMips - 1));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                    GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    // Longitude wraps, latitude does not: REPEAT on S is what removes the
    // seam.
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    env.mip_count = static_cast<int>(kEnvMips);
}

std::array<std::uint32_t, 2> environment_size() {
    return {kEnvWidth, kEnvHeight};
}

// Depth-only pass from the strongest directional light.
GLuint shadow_program() {
    constexpr auto vs = R"(#version 330 core
layout(location=0) in vec3 a_position;
uniform mat4 model;
uniform mat4 light_matrix;
void main() { gl_Position = light_matrix * model * vec4(a_position, 1.0); }
)";
    constexpr auto fs = R"(#version 330 core
void main() {}
)";
    return link_program(vs, fs, true);
}
void make_shadow_target(GLuint &fbo, GLuint &tex, int size) {
    if (tex != 0)
        glDeleteTextures(1, &tex);
    if (fbo != 0)
        glDeleteFramebuffers(1, &fbo);
    tex = 0;
    fbo = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, size, size, 0,
                 GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
    // The comparison happens in the shader, so the texture must not be
    // filtered or compared by the sampler; the PCF kernel takes its own taps.
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
    // Outside the fitted frustum nothing is occluded, so the border is far.
    const float border[4]{1.F, 1.F, 1.F, 1.F};
    glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, border);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D,
                           tex, 0);
    glDrawBuffer(GL_NONE);
    glReadBuffer(GL_NONE);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        throw std::runtime_error("shadow framebuffer incomplete");
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

// Positive linear view-space depth of the front surface, the value
// formwright_visible_surface expects, cleared to dcc::kPaintClearDepth.
// The selection outline, in two passes. Pass one fills a mask: every visible
// draw writes depth so the selected object is occluded exactly as it is on
// screen, but only a selected draw writes 1 into red. Pass two is a
// screen-space edge find over that mask.
//
// A scaled-hull outline -- the other usual approach -- was rejected: pushing
// vertices along their normals makes the band's width depend on the object's
// shape, it breaks on anything concave, and it cannot draw the internal
// silhouette a torus seen face-on has. Blender's is a mask edge, and so is
// this.
GLuint outline_mask_program() {
    const std::string vs = std::string("#version 330 core\n") +
                           R"(layout(location=0) in vec3 a_position;
uniform mat4 model;
)" + kProject + R"(
void main() { gl_Position = project_world((model * vec4(a_position,
    1.0)).xyz); }
)";
    constexpr auto fs = R"(#version 330 core
uniform float selected;
out vec4 color;
void main() { color = vec4(selected, 0.0, 0.0, 1.0); }
)";
    return link_program(vs.c_str(), fs, true);
}

GLuint outline_program() {
    constexpr auto vs = R"(#version 330 core
out vec2 v_uv;
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  v_uv = p;
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
    // A separable distance transform, so the band can be anti-aliased. The
    // max-dilation this replaces gave a square kernel with a hard edge, which
    // stair-stepped on every diagonal and crawled as the object moved.
    //
    // Pass one, along x: how far, in texels, the nearest mask texel in this
    // row is, up to kMax (stored as a fraction of kMax + 1, so an 8-bit
    // target holds it exactly; 1 means none). Pass two, along y: the least
    // dx^2 + dy^2 over the column, which is the exact Euclidean distance to
    // the nearest mask texel within reach. The band covers what lies within
    // `width` of the mask's edge, and its outer side fades over one pixel.
    //
    // `axis` is (1,0) then (0,1). The second pass also reads the undilated
    // mask at the centre, because the outline goes outside the object: a texel
    // that is itself inside the mask is the object, not its edge.
    constexpr auto fs = R"(#version 330 core
in vec2 v_uv;
uniform sampler2D src;
uniform sampler2D mask;
uniform vec2 texel;
uniform vec2 axis;
uniform vec3 tint;
uniform float width;
uniform float opacity;
uniform int final_pass;
uniform int mask_in_alpha; // the mask is the frame's alpha, not red
out vec4 color;
float mask_of(vec4 t) { return mask_in_alpha == 1 ? t.a : t.r; }
void main() {
  // `src` is whichever texture this pass reads -- the raw mask on the
  // horizontal pass, the row distances on the vertical one. It is bound
  // per pass rather than chosen in the shader, because GLSL will not let a
  // sampler be the operand of ?: at all.
  const int kMax = 8;
  const float kScale = float(kMax + 1);
  int reach = min(kMax, int(ceil(width + 1.5)));
  if (final_pass == 0) {
    float nearest = kScale;
    for (int i = -kMax; i <= kMax; ++i) {
      if (abs(i) > reach) continue;
      if (mask_of(texture(src, v_uv + axis * float(i) * texel)) > 0.5)
        nearest = min(nearest, float(abs(i)));
    }
    color = vec4(nearest / kScale, 0.0, 0.0, 1.0);
    return;
  }
  if (mask_of(texture(mask, v_uv)) > 0.5) discard;
  float best = 1e9;
  for (int j = -kMax; j <= kMax; ++j) {
    if (abs(j) > reach) continue;
    float dx = floor(texture(src, v_uv + axis * float(j) * texel).r * kScale
                     + 0.5);
    if (dx >= kScale) continue;
    best = min(best, dx * dx + float(j * j));
  }
  // From the mask texel's centre to its edge is half a texel.
  float edge = sqrt(best) - 0.5;
  float alpha = clamp(width + 0.5 - edge, 0.0, 1.0) * opacity;
  if (alpha <= 0.0) discard;
  color = vec4(tint, alpha);
}
)";
    return link_program(vs, fs, true);
}

// The view stencil laid on the mesh it will paint: the object drawn again
// over itself, each fragment showing the stencil's mask where the brush would
// read it -- the same screen mapping as the dab shader (regular Paint) or the
// voxel brushes (sculpt_stencil_weight) -- so what shows on the surface is
// what a stroke there would take.
GLuint stencil_overlay_program() {
    const std::string vs = std::string("#version 330 core\n") +
                           R"(layout(location=0) in vec3 a_position;
uniform mat4 model;
out vec4 v_clip;
)" + kProject + R"(
void main() {
  gl_Position = project_world((model * vec4(a_position, 1.0)).xyz);
  v_clip = gl_Position;
}
)";
    constexpr auto fs = R"(#version 330 core
in vec4 v_clip;
uniform sampler2D stencil_mask; // R8: the mask as the brush reads it
uniform vec2 region_size;
uniform vec4 stencil_frame;     // centre (0..1, y up), cos, sin
uniform vec2 stencil_size;
uniform int voxel_mapping;
uniform float opacity;
uniform float gain; // shows a dark mask stretched to its brightest value
uniform vec3 tint;
out vec4 color;
void main() {
  vec2 ndc = v_clip.xy / v_clip.w;
  vec2 uv;
  float c = stencil_frame.z, s = stencil_frame.w;
  if (voxel_mapping == 1) {
    vec2 d = (ndc * 0.5 + 0.5) - stencil_frame.xy;
    uv = vec2(0.5) + vec2(d.x * c + d.y * s, -d.x * s + d.y * c) / stencil_size;
  } else {
    vec2 d = (ndc * 0.5 + 0.5) * region_size - stencil_frame.xy * region_size;
    vec2 q = vec2(d.x * c + d.y * s, -d.x * s + d.y * c);
    uv = vec2(0.5) + q / (stencil_size * region_size);
  }
  if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
    discard;
  float k = clamp(texture(stencil_mask, uv).r * gain, 0.0, 1.0);
  // Where it paints in the tint, where it does not darkened, so the frame
  // reads on the surface too.
  color = vec4(mix(vec3(0.0), tint, k), opacity * mix(0.45, 1.0, k));
}
)";
    return link_program(vs.c_str(), fs, true);
}

GLuint paint_depth_program() {
    const std::string vs = std::string("#version 330 core\n") +
                           R"(layout(location=0) in vec3 a_position;
uniform mat4 model;
out vec3 v_world;
)" + kProject + R"(
void main() {
  vec3 world = (model * vec4(a_position, 1.0)).xyz;
  v_world = world;
  gl_Position = project_world(world);
}
)";
    constexpr auto fs = R"(#version 330 core
in vec3 v_world;
uniform vec4 view_depth_plane;
out vec4 color;
void main() { color = vec4(dot(view_depth_plane, vec4(v_world, 1.0)), 0.0,
    0.0, 1.0); }
)";
    return link_program(vs.c_str(), fs, true);
}

// Seeds one paint target from the draw's authored content, so entering paint
// mode never wipes a material.
GLuint channel_seed_program() {
    constexpr auto vs = R"(#version 330 core
out vec2 v_uv;
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  v_uv = p;
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
    constexpr auto fs = R"(#version 330 core
in vec2 v_uv;
uniform sampler2D source;
uniform vec4 constant_value;
uniform int has_source;
// Repeats of the source across the target; 0 (unset) means once.
uniform float uv_scale;
// Fill layers are opaque whatever alpha their graph carries.
uniform bool opaque;
out vec4 color;
void main() {
  float k = uv_scale > 0.0 ? uv_scale : 1.0;
  color = has_source == 1 ? texture(source, v_uv * k) : constant_value;
  if (opaque) color.a = 1.0;
}
)";
    return link_program(vs, fs, false);
}

// A fill laid tri-planar (dcc::FillProjection::triplanar). Rasterised in UV
// space like the dab pass, so each texel is one fragment at its own object
// position and normal: it reads the tile along the object's three axes and
// blends them by the normal (dcc::triplanar_weights, triplanar_coords). A
// normal output is bent in object space (dcc::triplanar_normal) and taken
// into the texel's tangent frame through the inverse of the mesh shader's
// cotangent frame -- whose derivatives, in UV space, are the tangent and
// bitangent themselves. Where that frame is degenerate (the seam skirt runs
// along one edge) the normal is left flat.
GLuint triplanar_fill_program() {
    constexpr auto vs = R"(#version 330 core
layout(location=0) in vec3 a_position;
layout(location=1) in vec3 a_normal;
layout(location=2) in vec2 a_uv;
out vec3 v_position;
out vec3 v_normal;
out vec2 v_uv;
void main() {
  v_position = a_position;
  v_normal = a_normal;
  v_uv = a_uv;
  gl_Position = vec4(a_uv * 2.0 - 1.0, 0.0, 1.0);
}
)";
    const std::string fs = std::string(R"(#version 330 core
in vec3 v_position;
in vec3 v_normal;
in vec2 v_uv;
uniform sampler2D source;
// The object's bounding box corner and longest side, and the repeats across
// that side.
uniform vec3 box_origin;
uniform float box_extent;
uniform float repeats;
uniform float sharpness;
uniform bool is_normal;
out vec4 color;
)") + kCotangentFrame + R"(
void main() {
  vec3 n = dot(v_normal, v_normal) > 1e-12 ? normalize(v_normal)
                                          : vec3(0.0, 0.0, 1.0);
  vec3 w = pow(abs(n), vec3(sharpness));
  float sum = w.x + w.y + w.z;
  w = sum > 0.0 ? w / sum : vec3(1.0 / 3.0);
  vec3 q = (v_position - box_origin) *
      (repeats / (box_extent > 0.0 ? box_extent : 1.0));
  vec4 sx = texture(source, q.zy);
  vec4 sy = texture(source, q.xz);
  vec4 sz = texture(source, q.xy);
  if (!is_normal) {
    color = vec4((sx * w.x + sy * w.y + sz * w.z).rgb, 1.0);
    return;
  }
  vec3 tx = sx.xyz * 2.0 - 1.0, ty = sy.xyz * 2.0 - 1.0,
       tz = sz.xyz * 2.0 - 1.0;
  // Each plane's slope along its own u and v axes: X reads (z, y), Y (x, z),
  // Z (x, y).
  vec3 bent = normalize(n + w.x * vec3(0.0, tx.y, tx.x)
                          + w.y * vec3(ty.x, 0.0, ty.y)
                          + w.z * vec3(tz.x, tz.y, 0.0));
  mat3 tbn = cotangent_frame(n, dFdx(v_position), dFdy(v_position),
                             dFdx(v_uv), dFdy(v_uv));
  vec3 tangent = vec3(0.0, 0.0, 1.0);
  if (abs(determinant(tbn)) > 1e-6 && tbn != mat3(1.0))
    tangent = normalize(inverse(tbn) * bent);
  color = vec4(tangent * 0.5 + 0.5, 1.0);
}
)";
    return link_program(vs, fs.c_str(), true);
}

// The dab pass, following the Impasto design: rasterise in UV space so every
// covered fragment is one texel, and let each fragment project its own world
// position for the screen-space brush test. No ray casting, no picking buffer.
//
// One pass stamps a whole batch of dabs. Drawing the mesh once per dab made a
// brisk drag rasterise the object's entire UV space tens of times a frame, and
// on a million-triangle object that is the whole cost of painting. Sequential
// premultiplied "over" of dabs sharing one colour is exactly one "over" whose
// alpha is 1 - prod(1 - a_i), so the batch is not an approximation: it lands
// the same pixels the old loop did. dcc::batch_coverage is its CPU twin.
//
// `coverage_only` compiles the same predicate into a single R8 output: that is
// how the undo path learns which tiles a batch reaches, instead of projecting
// every triangle on the CPU. Sharing the source is what makes the two agree.
GLuint paint_dab_program(bool coverage_only) {
    // project_world is affine in the world position and gl_Position.w is 1 in
    // UV space, so interpolating the clip position across a triangle is
    // exactly what evaluating it per fragment produced. Doing it here instead
    // costs one camera basis per vertex rather than one per texel of the
    // atlas, which on a dense mesh is the difference between hundreds of
    // thousands and millions.
    const std::string images = "const int kMaxMirrorImages = " +
                               std::to_string(dcc::kMaxMirrorImages) + ";\n";
    const std::string vs = std::string("#version 330 core\n") + images +
                           kProject +
                           R"(layout(location=0) in vec3 a_position;
layout(location=2) in vec2 a_uv;
uniform mat4 model;
uniform vec4 view_depth_plane;
// Paint symmetry (dcc::mirror_images): the object-space scale taking this
// point to each of its mirror images, the identity first.
uniform vec3 mirror_scale[kMaxMirrorImages];
uniform int mirror_count;
// Per image: clip x, y and w, with the view depth where clip z would be.
// Nothing reads clip z, and packing the depth there keeps eight images
// inside GL 3.3's varying budget.
out vec4 v_image[kMaxMirrorImages];
void main() {
  for (int k = 0; k < kMaxMirrorImages; ++k) {
    if (k >= mirror_count) {
      v_image[k] = vec4(0.0, 0.0, 0.0, -1.0);
      continue;
    }
    vec3 world = (model * vec4(a_position * mirror_scale[k], 1.0)).xyz;
    vec4 clip = project_world(world);
    v_image[k] = vec4(clip.xy, dot(view_depth_plane, vec4(world, 1.0)),
                      clip.w);
  }
  gl_Position = vec4(a_uv * 2.0 - 1.0, 0.0, 1.0);
}
)";
    const std::string fs =
        std::string("#version 330 core\n") +
        (coverage_only ? "#define FORMWRIGHT_COVERAGE_ONLY 1\n" : "") +
        "const int kMaxDabs = " + std::to_string(dcc::kMaxDabsPerBatch) +
        ";\n" + images + std::string(dcc::visibility_glsl_source()) +
        std::string(dcc::brush_image_glsl()) +
        std::string(dcc::jitter_color_glsl()) + R"(
in vec4 v_image[kMaxMirrorImages];
// Per-dab colour variation (dcc::BrushDynamics): hue, saturation and value
// amounts; each dab's seed is brush_extra.w.
uniform vec3 color_jitter;
uniform int mirror_count;
uniform sampler2D scene_depth;
uniform vec2 region_size;
// xy centre in drawable pixels, z radius, w pressure.
uniform vec4 brush_dabs[kMaxDabs];
uniform int brush_dab_count;
// The batch's screen rectangle, so a texel far from the cursor leaves before
// the per-dab loop rather than inside it.
uniform vec4 brush_bounds;
uniform float brush_hardness;
uniform float brush_opacity;
uniform vec4 brush_values[7];
// Per dab: the pointer's motion since the dab before it (smudge), in pixels.
uniform vec4 brush_extra[kMaxDabs];
// 0 paint; 1 blur, 2 sharpen, 3 smudge, 4 clone read `source`, a copy of the
// layer taken before this pass, and write it back through the falloff.
uniform int tool;
uniform sampler2D source[7];
// The painted object's UV under each screen pixel (xy), and whether it is
// there at all (z), for tools that fetch from elsewhere on the surface.
uniform sampler2D screen_uv;
uniform vec2 clone_offset;
uniform float tool_radius;
// The brush alpha (sampled in each dab's own frame, turned by that dab's
// angle in brush_extra.z) and the screen stencil: the sculpt ones, shared.
uniform bool use_alpha;
uniform sampler2D brush_alpha;
uniform vec2 alpha_scale;
uniform int image_channel;
uniform float image_opacity;
uniform bool mask_material_values;
uniform int profile_usage;
uniform bool profile_stencil;
uniform float profile_strength;
uniform bool profile_invert;
uniform bool use_stencil;
uniform sampler2D stencil_map;
// Centre (u, v up), then cos, sin of its turn; its width in u and aspect.
uniform vec4 stencil_frame;
uniform vec2 stencil_size;
// The paint freeze, at the target's resolution: 1 where no stroke lands.
uniform bool use_freeze;
uniform sampler2D freeze_map;
#ifdef FORMWRIGHT_COVERAGE_ONLY
layout(location=0) out vec4 out_coverage;
#else
layout(location=0) out vec4 out_base;
layout(location=1) out vec4 out_roughness;
layout(location=2) out vec4 out_metallic;
layout(location=3) out vec4 out_normal;
layout(location=4) out vec4 out_height;
layout(location=5) out vec4 out_emissive;
layout(location=6) out vec4 out_subsurface;
#endif
#ifndef FORMWRIGHT_COVERAGE_ONLY
// A twelve-tap disc of tool_radius texels.
vec4 disc(sampler2D s, vec2 uv) {
  vec2 step = tool_radius / vec2(textureSize(s, 0));
  vec4 sum = texture(s, uv);
  for (int i = 0; i < 12; ++i) {
    float a = float(i) * 0.5235988;
    float r = (i % 2 == 0) ? 1.0 : 0.5;
    sum += texture(s, uv + vec2(cos(a), sin(a)) * step * r);
  }
  return sum / 13.0;
}
vec4 tool_value(sampler2D s, vec2 uv, vec2 from, float f) {
  vec4 here = texture(s, uv);
  vec4 target;
  if (tool == 1) target = disc(s, uv);
  else if (tool == 2) target = clamp(here + (here - disc(s, uv)), 0.0, 1.0);
  // Erase: toward transparent. Texels are premultiplied, so zero is "this
  // layer holds nothing here" and the layers below show through.
  else if (tool == 6) target = vec4(0.0);
  else target = texture(s, from);
  return mix(here, target, f);
}
#endif
// One image's brush coverage at this texel, with the screen point it lands
// on and the motion of the dab that reaches it most: 0 when that image of
// the texel's point is off screen, outside the batch, under no dab, or not
// the surface the camera sees.
float image_coverage(vec4 image, out vec3 color_sum, out vec2 px, out vec2 motion,
                     out vec4 normal_packet, out vec2 height_packet) {
  px = vec2(0.0); motion = vec2(0.0); color_sum = vec3(0.0);
  normal_packet = vec4(0.0); height_packet = vec2(0.0);
  if (image.w <= 0.0) return 0.0;
  vec2 ndc = image.xy / image.w;
  px = (ndc * 0.5 + 0.5) * region_size;
#ifndef FORMWRIGHT_COVERAGE_ONLY
  // UV-space raster derivatives orient image slopes into the destination UV
  // axes, including mirrored and rotated islands. Compute before disc tests.
  vec2 tangent_px = vec2(1, 0), bitangent_px = vec2(0, 1);
  if (profile_usage == 1 || profile_usage == 3 || profile_usage == 4) {
    tangent_px = dFdx(px); bitangent_px = dFdy(px);
    tangent_px = length(tangent_px) > 1e-6 ? normalize(tangent_px) : vec2(1, 0);
    bitangent_px = length(bitangent_px) > 1e-6 ? normalize(bitangent_px) : vec2(0, 1);
  }
#endif
  if (any(greaterThan(abs(ndc), vec2(1.0)))) return 0.0;
  if (any(lessThan(px, brush_bounds.xy)) || any(greaterThan(px, brush_bounds.zw))) return 0.0;
  if (!formwright_visible_surface(scene_depth, ndc * 0.5 + 0.5, image.z, 1.0e-4, 1.0e-5)) return 0.0;
  float h = clamp(brush_hardness, 0.0, 0.999);
  float transmit = 1.0, strongest = 0.0;
#ifndef FORMWRIGHT_COVERAGE_ONLY
  vec2 stencil_uv = vec2(-1.0);
  float stencil_mask = 1.0, stencil_inside = 1.0;
  if (use_stencil) {
    vec2 d = px - stencil_frame.xy * region_size;
    vec2 q = vec2(d.x * stencil_frame.z + d.y * stencil_frame.w,
                 -d.x * stencil_frame.w + d.y * stencil_frame.z);
    stencil_uv = vec2(0.5) + q / (stencil_size * region_size);
    stencil_inside = all(greaterThanEqual(stencil_uv, vec2(0))) && all(lessThanEqual(stencil_uv, vec2(1))) ? 1.0 : 0.0;
    stencil_mask = stencil_inside * image_intensity(stencil_map, stencil_uv, image_channel) * image_opacity;
    if (profile_usage == 4) stencil_mask = stencil_inside * texture(stencil_map, clamp(stencil_uv, vec2(0), vec2(1))).a * image_opacity;
    if (profile_stencil && !mask_material_values) stencil_mask = stencil_inside * image_opacity;
  }
#endif
  for (int i = 0; i < brush_dab_count; ++i) {
    vec4 dab = brush_dabs[i];
    float distance_px = distance(px, dab.xy);
    if (distance_px >= dab.z) continue;
    float f = clamp(1.0 - smoothstep(h, 1.0, distance_px / max(dab.z, 1e-6)), 0.0, 1.0) * brush_opacity * dab.w;
#ifndef FORMWRIGHT_COVERAGE_ONLY
    float radial = f;
    float c = 1.0, sn = 0.0, alpha_inside = 1.0;
    vec2 alpha_uv = vec2(0.5);
    float alpha_mask = 1.0;
    if (use_alpha) {
      c = cos(brush_extra[i].z); sn = sin(brush_extra[i].z);
      vec2 q = (px - dab.xy) / dab.z;
      alpha_uv = vec2(q.x * c + q.y * sn, -q.x * sn + q.y * c) / alpha_scale * 0.5 + 0.5;
      alpha_inside = all(greaterThanEqual(alpha_uv, vec2(0))) && all(lessThanEqual(alpha_uv, vec2(1))) ? 1.0 : 0.0;
      alpha_mask = alpha_inside * image_intensity(brush_alpha, alpha_uv, image_channel) * image_opacity;
      if (!profile_stencil && profile_usage == 4) alpha_mask = alpha_inside * texture(brush_alpha, clamp(alpha_uv, vec2(0), vec2(1))).a * image_opacity;
      if (!profile_stencil && !mask_material_values) alpha_mask = alpha_inside * image_opacity;
    }
    f *= alpha_mask * stencil_mask;
    if (profile_usage != 0) {
      float pf = radial * (profile_stencil ? alpha_mask * stencil_inside : alpha_inside * stencil_mask) * image_opacity;
      vec2 uv = profile_stencil ? stencil_uv : alpha_uv;
      vec3 detail = vec3(0.5, 0.5, 1.0);
      float value = 0.5;
      if (profile_stencil) {
        if (profile_usage != 2) detail = profile_usage == 4 ? texture(stencil_map, clamp(uv, vec2(0), vec2(1))).rgb :
            profile_normal(stencil_map, uv, image_channel, profile_strength, profile_invert);
        value = image_intensity(stencil_map, uv, image_channel);
      } else {
        if (profile_usage != 2) detail = profile_usage == 4 ? texture(brush_alpha, clamp(uv, vec2(0), vec2(1))).rgb :
            profile_normal(brush_alpha, uv, image_channel, profile_strength, profile_invert);
        value = image_intensity(brush_alpha, uv, image_channel);
      }
      if (profile_usage == 4) {
        vec2 slope = (detail.xy * 2.0 - 1.0) / max(detail.z * 2.0 - 1.0, 1e-4);
        slope *= profile_strength * (profile_invert ? -1.0 : 1.0);
        detail = normalize(vec3(slope, 1.0)) * 0.5 + 0.5;
        pf *= profile_stencil ? texture(stencil_map, clamp(uv, vec2(0), vec2(1))).a : texture(brush_alpha, clamp(uv, vec2(0), vec2(1))).a;
      }
      // Rotate from the source image frame, then into destination UV axes.
      vec2 xy = (detail.xy * 2.0 - 1.0) / max(detail.z * 2.0 - 1.0, 1e-4);
      float cs = profile_stencil ? stencil_frame.z : c;
      float ss = profile_stencil ? stencil_frame.w : sn;
      vec2 screen_slope = vec2(cs * xy.x - ss * xy.y, ss * xy.x + cs * xy.y);
      detail = normalize(vec3(dot(screen_slope, tangent_px), dot(screen_slope, bitangent_px), 1.0)) * 0.5 + 0.5;
      if (profile_usage == 1 || profile_usage == 3 || profile_usage == 4) {
        vec3 composed = compose_image_normal(brush_values[3].rgb, detail);
        normal_packet = vec4(composed * pf, pf) + normal_packet * (1.0 - pf);
      }
      if (profile_usage == 2 || profile_usage == 3) {
        float height_value = clamp(0.5 + (value - 0.5) * profile_strength * brush_values[4].r * (profile_invert ? -1.0 : 1.0), 0.0, 1.0);
        height_packet = vec2(height_value * pf, pf) + height_packet * (1.0 - pf);
      }
    }
#endif
#ifndef FORMWRIGHT_COVERAGE_ONLY
    // Each dab's own colour, "over" in order: premultiplied, so a batch of
    // one colour sums to exactly that colour times its coverage.
    color_sum = color_sum * (1.0 - f) +
        jitter_color(brush_values[0].rgb, color_jitter, brush_extra[i].w) * f;
#endif
    transmit *= 1.0 - f;
    if (f > strongest) { strongest = f; motion = brush_extra[i].xy; }
  }
  return 1.0 - transmit;
}

void main() {
#ifndef FORMWRIGHT_COVERAGE_ONLY
  // A frozen texel keeps what it holds, for every tool and on a mask too.
  if (use_freeze && texelFetch(freeze_map, ivec2(gl_FragCoord.xy), 0).r > 0.5)
    discard;
#endif
  // The strongest image, not their sum: near a mirror plane, where a texel
  // and its image are both under the brush, one stroke still paints once.
  float f = 0.0;
  vec2 px = vec2(0.0), motion = vec2(0.0);
  vec4 normal_packet = vec4(0.0); vec2 height_packet = vec2(0.0);
  vec3 color_sum = vec3(0.0);
  float best = 0.0;
  for (int k = 0; k < kMaxMirrorImages; ++k) {
    if (k >= mirror_count) break;
    vec2 image_px, image_motion;
    vec4 image_normal; vec2 image_height; vec3 image_color;
    float fk = image_coverage(v_image[k], image_color, image_px, image_motion, image_normal, image_height);
    float score = max(fk, max(image_normal.a, image_height.y));
    if (score > best) { best = score; f = fk; color_sum = image_color; px = image_px; motion = image_motion; normal_packet = image_normal; height_packet = image_height; }
  }
  if (best <= 0.0) discard;
#ifdef FORMWRIGHT_COVERAGE_ONLY
  out_coverage = vec4(1.0);
#else
  // Premultiplied output, because a layer above the base starts fully
  // transparent: straight-alpha blending there would drag every dab toward
  // black. A disabled channel writes zero, which the blend leaves untouched,
  // so every enabled channel is painted by this one draw. The channel alpha is
  // an on/off mask -- the brush's real opacity is brush_opacity, which is
  // already inside every dab's falloff -- so scaling the combined coverage by
  // it stays exact.
  if (tool == 0) {
    out_base = vec4(brush_values[0].rgb, 1.0) * (brush_values[0].a * f);
    // Varied per dab: the dabs' own colours over each other, already
    // premultiplied by their coverage.
    if (any(greaterThan(color_jitter, vec3(0.0))))
      out_base = vec4(color_sum, f) * brush_values[0].a;
    out_roughness = vec4(brush_values[1].rgb, 1.0) * (brush_values[1].a * f);
    out_metallic = vec4(brush_values[2].rgb, 1.0) * (brush_values[2].a * f);
    out_normal = vec4(brush_values[3].rgb, 1.0) * (brush_values[3].a * f);
    out_height = vec4(brush_values[4].rgb, 1.0) * (brush_values[4].a * f);
    if (profile_usage == 1 || profile_usage == 3 || profile_usage == 4)
      out_normal = normal_packet * brush_values[3].a;
    if (profile_usage == 2 || profile_usage == 3)
      out_height = vec4(vec3(height_packet.x), height_packet.y) * brush_values[4].a;
    out_emissive = vec4(brush_values[5].rgb, 1.0) * (brush_values[5].a * f);
    out_subsurface = vec4(brush_values[6].rgb, 1.0) *
        (brush_values[6].a * f);
    return;
  }
  // The tools replace texels rather than blend over them, so every channel
  // is written: a disarmed one gets its own value back.
  vec2 uv = gl_FragCoord.xy / vec2(textureSize(source[0], 0));
  vec2 from = uv;
  if (tool == 3 || tool == 4) {
    vec2 at = tool == 3 ? px - motion : px + clone_offset;
    vec4 look = texture(screen_uv, at / region_size);
    if (look.z > 0.5) from = look.xy;
    else f = 0.0;
  }
  out_base = tool_value(source[0], uv, from, f * brush_values[0].a);
  out_roughness = tool_value(source[1], uv, from, f * brush_values[1].a);
  out_metallic = tool_value(source[2], uv, from, f * brush_values[2].a);
  out_normal = tool_value(source[3], uv, from, f * brush_values[3].a);
  out_height = tool_value(source[4], uv, from, f * brush_values[4].a);
  out_emissive = tool_value(source[5], uv, from, f * brush_values[5].a);
  out_subsurface = tool_value(source[6], uv, from, f * brush_values[6].a);
#endif
}
)";
    return link_program(vs.c_str(), fs.c_str(), true);
}

// The painted object's UV at every screen pixel, with its own depth test:
// what smudge, clone and the fill bucket read to go from a screen point to
// a texel.
GLuint paint_screen_uv_program() {
    const std::string vs = std::string("#version 330 core\n") + kProject +
                           R"(layout(location=0) in vec3 a_position;
layout(location=2) in vec2 a_uv;
uniform mat4 model;
out vec2 v_uv;
void main() {
  v_uv = a_uv;
  gl_Position = project_world((model * vec4(a_position, 1.0)).xyz);
}
)";
    constexpr auto fs = R"(#version 330 core
in vec2 v_uv;
out vec4 color;
void main() { color = vec4(v_uv, 1.0, 1.0); }
)";
    return link_program(vs.c_str(), fs, true);
}
// Rasterises triangles in UV space with the brush's armed channel values:
// the fill bucket.
GLuint paint_fill_program() {
    constexpr auto fs = R"(#version 330 core
uniform vec4 brush_values[7];
layout(location=0) out vec4 out_base;
layout(location=1) out vec4 out_roughness;
layout(location=2) out vec4 out_metallic;
layout(location=3) out vec4 out_normal;
layout(location=4) out vec4 out_height;
layout(location=5) out vec4 out_emissive;
layout(location=6) out vec4 out_subsurface;
vec4 v(int i) { return vec4(brush_values[i].rgb, 1.0) * brush_values[i].a; }
// The paint freeze: 1 where nothing may be painted.
uniform bool use_freeze;
uniform sampler2D freeze_map;
void main() {
  if (use_freeze && texelFetch(freeze_map, ivec2(gl_FragCoord.xy), 0).r > 0.5)
    discard;
  out_base = v(0); out_roughness = v(1); out_metallic = v(2);
  out_normal = v(3); out_height = v(4); out_emissive = v(5);
  out_subsurface = v(6);
}
)";
    return link_program(dcc::kPaintUvMaskVertex, fs, true);
}

// Max-reduces an R8 coverage texture by `factor` in each axis. Two of these
// turn the full-resolution dab footprint into one texel per undo tile: the
// reduction is a maximum, so a single touched texel keeps its tile, which a
// mipmap average would quantise straight back to zero at 8 bits.
GLuint coverage_reduce_program() {
    constexpr auto vs = R"(#version 330 core
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
    constexpr auto fs = R"(#version 330 core
uniform sampler2D source;
uniform ivec2 source_size;
uniform int factor;
out vec4 color;
void main() {
  ivec2 base = ivec2(gl_FragCoord.xy) * factor;
  float hit = 0.0;
  for (int y = 0; y < factor; ++y)
    for (int x = 0; x < factor; ++x)
      hit = max(hit, texelFetch(source, clamp(base + ivec2(x, y), ivec2(0),
          source_size - 1), 0).r);
  color = vec4(hit, 0.0, 0.0, 1.0);
}
)";
    return link_program(vs, fs, false);
}

// Flattens the visible layer stack into the channel targets the mesh shader
// samples. Layer textures hold premultiplied alpha, so one multiply by the
// layer's alpha is the whole per-layer term and the blend mode lives entirely
// in the fixed-function blend equation.
//
// The composite the mesh shader samples. The shaders live in a header because
// the GPU test pins the gutter rules -- occupied islands untouched, at most
// two texels of borrowing, premultiplied alpha preserved -- and a copy here
// would drift out from under them.
GLuint layer_composite_program() {
    return link_program(dcc::kPaintCompositeVertex,
                        dcc::kPaintCompositeFragment, false);
}
GLuint filter_blur_program() {
    return link_program(dcc::kPaintCompositeVertex, dcc::kPaintBlurFragment,
                        false);
}
GLuint filter_spatial_program() {
    return link_program(dcc::kPaintCompositeVertex, dcc::kPaintSpatialFragment,
                        false);
}
// Two float targets a spatial filter's row and column passes go through,
// made the first time one composites and kept with the session.
bool ensure_filter_blur(PaintSession &session) {
    if (session.blur_fbo != 0 && session.blur_resolution == session.resolution)
        return true;
    destroy_filter_blur(session);
    glGenFramebuffers(1, &session.blur_fbo);
    for (auto &tex : session.blur_tex) {
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, session.resolution,
                     session.resolution, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, session.blur_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           session.blur_tex[0], 0);
    const bool complete =
        glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (!complete) {
        destroy_filter_blur(session);
        return false;
    }
    session.blur_resolution = session.resolution;
    return true;
}
void destroy_filter_blur(PaintSession &session) {
    if (session.blur_fbo != 0)
        glDeleteFramebuffers(1, &session.blur_fbo);
    for (auto &tex : session.blur_tex)
        if (tex != 0)
            glDeleteTextures(1, &tex);
    session.blur_fbo = 0;
    session.blur_tex = {};
    session.blur_resolution = 0;
}
// Which atlas texels the object actually occupies, rasterised straight in UV
// space. This is the input the gutter needs and the one thing the composite
// cannot derive for itself: an empty texel and a texel painted black are the
// same colour.
GLuint uv_mask_program() {
    return link_program(dcc::kPaintUvMaskVertex, dcc::kPaintUvMaskFragment,
                        true);
}
void destroy_paint_layer(PaintLayer &layer) {
    for (auto fbo : {layer.fbo, layer.fbo_extra})
        if (fbo != 0)
            glDeleteFramebuffers(1, &fbo);
    for (auto &id : layer.tex)
        if (id != 0)
            glDeleteTextures(1, &id);
    if (layer.mask != 0)
        glDeleteTextures(1, &layer.mask);
    if (layer.mask_paint != 0)
        glDeleteTextures(1, &layer.mask_paint);
    for (auto &id : layer.effect_cache)
        if (id != 0)
            glDeleteTextures(1, &id);
    layer = PaintLayer{};
}
bool make_layer_mask(PaintLayer &layer, int size) {
    if (layer.mask != 0 || layer.fbo == 0)
        return layer.mask != 0;
    layer.mask_paint = make_paint_channel_texture(size);
    glBindFramebuffer(GL_FRAMEBUFFER, layer.fbo);
    const auto attachment =
        static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + kMaskAttachment);
    glFramebufferTexture2D(GL_FRAMEBUFFER, attachment, GL_TEXTURE_2D,
                           layer.mask_paint, 0);
    glDrawBuffers(1, &attachment);
    const bool complete =
        glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (complete) {
        glClearColor(0.F, 0.F, 0.F, 0.F);
        glClear(GL_COLOR_BUFFER_BIT);
        layer_draw_buffers(layer, 0);
    } else {
        glFramebufferTexture2D(GL_FRAMEBUFFER, attachment, GL_TEXTURE_2D, 0,
                               0);
        glDeleteTextures(1, &layer.mask_paint);
        layer.mask_paint = 0;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (!complete)
        return false;
    // The flattened mask starts white: a new mask hides nothing.
    std::vector<std::uint8_t> white(static_cast<std::size_t>(size) *
                                        static_cast<std::size_t>(size) * 4,
                                    255);
    layer.mask = make_paint_channel_texture(size);
    glBindTexture(GL_TEXTURE_2D, layer.mask);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, size, size, GL_RGBA,
                    GL_UNSIGNED_BYTE, white.data());
    return true;
}
// One channel of a composite as the gray an anchor mask effect reads:
// dcc::anchor_value, luminance for colour channels and red for the rest.
GLuint anchor_program() {
    constexpr auto vs = R"(#version 330 core
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
    constexpr auto fs = R"(#version 330 core
uniform sampler2D source;
uniform bool colour;
out vec4 gray;
void main() {
  vec4 t = texelFetch(source, ivec2(gl_FragCoord.xy), 0);
  float v = colour ? dot(t.rgb, vec3(0.2126, 0.7152, 0.0722)) : t.r;
  v = clamp(v, 0.0, 1.0);
  gray = vec4(v, v, v, 1.0);
}
)";
    return link_program(vs, fs, false);
}
GLuint mask_combine_program() {
    constexpr auto vs = R"(#version 330 core
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
    // dcc::apply_mask_effect, effect by effect. Kinds: 0 paint, 1 generator,
    // 2 fill, 3 levels; ops as dcc::MaskOp.
    constexpr auto fs = R"(#version 330 core
uniform sampler2D effect_tex[8];
uniform int count;
uniform float start;
uniform int kind[8];
uniform int op[8];
uniform float opacity[8];
uniform float value[8];
uniform float low[8];
uniform float high[8];
uniform int invert[8];
out vec4 color;
float apply(int i, float m, float v, float coverage) {
  if (kind[i] == 3) {
    float span = abs(high[i] - low[i]) < 1e-6 ? 1e-6 : high[i] - low[i];
    float r = clamp((m - low[i]) / span, 0.0, 1.0);
    if (invert[i] != 0) r = 1.0 - r;
    return clamp(m + (r - m) * opacity[i], 0.0, 1.0);
  }
  float r = v;
  if (op[i] == 1) r = m * v;
  else if (op[i] == 2) r = m + v;
  else if (op[i] == 3) r = m - v;
  else if (op[i] == 4) r = min(m, v);
  else if (op[i] == 5) r = max(m, v);
  return clamp(m + (clamp(r, 0.0, 1.0) - m) * opacity[i] * coverage, 0.0,
               1.0);
}
#define STEP(i) if (i < count) { \
    vec4 t = texelFetch(effect_tex[i], p, 0); \
    float v = value[i], coverage = 1.0; \
    if (kind[i] == 0) { coverage = t.a; v = t.a > 0.0 ? t.r / t.a : 0.0; } \
    else if (kind[i] == 1) v = t.r; \
    m = apply(i, m, v, coverage); }
void main() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  float m = start;
  STEP(0) STEP(1) STEP(2) STEP(3) STEP(4) STEP(5) STEP(6) STEP(7)
  color = vec4(m, m, m, 1.0);
}
)";
    return link_program(vs, fs, false);
}
void destroy_paint_coverage(PaintSession &session) {
    if (session.coverage_tex != 0)
        glDeleteTextures(1, &session.coverage_tex);
    if (session.coverage_fbo != 0)
        glDeleteFramebuffers(1, &session.coverage_fbo);
    for (auto &id : session.reduce_tex)
        if (id != 0)
            glDeleteTextures(1, &id);
    for (auto &id : session.reduce_fbo)
        if (id != 0)
            glDeleteFramebuffers(1, &id);
    session.coverage_tex = 0;
    session.coverage_fbo = 0;
    session.reduce_tex[0] = session.reduce_tex[1] = 0;
    session.reduce_fbo[0] = session.reduce_fbo[1] = 0;
    session.coverage_resolution = 0;
}
void destroy_paint_skirt(PaintSession &session) {
    if (session.skirt_vbo != 0)
        glDeleteBuffers(1, &session.skirt_vbo);
    if (session.skirt_vao != 0)
        glDeleteVertexArrays(1, &session.skirt_vao);
    session.skirt_vbo = 0;
    session.skirt_vao = 0;
    session.skirt_vertices = 0;
    session.skirt_object = -1;
    session.skirt_resolution = 0;
    session.skirt_revision = 0;
}
void destroy_paint_freeze(PaintSession &session) {
    if (session.freeze_tex != 0)
        glDeleteTextures(1, &session.freeze_tex);
    if (session.freeze_fbo != 0)
        glDeleteFramebuffers(1, &session.freeze_fbo);
    session.freeze_tex = 0;
    session.freeze_fbo = 0;
    session.freeze_resolution = 0;
    session.freeze_dirty = true;
}
GLuint paint_freeze_raster_program() {
    constexpr auto fs = R"(#version 330 core
uniform float value;
layout(location=0) out vec4 color;
void main() { color = vec4(value, 0.0, 0.0, 1.0); }
)";
    return link_program(dcc::kPaintUvMaskVertex, fs, true);
}
// Frozen where picked (or, inverted, where the object is but nothing was
// picked), and in the gutter next to a frozen texel too: a texel on an island
// edge whose centre the triangles miss, and the seam skirt past it, would
// otherwise take a stroke and bleed into the frozen island when sampled.
GLuint paint_freeze_finish_program() {
    constexpr auto vs = R"(#version 330 core
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
    constexpr auto fs = R"(#version 330 core
uniform sampler2D picked;
uniform sampler2D occupied;
uniform bool invert;
out vec4 color;
float frozen(ivec2 p) {
  ivec2 size = textureSize(picked, 0);
  p = clamp(p, ivec2(0), size - 1);
  bool on = texelFetch(occupied, p, 0).r > 0.5;
  bool chosen = texelFetch(picked, p, 0).r > 0.5;
  return (invert ? on && !chosen : chosen) ? 1.0 : 0.0;
}
void main() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  float f = frozen(p);
  if (texelFetch(occupied, p, 0).r < 0.5)
    for (int y = -3; y <= 3 && f < 0.5; ++y)
      for (int x = -3; x <= 3; ++x)
        f = max(f, frozen(p + ivec2(x, y)));
  color = vec4(f, 0.0, 0.0, 1.0);
}
)";
    return link_program(vs, fs, true);
}
void destroy_paint_uv_mask(PaintSession &session) {
    if (session.uv_mask_tex != 0)
        glDeleteTextures(1, &session.uv_mask_tex);
    if (session.uv_mask_fbo != 0)
        glDeleteFramebuffers(1, &session.uv_mask_fbo);
    session.uv_mask_tex = 0;
    session.uv_mask_fbo = 0;
    session.uv_mask_object = -1;
    session.uv_mask_resolution = 0;
    session.uv_mask_revision = 0;
    session.uv_mask_skirt = false;
    session.uv_mask_ready = false;
}
void destroy_paint_stencil(PaintSession &session) {
    if (session.stencil_rb != 0)
        glDeleteRenderbuffers(1, &session.stencil_rb);
    session.stencil_rb = 0;
    session.stencil_resolution = 0;
}
// NVIDIA's OpenGL driver ("threaded optimization") replays our calls on a
// worker thread of its own. Freeing a paint session -- hundreds of MB of
// textures and the framebuffers over them -- crashed that worker at the next
// swap in about half the runs of a Game-Ready Copy refresh on a heavy scene,
// with an access violation inside nvoglv64 and nothing wrong in the calls.
// glFinish first, or putting the frees off by up to 120 frames, did not help;
// synchronous debug output does: it makes the driver run every call on the
// calling thread. Taking the textures off every unit and framebuffer before
// the free did not help either. So for a few frames around every
// destroy_paint_session the driver runs serially, and again for the GL
// teardown at quit (Viewport::run): 0 crashes in 18 runs, at the refresh or
// at quit, against 7 in 15 without. The rest of the time it keeps its
// worker. FORMWRIGHT_GL_NO_SERIAL turns this off, to reproduce the crash.
namespace {
int serial_frames = 0;
void GLAPIENTRY serial_ignore(GLenum, GLenum, GLuint, GLenum, GLsizei,
                              const GLchar *, const void *) {}
} // namespace
void gl_hold_serial(int frames) {
    if (glDebugMessageCallback == nullptr ||
        SDL_getenv("FORMWRIGHT_GL_NO_SERIAL") != nullptr)
        return;
    if (serial_frames == 0) {
        // FORMWRIGHT_GL_DEBUG's log already runs it serially, and keeps its
        // own callback.
        if (glIsEnabled(GL_DEBUG_OUTPUT_SYNCHRONOUS) != GL_FALSE)
            return;
        glEnable(GL_DEBUG_OUTPUT);
        glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
        glDebugMessageCallback(serial_ignore, nullptr);
    }
    serial_frames = std::max(serial_frames, frames);
}
void gl_serial_tick() {
    if (serial_frames == 0 || --serial_frames > 0)
        return;
    glDebugMessageCallback(nullptr, nullptr);
    glDisable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
    glDisable(GL_DEBUG_OUTPUT);
}
void destroy_paint_session(PaintSession &session) {
    // Also when the session is empty: begin_paint frees the old one first,
    // so the new session's textures are made serially too. Freeing serially
    // what the worker had made left DrvReleaseContext crashing at quit.
    gl_hold_serial(3);
    destroy_paint_skirt(session);
    destroy_paint_stencil(session);
    destroy_paint_uv_mask(session);
    destroy_paint_freeze(session);
    for (auto fbo :
         {session.fbo, session.fbo_extra, session.scratch_fbo_extra})
        if (fbo != 0)
            glDeleteFramebuffers(1, &fbo);
    for (auto &id : session.tex)
        if (id != 0)
            glDeleteTextures(1, &id);
    for (auto *pool : {&session.layers, &session.removed})
        for (auto &layer : *pool)
            destroy_paint_layer(layer);
    destroy_paint_coverage(session);
    destroy_filter_blur(session);
    if (session.scratch_fbo != 0)
        glDeleteFramebuffers(1, &session.scratch_fbo);
    for (auto &id : session.scratch_tex)
        if (id != 0)
            glDeleteTextures(1, &id);
    for (auto fbo : {session.below_fbo, session.below_fbo_extra})
        if (fbo != 0)
            glDeleteFramebuffers(1, &fbo);
    for (auto &id : session.below_tex)
        if (id != 0)
            glDeleteTextures(1, &id);
    session = PaintSession{};
}
bool ensure_paint_below(PaintSession &session) {
    if (session.below_fbo != 0 &&
        session.below_resolution == session.resolution)
        return true;
    for (auto *fbo : {&session.below_fbo, &session.below_fbo_extra})
        if (*fbo != 0)
            glDeleteFramebuffers(1, fbo);
    for (auto &id : session.below_tex)
        if (id != 0)
            glDeleteTextures(1, &id);
    session.below_tex = {};
    session.below_key.clear();
    for (std::size_t c = 0; c < kChannelCount; ++c)
        session.below_tex[c] =
            make_paint_channel_texture(session.resolution, channel_is_wide(c));
    session.below_fbo = make_page_fbo(session.below_tex, 0, false);
    session.below_fbo_extra = make_page_fbo(session.below_tex, 1, false);
    const bool complete =
        session.below_fbo != 0 && session.below_fbo_extra != 0;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    session.below_resolution = complete ? session.resolution : 0;
    return complete;
}
bool ensure_paint_scratch(PaintSession &session) {
    if (session.scratch_fbo != 0 &&
        session.scratch_resolution == session.resolution)
        return true;
    for (auto *fbo : {&session.scratch_fbo, &session.scratch_fbo_extra})
        if (*fbo != 0)
            glDeleteFramebuffers(1, fbo);
    for (auto &id : session.scratch_tex)
        if (id != 0)
            glDeleteTextures(1, &id);
    session.scratch_tex = {};
    for (std::size_t c = 0; c < kChannelCount; ++c)
        session.scratch_tex[c] =
            make_paint_channel_texture(session.resolution, channel_is_wide(c));
    session.scratch_fbo = make_page_fbo(session.scratch_tex, 0, false);
    session.scratch_fbo_extra = make_page_fbo(session.scratch_tex, 1, false);
    const bool complete =
        session.scratch_fbo != 0 && session.scratch_fbo_extra != 0;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    session.scratch_resolution = complete ? session.resolution : 0;
    return complete;
}
// One R8 render target plus its reduction chain, rebuilt only when the session
// resolution changes. R8 keeps the full-resolution buffer at a quarter of one
// channel; the readback at the end of the chain is a few hundred bytes.
bool make_coverage_target(GLuint &fbo, GLuint &tex, int size) {
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, size, size, 0, GL_RED,
                 GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           tex, 0);
    const GLenum attachment = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &attachment);
    const bool complete =
        glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return complete;
}
bool ensure_paint_coverage(PaintSession &session) {
    if (session.coverage_resolution == session.resolution &&
        session.coverage_fbo != 0)
        return true;
    destroy_paint_coverage(session);
    const int size = session.resolution;
    const int mid = size / kCoverageFirstFactor;
    const int tiles = mid / kCoverageSecondFactor;
    if (tiles <= 0)
        return false;
    if (!make_coverage_target(session.coverage_fbo, session.coverage_tex,
                              size) ||
        !make_coverage_target(session.reduce_fbo[0], session.reduce_tex[0],
                              mid) ||
        !make_coverage_target(session.reduce_fbo[1], session.reduce_tex[1],
                              tiles)) {
        destroy_paint_coverage(session);
        return false;
    }
    session.coverage_resolution = size;
    return true;
}
// A DEPTH24_STENCIL8 renderbuffer shared by every layer FBO -- they are all
// the session resolution, and only one of them is ever the dab target at a
// time.
bool ensure_paint_stencil(PaintSession &session) {
    if (session.stencil_rb != 0 &&
        session.stencil_resolution == session.resolution)
        return true;
    destroy_paint_stencil(session);
    glGenRenderbuffers(1, &session.stencil_rb);
    glBindRenderbuffer(GL_RENDERBUFFER, session.stencil_rb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8,
                          session.resolution, session.resolution);
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
    if (glGetError() != GL_NO_ERROR) {
        destroy_paint_stencil(session);
        return false;
    }
    session.stencil_resolution = session.resolution;
    return true;
}
// Two triangles per island border edge, spanning the band from half a texel
// inside the border to kPaintSkirtGutterTexels outside it. Both corners at a
// given end of the edge carry that end's 3D position, so a fragment at
// parameter t along the band interpolates to p0 + t*(p1-p0): a point on the
// border's own 3D run, which is what makes the screen-space brush test and the
// depth test mean the right thing there.
bool build_paint_skirt(PaintSession &session, const dcc::PreviewScene &scene,
                       int object, std::uint64_t revision) {
    if (session.skirt_object == object &&
        session.skirt_resolution == session.resolution &&
        session.skirt_revision == revision)
        return session.skirt_vertices > 0;
    destroy_paint_skirt(session);
    session.skirt_object = object;
    session.skirt_resolution = session.resolution;
    session.skirt_revision = revision;
    if (object < 0 || static_cast<std::size_t>(object) >= scene.objects.size())
        return false;
    const auto &node = scene.objects[static_cast<std::size_t>(object)];
    const auto last = std::min<std::size_t>(
        static_cast<std::size_t>(node.first_draw) + node.draw_count,
        scene.draws.size());
    std::vector<std::uint32_t> indices;
    for (std::size_t di = node.first_draw; di < last; ++di) {
        const auto &draw = scene.draws[di];
        const auto first =
            std::min<std::size_t>(draw.first_index, scene.indices.size());
        const auto count = std::min<std::size_t>(draw.index_count,
                                                 scene.indices.size() - first);
        indices.insert(indices.end(),
                       scene.indices.begin() +
                           static_cast<std::ptrdiff_t>(first),
                       scene.indices.begin() +
                           static_cast<std::ptrdiff_t>(first + count));
    }
    if (indices.size() < 3)
        return false;
    std::vector<dcc::SeamVertex> corners;
    corners.reserve(scene.vertices.size());
    for (const auto &vertex : scene.vertices)
        corners.push_back({vertex.position, vertex.u, vertex.v});
    std::vector<dcc::UvIslandEdge> border;
    try {
        border = dcc::build_uv_island_border(corners, indices);
    } catch (const std::exception &error) {
        std::cout << "seam skirt unavailable: " << error.what() << '\n'
                  << std::flush;
        return false;
    }
    // A border end's normal, found by its exact position and UV: a corner is
    // one vertex per island, each with that island's normal.
    std::map<std::array<std::uint32_t, 5>, dcc::Vec3> normals;
    const auto key = [](dcc::Vec3 p, float u, float v) {
        return std::array{std::bit_cast<std::uint32_t>(p.x),
                          std::bit_cast<std::uint32_t>(p.y),
                          std::bit_cast<std::uint32_t>(p.z),
                          std::bit_cast<std::uint32_t>(u),
                          std::bit_cast<std::uint32_t>(v)};
    };
    for (const auto index : indices)
        if (index < scene.vertices.size()) {
            const auto &vertex = scene.vertices[index];
            normals.try_emplace(key(vertex.position, vertex.u, vertex.v),
                                vertex.normal);
        }
    const auto normal_at = [&](dcc::Vec3 p, const std::array<float, 2> &uv) {
        const auto it = normals.find(key(p, uv[0], uv[1]));
        return it != normals.end() ? it->second : dcc::Vec3{};
    };
    const float inv = 1.F / static_cast<float>(session.resolution);
    const float outward = kPaintSkirtGutterTexels * inv,
                inward = kPaintSkirtInsetTexels * inv;
    std::vector<SkirtVertex> verts;
    verts.reserve(border.size() * 6);
    for (const auto &edge : border) {
        const float ex = edge.e1[0] - edge.e0[0], ey = edge.e1[1] - edge.e0[1];
        const float len = std::hypot(ex, ey);
        if (!(len > 0.F))
            continue;
        // -interior * perp_left(e1-e0): away from the triangle that owns the
        // border, which is the side centre rasterisation left bare.
        const float nx = edge.interior * (ey / len),
                    ny = -edge.interior * (ex / len);
        const auto n0 = normal_at(edge.p0, edge.e0);
        const auto n1 = normal_at(edge.p1, edge.e1);
        const SkirtVertex a{edge.p0, edge.e0[0] - nx * inward,
                            edge.e0[1] - ny * inward, n0};
        const SkirtVertex b{edge.p1, edge.e1[0] - nx * inward,
                            edge.e1[1] - ny * inward, n1};
        const SkirtVertex c{edge.p1, edge.e1[0] + nx * outward,
                            edge.e1[1] + ny * outward, n1};
        const SkirtVertex d{edge.p0, edge.e0[0] + nx * outward,
                            edge.e0[1] + ny * outward, n0};
        verts.insert(verts.end(), {a, b, c, a, c, d});
    }
    if (verts.empty())
        return false;
    glGenVertexArrays(1, &session.skirt_vao);
    glGenBuffers(1, &session.skirt_vbo);
    glBindVertexArray(session.skirt_vao);
    glBindBuffer(GL_ARRAY_BUFFER, session.skirt_vbo);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(verts.size() * sizeof(SkirtVertex)),
                 verts.data(), GL_STATIC_DRAW);
    // Locations 0, 1 and 2, matching the mesh VAO.
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(SkirtVertex),
                          nullptr);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(
        1, 3, GL_FLOAT, GL_FALSE, sizeof(SkirtVertex),
        reinterpret_cast<void *>(offsetof(SkirtVertex, normal)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(SkirtVertex),
                          reinterpret_cast<void *>(sizeof(dcc::Vec3)));
    glEnableVertexAttribArray(2);
    glBindVertexArray(0);
    session.skirt_vertices = static_cast<GLsizei>(verts.size());
    return true;
}
bool build_paint_uv_mask(PaintSession &session, const dcc::PreviewScene &scene,
                         int object, std::uint64_t revision, bool skirt_ready,
                         GLuint mask_pipe, GLuint mesh_vao) {
    if (session.uv_mask_fbo != 0 && session.uv_mask_object == object &&
        session.uv_mask_resolution == session.resolution &&
        session.uv_mask_revision == revision &&
        session.uv_mask_skirt == skirt_ready)
        return session.uv_mask_ready;
    destroy_paint_uv_mask(session);
    session.uv_mask_object = object;
    session.uv_mask_resolution = session.resolution;
    session.uv_mask_revision = revision;
    session.uv_mask_skirt = skirt_ready;
    if (object < 0 || static_cast<std::size_t>(object) >= scene.objects.size())
        return false;
    if (!make_coverage_target(session.uv_mask_fbo, session.uv_mask_tex,
                              session.resolution))
        return false;
    const auto &node = scene.objects[static_cast<std::size_t>(object)];
    const auto last = std::min<std::size_t>(
        static_cast<std::size_t>(node.first_draw) + node.draw_count,
        scene.draws.size());
    glBindFramebuffer(GL_FRAMEBUFFER, session.uv_mask_fbo);
    glViewport(0, 0, session.resolution, session.resolution);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.F, 0.F, 0.F, 0.F);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(mask_pipe);
    glBindVertexArray(mesh_vao);
    for (std::size_t di = node.first_draw; di < last; ++di) {
        const auto &draw = scene.draws[di];
        glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(draw.index_count),
                       GL_UNSIGNED_INT,
                       reinterpret_cast<const void *>(
                           static_cast<std::uintptr_t>(draw.first_index) *
                           sizeof(std::uint32_t)));
    }
    if (skirt_ready && session.skirt_vao != 0) {
        glBindVertexArray(session.skirt_vao);
        glDrawArrays(GL_TRIANGLES, 0, session.skirt_vertices);
    }
    glBindVertexArray(0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    session.uv_mask_ready = true;
    return true;
}
// One channel target: RGBA8, wrapped and filtered like the authored maps it
// substitutes for.
GLuint make_paint_channel_texture(int size, bool wide) {
    GLuint id{};
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexImage2D(GL_TEXTURE_2D, 0, wide ? GL_RGBA16 : GL_RGBA8, size, size, 0,
                 GL_RGBA, wide ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE,
                 nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    return id;
}
namespace {
// Rebuilds a layer's page framebuffers around the channels it has: page 0
// always (base colour always exists, and the mask hangs there), page 1 once
// one of its channels does.
bool rebuild_layer_fbos(PaintLayer &layer) {
    for (auto *fbo : {&layer.fbo, &layer.fbo_extra})
        if (*fbo != 0) {
            glDeleteFramebuffers(1, fbo);
            *fbo = 0;
        }
    for (std::size_t page = 0; page < kPageCount; ++page) {
        bool any = false;
        for (std::size_t i = 0; i < page_size(page); ++i)
            any = any || layer.tex[page_first(page) + i] != 0;
        if (!any)
            continue;
        GLuint fbo{};
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        GLenum read = GL_NONE;
        for (std::size_t i = 0; i < page_size(page); ++i) {
            const GLuint t = layer.tex[page_first(page) + i];
            if (t == 0)
                continue;
            const auto slot = static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + i);
            glFramebufferTexture2D(GL_FRAMEBUFFER, slot, GL_TEXTURE_2D, t, 0);
            if (read == GL_NONE)
                read = slot;
        }
        if (page == 0 && layer.mask_paint != 0)
            glFramebufferTexture2D(
                GL_FRAMEBUFFER,
                static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + kMaskAttachment),
                GL_TEXTURE_2D, layer.mask_paint, 0);
        glReadBuffer(read);
        (page == 0 ? layer.fbo : layer.fbo_extra) = fbo;
        layer_draw_buffers(layer, page);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) !=
            GL_FRAMEBUFFER_COMPLETE) {
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            return false;
        }
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return layer.fbo != 0;
}
bool eager_channels() {
    static const bool eager =
        SDL_getenv("FORMWRIGHT_PAINT_EAGER_CHANNELS") != nullptr;
    return eager;
}
} // namespace

void layer_draw_buffers(const PaintLayer &layer, std::size_t page) {
    std::array<GLenum, kPageChannels> buffers{};
    for (std::size_t i = 0; i < page_size(page); ++i)
        buffers[i] = layer.tex[page_first(page) + i] != 0
                         ? static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + i)
                         : GL_NONE;
    glDrawBuffers(static_cast<GLsizei>(page_size(page)), buffers.data());
}

GLuint layer_texture(const PaintLayer &layer, std::size_t channel) {
    if (layer.tex[channel] != 0)
        return layer.tex[channel];
    static GLuint empty = [] {
        GLuint id{};
        glGenTextures(1, &id);
        glBindTexture(GL_TEXTURE_2D, id);
        const std::array<std::uint8_t, 4> zero{};
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, zero.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        return id;
    }();
    return empty;
}

bool ensure_layer_channels(PaintLayer &layer, std::uint32_t channels,
                           int size) {
    if (layer.folder)
        return true;
    bool added = false;
    for (std::size_t c = 0; c < kChannelCount; ++c) {
        if ((channels >> c & 1U) == 0U || layer.tex[c] != 0)
            continue;
        layer.tex[c] = make_paint_channel_texture(size, channel_is_wide(c));
        // Cleared through a framebuffer of its own: the layer's are about
        // to be rebuilt around it.
        GLuint fbo{};
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, layer.tex[c], 0);
        const GLenum slot = GL_COLOR_ATTACHMENT0;
        glDrawBuffers(1, &slot);
        glDisable(GL_SCISSOR_TEST);
        glClearColor(0.F, 0.F, 0.F, 0.F);
        glClear(GL_COLOR_BUFFER_BIT);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteFramebuffers(1, &fbo);
        added = true;
    }
    return !added || rebuild_layer_fbos(layer);
}

// A new layer starts fully transparent, so the stack below it shows through
// until something is painted.
bool make_paint_layer(PaintLayer &layer, std::string name, int size,
                      bool lazy) {
    layer.name = std::move(name);
    const std::uint32_t wanted =
        lazy && !eager_channels() ? 1U << kChBase : kAllChannels;
    if (!ensure_layer_channels(layer, wanted, size)) {
        destroy_paint_layer(layer);
        return false;
    }
    return true;
}
void page_draw_buffers(std::size_t page) {
    static constexpr GLenum kAttachments[kPageChannels]{
        GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2,
        GL_COLOR_ATTACHMENT3, GL_COLOR_ATTACHMENT4, GL_COLOR_ATTACHMENT5,
        GL_COLOR_ATTACHMENT6};
    glDrawBuffers(static_cast<GLsizei>(page_size(page)), kAttachments);
}
GLuint make_page_fbo(const ChannelSet &tex, std::size_t page, bool clear) {
    GLuint fbo{};
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    for (std::size_t i = 0; i < page_size(page); ++i)
        glFramebufferTexture2D(GL_FRAMEBUFFER,
                               static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + i),
                               GL_TEXTURE_2D, tex[page_first(page) + i], 0);
    page_draw_buffers(page);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteFramebuffers(1, &fbo);
        return 0;
    }
    if (clear) {
        glClearColor(0.F, 0.F, 0.F, 0.F);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    return fbo;
}

void make_paint_depth_target(GLuint &fbo, GLuint &color, GLuint &depth, int w,
                             int h) {
    if (color != 0)
        glDeleteTextures(1, &color);
    if (depth != 0)
        glDeleteRenderbuffers(1, &depth);
    if (fbo != 0)
        glDeleteFramebuffers(1, &fbo);
    color = 0;
    depth = 0;
    fbo = 0;
    glGenTextures(1, &color);
    glBindTexture(GL_TEXTURE_2D, color);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, w, h, 0, GL_RED, GL_FLOAT,
                 nullptr);
    // The visibility policy reads exact texels, so no filtering.
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenRenderbuffers(1, &depth);
    glBindRenderbuffer(GL_RENDERBUFFER, depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           color, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                              GL_RENDERBUFFER, depth);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        throw std::runtime_error("paint depth framebuffer incomplete");
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

// --- deferred undo capture --------------------------------------------------

std::uint64_t
GlPaintTileBackend::begin_capture(std::span<const dcc::TileKey> keys) {
    Capture capture;
    capture.keys = keys.size();
    capture.key_list.assign(keys.begin(), keys.end());
    // Adjacent tiles on one channel row read as one rectangle, as
    // dcc::capture_tile_row_runs groups them.
    std::vector<std::size_t> order(keys.size());
    for (std::size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::ranges::sort(order, [&](std::size_t a, std::size_t b) {
        const auto &x = keys[a];
        const auto &y = keys[b];
        return std::array{x.channel, x.y, x.height, x.x, x.width} <
               std::array{y.channel, y.y, y.height, y.x, y.width};
    });
    std::size_t total = 0;
    for (std::size_t first = 0; first < order.size();) {
        Capture::Run run;
        run.rect = keys[order[first]];
        run.members.push_back(order[first]);
        std::size_t end = first + 1;
        while (end < order.size()) {
            const auto &next = keys[order[end]];
            if (next.channel != run.rect.channel || next.y != run.rect.y ||
                next.height != run.rect.height ||
                std::uint64_t{run.rect.x} + run.rect.width != next.x ||
                std::uint64_t{run.rect.width} + next.width > UINT32_MAX)
                break;
            run.rect.width += next.width;
            run.members.push_back(order[end]);
            ++end;
        }
        run.bpp = wide(run.rect) ? 8U : 4U;
        const auto *layer = resolve(run.rect);
        const std::size_t slot = run.rect.channel % kLayerSlots;
        // A layer gone, or a channel never written: its texels are zero.
        run.read =
            layer != nullptr && (slot == kMaskSlot || layer->tex[slot] != 0);
        run.offset = total;
        if (run.read)
            total += snapshot_byte_size(run.rect);
        capture.runs.push_back(std::move(run));
        first = end;
    }
    if (total > 0) {
        glGenBuffers(1, &capture.pbo);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, capture.pbo);
        glBufferData(GL_PIXEL_PACK_BUFFER, static_cast<GLsizeiptr>(total),
                     nullptr, GL_STREAM_READ);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        for (const auto &run : capture.runs) {
            if (!run.read)
                continue;
            const auto *layer = resolve(run.rect);
            const std::size_t slot = run.rect.channel % kLayerSlots;
            const std::size_t page =
                slot == kMaskSlot ? 0 : slot / kPageChannels;
            glBindFramebuffer(GL_READ_FRAMEBUFFER,
                              page_fbo(layer->fbo, layer->fbo_extra, page));
            glReadBuffer(static_cast<GLenum>(
                GL_COLOR_ATTACHMENT0 +
                (slot == kMaskSlot ? kMaskAttachment : slot % kPageChannels)));
            glReadPixels(static_cast<GLint>(run.rect.x),
                         static_cast<GLint>(run.rect.y),
                         static_cast<GLsizei>(run.rect.width),
                         static_cast<GLsizei>(run.rect.height), GL_RGBA,
                         run.bpp == 8 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE,
                         reinterpret_cast<void *>(run.offset));
        }
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        capture.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    }
    const auto ticket = next_capture_++;
    captures_.emplace(ticket, std::move(capture));
    return ticket;
}

std::vector<dcc::TileSnapshot>
GlPaintTileBackend::finish_capture(std::uint64_t ticket) {
    const auto it = captures_.find(ticket);
    if (it == captures_.end())
        throw std::logic_error("unknown paint capture");
    auto capture = std::move(it->second);
    captures_.erase(it);
    std::vector<dcc::TileSnapshot> out(capture.keys);
    const std::uint8_t *bytes = nullptr;
    if (capture.pbo != 0) {
        // By the stroke's end the reads are long done; flushing is what
        // keeps a wait from hanging on commands never sent.
        while (glClientWaitSync(capture.fence, GL_SYNC_FLUSH_COMMANDS_BIT,
                                1'000'000'000ULL) == GL_TIMEOUT_EXPIRED) {
        }
        glDeleteSync(capture.fence);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, capture.pbo);
        std::size_t total = 0;
        for (const auto &run : capture.runs)
            if (run.read)
                total = run.offset + snapshot_byte_size(run.rect);
        bytes = static_cast<const std::uint8_t *>(
            glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0,
                             static_cast<GLsizeiptr>(total), GL_MAP_READ_BIT));
    }
    for (const auto &run : capture.runs) {
        const auto stride = static_cast<std::size_t>(run.rect.width) * run.bpp;
        for (const auto index : run.members) {
            const auto &key = capture.key_list[index];
            const auto row_bytes =
                static_cast<std::size_t>(key.width) * run.bpp;
            auto &tile = out[index];
            tile.assign(row_bytes * key.height, 0);
            if (!run.read || bytes == nullptr)
                continue;
            for (std::size_t row = 0; row < key.height; ++row)
                std::copy_n(bytes + run.offset + row * stride +
                                static_cast<std::size_t>(key.x - run.rect.x) *
                                    run.bpp,
                            row_bytes, tile.data() + row * row_bytes);
        }
    }
    if (capture.pbo != 0) {
        if (bytes != nullptr)
            glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glDeleteBuffers(1, &capture.pbo);
        if (bytes == nullptr)
            throw std::runtime_error("paint undo capture could not be read");
    }
    return out;
}

bool GlPaintTileBackend::capture_ready(std::uint64_t ticket) {
    const auto it = captures_.find(ticket);
    if (it == captures_.end() || it->second.fence == nullptr)
        return true;
    const GLenum status = glClientWaitSync(it->second.fence, 0, 0);
    return status == GL_ALREADY_SIGNALED || status == GL_CONDITION_SATISFIED;
}

void GlPaintTileBackend::drop_capture(std::uint64_t ticket) noexcept {
    const auto it = captures_.find(ticket);
    if (it == captures_.end())
        return;
    if (it->second.fence != nullptr)
        glDeleteSync(it->second.fence);
    if (it->second.pbo != 0)
        glDeleteBuffers(1, &it->second.pbo);
    captures_.erase(it);
}

} // namespace formwright_viewport
