// See gpu_trace_resolve.hpp. Each shader mirrors a function of
// src/path_trace_display.cpp; the constants are the same ones.

#include "gpu_trace_resolve.hpp"
#include "crash_log.hpp"

#include <algorithm>
#include <cmath>

namespace formwright_gpu {
namespace {

constexpr const char *kVertexShader = R"GLSL(#version 330 core
void main() {
  vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)GLSL";

#define FORMWRIGHT_RESOLVE_COMMON                                               \
    "#version 330 core\n"                                                     \
    "float lum(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }\n"    \
    "bool solid(vec3 n) { return n != vec3(0.0); }\n"                         \
    "uniform usampler2D t_sampling; uniform int u_adaptive;\n"                \
    "float sample_inv(ivec2 p,float base) { if(u_adaptive==0) return base;\n" \
    "p.y=textureSize(t_sampling,0).y-1-p.y; uint "                            \
    "n=texelFetch(t_sampling,p,0).r;\n"                                       \
    "return n==0u ? base : 1.0/float(n); }\n"

// prepare_pixel: demodulated illumination, its variance, and the guides.
constexpr const char *kPrepareShader = FORMWRIGHT_RESOLVE_COMMON R"GLSL(
uniform sampler2D t_color;
uniform sampler2D t_albedo;
uniform sampler2D t_normal;
uniform float u_inv;
layout(location = 0) out vec4 o_illum;  // illumination, variance
layout(location = 1) out vec4 o_guide;  // normal (zero off-surface), depth
layout(location = 2) out vec4 o_albedo; // albedo, coverage
const float kAlbedoFloor = 0.02;
void main() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  float inv=sample_inv(p,u_inv);
  vec4 c = texelFetch(t_color, p, 0);
  vec4 a = texelFetch(t_albedo, p, 0);
  vec4 n = texelFetch(t_normal, p, 0);
  vec3 color = c.rgb * inv;
  float cover = c.a * inv;
  vec3 albedo = max(a.rgb * inv, vec3(kAlbedoFloor));
  vec3 nn = n.rgb * inv;
  float l = lum(color);
  float variance = max(n.a * inv - l * l, 0.0) * inv;
  float albedo_lum = max(lum(albedo), kAlbedoFloor);
  o_illum = vec4(color / albedo, variance / (albedo_lum * albedo_lum));
  bool edge = !(length(nn) > 0.9 && cover > 0.999);
  o_guide = vec4(edge ? vec3(0.0) : normalize(nn),
                 cover > 0.0 ? a.a * inv / cover : 0.0);
  o_albedo = vec4(albedo, cover);
}
)GLSL";

// estimate_variance: below 16 samples, blend in the spread of luminance
// among similar neighbours.
constexpr const char *kVarianceShader = FORMWRIGHT_RESOLVE_COMMON R"GLSL(
uniform sampler2D t_illum;
uniform sampler2D t_guide;
uniform float u_temporal;
uniform ivec2 u_size;
out vec4 o_illum;
void main() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  vec4 il = texelFetch(t_illum, p, 0);
  vec3 np = texelFetch(t_guide, p, 0).xyz;
  float spatial = 0.0;
  if (solid(np)) {
    float sum = 0.0, sum_sq = 0.0, count = 0.0;
    for (int dy = -2; dy <= 2; ++dy)
      for (int dx = -2; dx <= 2; ++dx) {
        ivec2 q = p + ivec2(dx, dy);
        if (q.x < 0 || q.y < 0 || q.x >= u_size.x || q.y >= u_size.y)
          continue;
        vec3 nq = texelFetch(t_guide, q, 0).xyz;
        if (!solid(nq) || dot(np, nq) < 0.9) continue;
        float l = lum(texelFetch(t_illum, q, 0).rgb);
        sum += l;
        sum_sq += l * l;
        count += 1.0;
      }
    if (count >= 2.0) {
      float mean = sum / count;
      spatial = max(sum_sq / count - mean * mean, 0.0);
    }
  }
  o_illum = vec4(il.rgb, u_temporal * il.a + (1.0 - u_temporal) * spatial);
}
)GLSL";

// filter_pixel: one a-trous iteration.
constexpr const char *kAtrousShader = FORMWRIGHT_RESOLVE_COMMON R"GLSL(
uniform sampler2D t_illum;
uniform sampler2D t_guide;
uniform int u_step;
uniform float u_strength;
uniform ivec2 u_size;
out vec4 o_illum;
const float kNormalPower = 64.0;
const float kDepthTolerance = 0.03;
const float kLuminanceSigma = 4.0;
float kernel(int i) {
  return i == 0 || i == 4 ? 1.0 / 16.0 : (i == 2 ? 3.0 / 8.0 : 1.0 / 4.0);
}
void main() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  vec4 ip = texelFetch(t_illum, p, 0);
  vec4 gp = texelFetch(t_guide, p, 0);
  if (!solid(gp.xyz)) {
    o_illum = ip;
    return;
  }
  float sigma = u_strength * kLuminanceSigma * sqrt(ip.a) + 1e-6;
  float lp = lum(ip.rgb);
  vec3 sum = vec3(0.0);
  float weight_sum = 0.0, variance_sum = 0.0;
  for (int dy = -2; dy <= 2; ++dy)
    for (int dx = -2; dx <= 2; ++dx) {
      ivec2 q = p + ivec2(dx, dy) * u_step;
      if (q.x < 0 || q.y < 0 || q.x >= u_size.x || q.y >= u_size.y)
        continue;
      vec4 iq = texelFetch(t_illum, q, 0);
      float w = kernel(dx + 2) * kernel(dy + 2);
      if (q != p) {
        vec4 gq = texelFetch(t_guide, q, 0);
        if (!solid(gq.xyz)) {
          w = 0.0;
        } else {
          float wn = pow(max(dot(gp.xyz, gq.xyz), 0.0), kNormalPower);
          float wz = exp(-abs(gp.w - gq.w) /
                         (kDepthTolerance * gp.w * float(u_step) + 1e-6));
          w *= wn * wz * exp(-abs(lp - lum(iq.rgb)) / sigma);
        }
      }
      sum += iq.rgb * w;
      weight_sum += w;
      variance_sum += w * w * iq.a;
    }
  o_illum = vec4(sum / weight_sum, variance_sum / (weight_sum * weight_sum));
}
)GLSL";

// resolve_trace_film's last loop and trace_tone_map. Written top row first,
// the order a CPU image is uploaded in.
constexpr const char *kFinalShader = FORMWRIGHT_RESOLVE_COMMON R"GLSL(
uniform sampler2D t_illum;
uniform sampler2D t_albedo;
uniform sampler2D t_color;
uniform int u_denoise;
uniform float u_inv;
uniform float u_scale;
uniform int u_tone_map; // 0 standard, 1 filmic, 2 AgX
uniform vec3 u_background;
uniform int u_height;
out vec4 o_color;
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
void main() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  p.y = u_height - 1 - p.y;
  vec3 linear;
  float cover;
  if (u_denoise == 1) {
    vec4 a = texelFetch(t_albedo, p, 0);
    linear = texelFetch(t_illum, p, 0).rgb * a.rgb;
    cover = a.a;
  } else {
    vec4 c = texelFetch(t_color, p, 0) * sample_inv(p,u_inv);
    linear = c.rgb;
    cover = c.a;
  }
  cover = clamp(cover, 0.0, 1.0);
  vec3 c = cover > 0.0 ? linear * (u_scale / cover) : vec3(0.0);
  vec3 toned = u_tone_map == 1 ? srgb(aces(c)) : (u_tone_map == 2 ? agx(c)
                                                                  : srgb(c));
  o_color = vec4(clamp(toned * cover + u_background * (1.0 - cover), 0.0, 1.0),
                 1.0);
}
)GLSL";

#undef FORMWRIGHT_RESOLVE_COMMON

GLuint compile(GLenum type, const char *source, std::string &error) {
    const GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok == GL_TRUE)
        return shader;
    GLint length = 0;
    glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
    std::string log(static_cast<std::size_t>(std::max(length, 1)), '\0');
    glGetShaderInfoLog(shader, length, nullptr, log.data());
    error = "GPU resolve shader: " + log;
    glDeleteShader(shader);
    return 0;
}

GLuint program(const char *fragment, std::string &error) {
    const GLuint vs = compile(GL_VERTEX_SHADER, kVertexShader, error);
    if (vs == 0)
        return 0;
    const GLuint fs = compile(GL_FRAGMENT_SHADER, fragment, error);
    if (fs == 0) {
        glDeleteShader(vs);
        return 0;
    }
    const GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glLinkProgram(p);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (ok == GL_TRUE)
        return p;
    GLint length = 0;
    glGetProgramiv(p, GL_INFO_LOG_LENGTH, &length);
    std::string log(static_cast<std::size_t>(std::max(length, 1)), '\0');
    glGetProgramInfoLog(p, length, nullptr, log.data());
    error = "GPU resolve link: " + log;
    glDeleteProgram(p);
    return 0;
}

GLuint make_texture(GLenum format, std::uint32_t width, std::uint32_t height,
                    GLint filter) {
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    const bool bytes = format == GL_RGBA8;
    glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(format),
                 static_cast<GLsizei>(width), static_cast<GLsizei>(height), 0,
                 GL_RGBA, bytes ? GL_UNSIGNED_BYTE : GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return texture;
}

void bind(GLuint prog, const char *name, int unit, GLuint texture) {
    glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(unit));
    glBindTexture(GL_TEXTURE_2D, texture);
    glUniform1i(glGetUniformLocation(prog, name), unit);
}

} // namespace

GpuResolve::~GpuResolve() {
    release_targets();
    for (const GLuint p : {prepare_, variance_, atrous_, final_})
        if (p != 0)
            glDeleteProgram(p);
    if (vao_ != 0)
        glDeleteVertexArrays(1, &vao_);
}

bool GpuResolve::init(std::string &error) {
    if (final_ != 0)
        return true;
    prepare_ = program(kPrepareShader, error);
    variance_ = prepare_ ? program(kVarianceShader, error) : 0;
    atrous_ = variance_ ? program(kAtrousShader, error) : 0;
    final_ = atrous_ ? program(kFinalShader, error) : 0;
    if (final_ == 0)
        return false;
    glGenVertexArrays(1, &vao_);
    return true;
}

void GpuResolve::release_targets() {
    for (GLuint *t :
         {&illumination_[0], &illumination_[1], &guide_, &albedo_, &output_})
        if (*t != 0) {
            glDeleteTextures(1, t);
            *t = 0;
        }
    if (fbo_ != 0)
        glDeleteFramebuffers(1, &fbo_);
    fbo_ = 0;
    width_ = height_ = 0;
}

void GpuResolve::ensure_targets(std::uint32_t width, std::uint32_t height) {
    if (fbo_ != 0 && width == width_ && height == height_)
        return;
    release_targets();
    glGenFramebuffers(1, &fbo_);
    for (auto &t : illumination_)
        t = make_texture(GL_RGBA32F, width, height, GL_NEAREST);
    guide_ = make_texture(GL_RGBA32F, width, height, GL_NEAREST);
    albedo_ = make_texture(GL_RGBA32F, width, height, GL_NEAREST);
    output_ = make_texture(GL_RGBA8, width, height, GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, 0);
    width_ = width;
    height_ = height;
}

// NOLINTNEXTLINE(readability-function-size)
GLuint GpuResolve::resolve(const GpuTracer &tracer,
                           const dcc::TraceDisplay &display,
                           dcc::Vec3 background, int viewport_width,
                           int viewport_height) {
    if (final_ == 0 || tracer.width() == 0)
        return 0;
    formwright_crash::step("GPU trace: resolve");
    ensure_targets(tracer.width(), tracer.height());
    const auto targets = tracer.targets();
    const float inv =
        1.F / static_cast<float>(std::max<std::uint32_t>(tracer.samples(), 1));
    const auto w = static_cast<GLint>(width_), h = static_cast<GLint>(height_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glViewport(0, 0, w, h);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDepthMask(GL_FALSE);
    glBindVertexArray(vao_);
    const auto attach = [&](GLuint texture, int slot) {
        glFramebufferTexture2D(
            GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + static_cast<GLenum>(slot),
            GL_TEXTURE_2D, texture, 0);
    };
    const auto single = [&](GLuint texture) {
        attach(texture, 0);
        attach(0, 1);
        attach(0, 2);
        const GLenum buffer = GL_COLOR_ATTACHMENT0;
        glDrawBuffers(1, &buffer);
    };
    const bool denoise = display.denoiser == dcc::TraceDenoiser::edge_aware;
    int current = 0;
    if (denoise) {
        attach(illumination_[0], 0);
        attach(guide_, 1);
        attach(albedo_, 2);
        const std::array<GLenum, 3> buffers{
            GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2};
        glDrawBuffers(3, buffers.data());
        glUseProgram(prepare_);
        bind(prepare_, "t_color", 0, targets[0]);
        bind(prepare_, "t_albedo", 1, targets[1]);
        bind(prepare_, "t_normal", 2, targets[2]);
        bind(prepare_, "t_sampling", 3, tracer.sampling_texture());
        glUniform1i(glGetUniformLocation(prepare_, "u_adaptive"),
                    tracer.adaptive() ? 1 : 0);
        glUniform1f(glGetUniformLocation(prepare_, "u_inv"), inv);
        glDrawArrays(GL_TRIANGLES, 0, 3);

        constexpr float kSpatialSamples = 16.F;
        const float temporal = std::min(
            static_cast<float>(tracer.samples()) / kSpatialSamples, 1.F);
        if (temporal < 1.F) {
            single(illumination_[1]);
            glUseProgram(variance_);
            bind(variance_, "t_illum", 0, illumination_[0]);
            bind(variance_, "t_guide", 1, guide_);
            glUniform1f(glGetUniformLocation(variance_, "u_temporal"),
                        temporal);
            glUniform2i(glGetUniformLocation(variance_, "u_size"), w, h);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            current = 1;
        }
        constexpr int kIterations = 5;
        glUseProgram(atrous_);
        glUniform2i(glGetUniformLocation(atrous_, "u_size"), w, h);
        glUniform1f(glGetUniformLocation(atrous_, "u_strength"),
                    std::max(display.denoise_strength, 1e-3F));
        for (int i = 0; i < kIterations; ++i) {
            single(illumination_[static_cast<std::size_t>(1 - current)]);
            bind(atrous_, "t_illum", 0,
                 illumination_[static_cast<std::size_t>(current)]);
            bind(atrous_, "t_guide", 1, guide_);
            glUniform1i(glGetUniformLocation(atrous_, "u_step"), 1 << i);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            current = 1 - current;
        }
    }
    single(output_);
    glUseProgram(final_);
    bind(final_, "t_illum", 0,
         illumination_[static_cast<std::size_t>(current)]);
    bind(final_, "t_albedo", 1, albedo_);
    bind(final_, "t_color", 2, targets[0]);
    bind(final_, "t_sampling", 3, tracer.sampling_texture());
    glUniform1i(glGetUniformLocation(final_, "u_adaptive"),
                tracer.adaptive() ? 1 : 0);
    glUniform1i(glGetUniformLocation(final_, "u_denoise"), denoise ? 1 : 0);
    glUniform1f(glGetUniformLocation(final_, "u_inv"), inv);
    glUniform1f(glGetUniformLocation(final_, "u_scale"),
                std::exp2(display.exposure));
    glUniform1i(glGetUniformLocation(final_, "u_tone_map"),
                static_cast<GLint>(display.tone_map));
    glUniform3f(glGetUniformLocation(final_, "u_background"), background.x,
                background.y, background.z);
    glUniform1i(glGetUniformLocation(final_, "u_height"), h);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    glBindVertexArray(0);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    glActiveTexture(GL_TEXTURE0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, viewport_width, viewport_height);
    return output_;
}

} // namespace formwright_gpu
