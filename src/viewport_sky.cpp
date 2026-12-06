// The world graph drawn per pixel behind Rendered shading: the graph as a
// fragment shader (dcc::world::shader), so clouds, the moon and stars are
// as sharp as the screen and follow the camera live. The panorama still
// lights the meshes; this is what the camera sees past them. It shows
// through the same exposure and view transform as an F12 render.

#include "viewport_app.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace formwright_viewport {

namespace {

constexpr GLint kUnitSkyPerm = 11;
constexpr GLint kUnitSkyBaked = 12; // and up, one a baked node
constexpr std::size_t kMaxBaked = 3;
constexpr std::uint32_t kBakedWidth = 2048;
// Pixels the sky is marched at: few while the view moves, more once it
// settles, then the same image until something changes. Cloud is soft, so
// even the settled image can be below the screen's size on a large one.
constexpr double kMovingPixels = 6e5, kSettledPixels = 2.5e6;

std::uint64_t mix_key(std::uint64_t key, float v) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof bits);
    return (key ^ bits) * 1099511628211ULL;
}

std::array<int, 2> scaled(int width, int height, double pixels) {
    const double s = std::min(
        1.0,
        std::sqrt(pixels / std::max(1.0, static_cast<double>(width) *
                                             static_cast<double>(height))));
    return {std::max(1, static_cast<int>(width * s)),
            std::max(1, static_cast<int>(height * s))};
}

constexpr auto kSkyVertex = R"(#version 330 core
void main() {
  // One triangle over the screen.
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

// The marched image stretched over the screen.
constexpr auto kSkyShow = R"(#version 330 core
uniform sampler2D sky;
uniform vec2 screen;
out vec4 color;
void main() { color = vec4(texture(sky, gl_FragCoord.xy / screen).rgb, 0.0); }
)";

// The camera's ray through each pixel, the world along it, and the display
// transform. The AgX and filmic fits mirror gpu_trace_resolve.cpp.
constexpr auto kSkyMain = R"(
uniform vec3 camera_pos;
uniform vec3 camera_target;
uniform float aspect;
uniform float view_half;
uniform int ortho;
uniform vec2 screen;
uniform vec2 view_shift; // Viewport::view_shift: the view centre, off axis
uniform float turn;      // the World's rotation, radians
uniform float strength;  // the World's strength times the exposure
uniform int tone_map;    // 0 standard, 1 filmic, 2 AgX
out vec4 color;

vec2 equirect_uv(vec3 world_dir) {
  vec3 d = normalize(vec3(world_dir.x, -world_dir.z, world_dir.y));
  float phi = atan(d.y, d.x);
  if (phi < 0.0) phi += 6.28318530718;
  float theta = acos(clamp(d.z, -1.0, 1.0));
  return vec2(phi * 0.159154943, theta * 0.318309886);
}
vec3 srgb(vec3 c) { return pow(clamp(c, 0.0, 1.0), vec3(1.0 / 2.2)); }
vec3 aces(vec3 x) {
  vec3 v = max(x, 0.0) * 0.6;
  return clamp((v * (2.51 * v + 0.03)) / (v * (2.43 * v + 0.59) + 0.14),
               0.0, 1.0);
}
float agx_curve(float v) {
  const float kMinEv = -12.47393, kMaxEv = 4.026069;
  float l = clamp(log2(max(v, 1e-10)), kMinEv, kMaxEv);
  float x = (l - kMinEv) / (kMaxEv - kMinEv);
  float x2 = x * x, x4 = x2 * x2;
  return 15.5 * x4 * x2 - 40.14 * x4 * x + 31.96 * x4 - 6.868 * x2 * x +
         0.4298 * x2 + 0.1191 * x - 0.00232;
}
vec3 agx(vec3 c) {
  mat3 inset = mat3(0.842479062, 0.0423282423, 0.0423756549,
                    0.0784336, 0.878468636, 0.0784336,
                    0.0792237451, 0.0791661275, 0.879142974);
  mat3 outset = mat3(1.19687900512, -0.0528968517, -0.0529716355,
                     -0.0980208811, 1.15190312990, -0.0980434501,
                     -0.0990297441, -0.0989611768, 1.15107367264);
  vec3 i = inset * max(c, 0.0);
  vec3 look = vec3(agx_curve(i.x), agx_curve(i.y), agx_curve(i.z));
  return clamp(outset * look, 0.0, 1.0);
}
)";

constexpr auto kSkyEntry = R"(
void main() {
  vec2 ndc = gl_FragCoord.xy / screen * 2.0 - 1.0 - view_shift;
  vec3 f = normalize(camera_target - camera_pos);
  vec3 up = abs(f.y) > 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
  vec3 s = normalize(cross(f, up));
  vec3 u = cross(s, f);
  float t = tan(max(view_half, 0.01));
  vec3 d = ortho == 1 ? f
                      : normalize(f + s * (ndc.x * t * aspect) +
                                  u * (ndc.y * t));
  // Turned as the panorama's columns are shifted (viewport_world.cpp).
  float c = cos(turn), sn = sin(turn);
  d = vec3(d.x * c - d.z * sn, d.y, d.z * c + d.x * sn);
  float pixel = 2.0 * t / screen.y;
  // Interleaved gradient noise: the cloud march's start, per pixel.
  float jitter = fract(52.9829189 * fract(dot(gl_FragCoord.xy,
                                               vec2(0.06711056, 0.00583715))));
  // A camera ray: the sky behind the scene, as a Light Path sees it.
  vec3 light = world_radiance(d, pixel, jitter, 1.0) * strength;
  vec3 shown = tone_map == 1 ? srgb(aces(light))
             : (tone_map == 2 ? agx(light) : srgb(light));
  // Alpha 0: the frame's alpha is the selection mask, empty here.
  color = vec4(shown, 0.0);
}
)";

// The world as an equirect panorama in the probe layout, linear: what the
// meshes are lit by and the path tracer reads, from the same shader the
// view draws. `bake_camera` is 1 for the panorama camera rays see instead
// (a graph whose Light Path tells them apart).
constexpr auto kBakeEntry = R"(
uniform float bake_camera;
uniform int camera_projection;
uniform vec3 camera_forward, camera_right, camera_up;
uniform float camera_half_height, camera_turn, camera_strength;
uniform int camera_ortho;
vec3 camera_direction(vec2 pixel) {
  vec2 ndc = pixel / screen * 2.0 - 1.0;
  vec3 d = camera_ortho == 1 ? camera_forward
    : normalize(camera_forward
                + camera_right * (ndc.x * camera_half_height
                                  * screen.x / screen.y)
                + camera_up * (ndc.y * camera_half_height));
  float c = cos(camera_turn), s = sin(camera_turn);
  return vec3(d.x * c - d.z * s, d.y, d.z * c + d.x * s);
}
void main() {
  if (camera_projection == 1) {
    // Integrate the procedural background at camera resolution, in linear
    // light. No equirectangular resampling or display transform intervenes.
    vec3 light = vec3(0.0);
    float pixel = 2.0 * camera_half_height / screen.y;
    for (int i = 0; i < 4; ++i) {
      vec2 p = gl_FragCoord.xy + vec2((i % 2 == 0 ? -0.25 : 0.25),
                                               (i < 2 ? -0.25 : 0.25));
      light += world_radiance(camera_direction(p), pixel, 0.5, 1.0);
    }
    color = vec4(light * (0.25 * camera_strength), 1.0);
    return;
  }
  // Row 0 of the panorama, the zenith, is the top of the image.
  float phi = gl_FragCoord.x * 6.28318530718 / screen.x;
  float theta = (screen.y - gl_FragCoord.y) * 3.14159265 / screen.y;
  float st = sin(theta);
  vec3 probe = vec3(st * cos(phi), st * sin(phi), cos(theta));
  vec3 d = vec3(probe.x, probe.z, -probe.y);
  float jitter = fract(52.9829189 * fract(dot(gl_FragCoord.xy,
                                               vec2(0.06711056, 0.00583715))));
  color = vec4(world_radiance(d, 3.14159265 / screen.y, jitter, bake_camera),
               1.0);
}
)";

GLuint float_texture(std::uint32_t width, std::uint32_t height, GLenum format,
                     const float *data, bool smooth) {
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    const GLint internal = format == GL_RED ? GL_R32F : GL_RGB32F;
    glTexImage2D(GL_TEXTURE_2D, 0, internal, static_cast<GLsizei>(width),
                 static_cast<GLsizei>(height), 0, format, GL_FLOAT, data);
    const GLint filter = smooth ? GL_LINEAR : GL_NEAREST;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return tex;
}

} // namespace

void Viewport::release_world_sky() {
    if (world_sky.program != 0)
        glDeleteProgram(world_sky.program);
    if (world_sky.bake != 0)
        glDeleteProgram(world_sky.bake);
    world_sky.bake = 0;
    if (world_sky.perm != 0)
        glDeleteTextures(1, &world_sky.perm);
    if (!world_sky.baked.empty())
        glDeleteTextures(static_cast<GLsizei>(world_sky.baked.size()),
                         world_sky.baked.data());
    world_sky.program = 0;
    world_sky.perm = 0;
    world_sky.baked.clear();
    world_sky.graph.reset();
    world_sky.source.clear();
    world_sky.key = 0;
}

// The graph's program and textures. A graph that differs only in its
// values keeps the program and uploads them; anything else builds anew.
bool Viewport::build_world_sky() {
    if (world_sky.graph == world_graph)
        return world_sky.program != 0;
    if (!world_graph) {
        release_world_sky();
        return false;
    }
    auto made = dcc::world::shader(*world_graph);
    if (world_sky.program != 0 && made.source == world_sky.source &&
        made.baked.empty()) {
        world_sky.graph = world_graph;
        world_sky.values = std::move(made.values);
        if (made.perm != world_sky.perm_data) {
            glBindTexture(GL_TEXTURE_2D, world_sky.perm);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256,
                            static_cast<GLsizei>(made.perm_rows), GL_RED,
                            GL_FLOAT, made.perm.data());
            world_sky.perm_data = std::move(made.perm);
        }
        world_sky.key = 0;
        return true;
    }
    release_world_sky();
    world_sky.graph = world_graph;
    world_sky.error.clear();
    try {
        if (made.baked.size() > kMaxBaked)
            throw std::runtime_error("more than three image, skybox or "
                                     "lightning nodes");
        const std::string fs = std::string("#version 330 core\n") + kSkyMain +
                               made.source + kSkyEntry;
        world_sky.program = link_program(kSkyVertex, fs.c_str(), false);
        const std::string bake = std::string("#version 330 core\n") +
                                 kSkyMain + made.source + kBakeEntry;
        world_sky.bake = link_program(kSkyVertex, bake.c_str(), false);
        world_sky.perm = float_texture(256, made.perm_rows, GL_RED,
                                       made.perm.data(), false);
        world_sky.source = made.source;
        world_sky.values = made.values;
        world_sky.perm_data = made.perm;
        for (const auto node : made.baked) {
            const auto rgb = dcc::world::bake(*world_graph, node, kBakedWidth,
                                              kBakedWidth / 2);
            world_sky.baked.push_back(float_texture(
                kBakedWidth, kBakedWidth / 2, GL_RGB, rgb.data(), true));
        }
    } catch (const std::exception &e) {
        world_sky.error = e.what();
        say_error(std::string("World shader: ") + e.what());
        if (world_sky.program != 0)
            glDeleteProgram(world_sky.program);
        world_sky.program = 0;
        return false;
    }
    if (world_sky.vao == 0)
        glGenVertexArrays(1, &world_sky.vao);
    return true;
}

void Viewport::draw_world_sky(int width, int height, dcc::Vec3 eye,
                              dcc::Vec3 look_at, bool orthographic) {
    if (!build_world_sky())
        return;
    auto key = static_cast<std::uint64_t>(
        reinterpret_cast<std::uintptr_t>(world_sky.graph.get()));
    for (const float v :
         {eye.x, eye.y, eye.z, look_at.x, look_at.y, look_at.z, view_half,
          orthographic ? 1.F : 0.F, static_cast<float>(width),
          static_cast<float>(height), world_rotation, world_strength,
          trace_exposure, static_cast<float>(trace_tone_map), view_shift[0],
          view_shift[1]})
        key = mix_key(key, v);
    GLint target_fbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &target_fbo);
    if (key != world_sky.key) {
        march_world_sky(scaled(width, height, kMovingPixels), eye, look_at,
                        orthographic, width, height);
        world_sky.key = key;
        world_sky.settled =
            world_sky.size == scaled(width, height, kSettledPixels);
    } else if (!world_sky.settled) {
        march_world_sky(scaled(width, height, kSettledPixels), eye, look_at,
                        orthographic, width, height);
        world_sky.settled = true;
    }
    // Drawn, not blitted: the frame may be multisampled, which a scaling
    // blit cannot write.
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(target_fbo));
    glViewport(0, 0, width, height);
    if (world_sky.show == 0)
        world_sky.show = link_program(kSkyVertex, kSkyShow, false);
    glUseProgram(world_sky.show);
    glUniform1i(glGetUniformLocation(world_sky.show, "sky"), kUnitSkyPerm);
    glUniform2f(glGetUniformLocation(world_sky.show, "screen"),
                static_cast<float>(width), static_cast<float>(height));
    glActiveTexture(texture_unit(kUnitSkyPerm));
    glBindTexture(GL_TEXTURE_2D, world_sky.tex);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    glBindVertexArray(world_sky.vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    glActiveTexture(GL_TEXTURE0);
}

// The values, the noise table and the baked nodes, for either program.
void Viewport::bind_world_sky(GLuint p) {
    glUniform1fv(glGetUniformLocation(p, "wp"),
                 static_cast<GLsizei>(world_sky.values.size()),
                 world_sky.values.data());
    glUniform1i(glGetUniformLocation(p, "world_perm"), kUnitSkyPerm);
    glActiveTexture(texture_unit(kUnitSkyPerm));
    glBindTexture(GL_TEXTURE_2D, world_sky.perm);
    for (std::size_t i = 0; i < world_sky.baked.size(); ++i) {
        const auto unit = kUnitSkyBaked + static_cast<GLint>(i);
        glUniform1i(glGetUniformLocation(
                        p, ("world_baked" + std::to_string(i)).c_str()),
                    unit);
        glActiveTexture(texture_unit(unit));
        glBindTexture(GL_TEXTURE_2D, world_sky.baked[i]);
    }
}

std::vector<float> Viewport::bake_world_sky(std::uint32_t width,
                                            std::uint32_t height, bool camera,
                                            const dcc::TraceCamera *view) {
    if (!build_world_sky() || world_sky.bake == 0)
        return {};
    // Called mid-frame, after the meshes' program is set up: whatever this
    // binds is put back, or the meshes are drawn with the sky's shader.
    GLint previous = 0, program = 0, vertex_array = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous);
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vertex_array);
    const GLboolean blend = glIsEnabled(GL_BLEND);
    GLint viewport[4]{};
    glGetIntegerv(GL_VIEWPORT, viewport);
    GLuint tex = 0, fbo = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, static_cast<GLsizei>(width),
                 static_cast<GLsizei>(height), 0, GL_RGBA, GL_FLOAT, nullptr);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           tex, 0);
    glViewport(0, 0, static_cast<GLsizei>(width),
               static_cast<GLsizei>(height));
    glUseProgram(world_sky.bake);
    glUniform2f(glGetUniformLocation(world_sky.bake, "screen"),
                static_cast<float>(width), static_cast<float>(height));
    glUniform1f(glGetUniformLocation(world_sky.bake, "bake_camera"),
                camera ? 1.F : 0.F);
    glUniform1i(glGetUniformLocation(world_sky.bake, "camera_projection"),
                view ? 1 : 0);
    if (view) {
        const auto forward = normalize(view->forward);
        const auto right = normalize(cross(forward, view->up));
        const auto up = cross(right, forward);
        const auto vector = [&](const char *name, dcc::Vec3 v) {
            glUniform3f(glGetUniformLocation(world_sky.bake, name), v.x, v.y,
                        v.z);
        };
        vector("camera_forward", forward);
        vector("camera_right", right);
        vector("camera_up", up);
        glUniform1f(
            glGetUniformLocation(world_sky.bake, "camera_half_height"),
            std::tan(std::clamp(view->vertical_fov, 1e-3F, 3.1F) * 0.5F));
        glUniform1f(glGetUniformLocation(world_sky.bake, "camera_turn"),
                    world_rotation * 0.0174532925F);
        glUniform1f(glGetUniformLocation(world_sky.bake, "camera_strength"),
                    world_strength);
        glUniform1i(glGetUniformLocation(world_sky.bake, "camera_ortho"),
                    view->orthographic ? 1 : 0);
    }
    bind_world_sky(world_sky.bake);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDepthMask(GL_FALSE);
    glBindVertexArray(world_sky.vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    std::vector<float> rgba(static_cast<std::size_t>(width) * height * 4);
    glReadPixels(0, 0, static_cast<GLsizei>(width),
                 static_cast<GLsizei>(height), GL_RGBA, GL_FLOAT, rgba.data());
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previous));
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glUseProgram(static_cast<GLuint>(program));
    glBindVertexArray(static_cast<GLuint>(vertex_array));
    if (blend == GL_TRUE)
        glEnable(GL_BLEND);
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(1, &tex);
    glActiveTexture(GL_TEXTURE0);
    // GL rows run bottom-up; the panorama's top-down, three floats a texel.
    std::vector<float> rgb(static_cast<std::size_t>(width) * height * 3);
    for (std::uint32_t y = 0; y < height; ++y)
        for (std::uint32_t x = 0; x < width; ++x) {
            const auto from =
                (static_cast<std::size_t>(height - 1 - y) * width + x) * 4;
            const auto to = (static_cast<std::size_t>(y) * width + x) * 3;
            for (std::size_t c = 0; c < 3; ++c)
                rgb[to + c] = std::max(rgba[from + c], 0.F);
        }
    return rgb;
}

std::shared_ptr<const dcc::TraceEnvironment>
Viewport::camera_world_sky(const dcc::TraceCamera &camera, std::uint32_t width,
                           std::uint32_t height) {
    if (!world_background || resolved_world() != WorldSource::graph)
        return {};
    auto rgb = bake_world_sky(width, height, true, &camera);
    if (rgb.empty())
        return {}; // The ordinary background panorama remains the fallback.
    return std::make_shared<const dcc::TraceEnvironment>(
        dcc::TraceEnvironment{width, height, std::move(rgb)});
}

// The sky at `size` into world_sky's image, for a screen of width by height.
void Viewport::march_world_sky(std::array<int, 2> size, dcc::Vec3 eye,
                               dcc::Vec3 look_at, bool orthographic, int width,
                               int height) {
    if (world_sky.fbo == 0) {
        glGenFramebuffers(1, &world_sky.fbo);
        glGenTextures(1, &world_sky.tex);
    }
    if (size != world_sky.size) {
        glBindTexture(GL_TEXTURE_2D, world_sky.tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, size[0], size[1], 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glBindFramebuffer(GL_FRAMEBUFFER, world_sky.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, world_sky.tex, 0);
        world_sky.size = size;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, world_sky.fbo);
    glViewport(0, 0, size[0], size[1]);
    const GLuint p = world_sky.program;
    glUseProgram(p);
    glUniform3f(glGetUniformLocation(p, "camera_pos"), eye.x, eye.y, eye.z);
    glUniform3f(glGetUniformLocation(p, "camera_target"), look_at.x, look_at.y,
                look_at.z);
    glUniform1f(glGetUniformLocation(p, "aspect"),
                static_cast<float>(width) / static_cast<float>(height));
    glUniform1f(glGetUniformLocation(p, "view_half"), view_half);
    glUniform2f(glGetUniformLocation(p, "view_shift"), view_shift[0],
                view_shift[1]);
    glUniform1i(glGetUniformLocation(p, "ortho"), orthographic ? 1 : 0);
    glUniform2f(glGetUniformLocation(p, "screen"), static_cast<float>(size[0]),
                static_cast<float>(size[1]));
    glUniform1f(glGetUniformLocation(p, "turn"),
                world_rotation * 0.0174532925F);
    glUniform1f(glGetUniformLocation(p, "strength"),
                world_strength * std::exp2(trace_exposure));
    glUniform1i(glGetUniformLocation(p, "tone_map"),
                static_cast<int>(trace_tone_map));
    bind_world_sky(p);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glBindVertexArray(world_sky.vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    glActiveTexture(GL_TEXTURE0);
}

} // namespace formwright_viewport
