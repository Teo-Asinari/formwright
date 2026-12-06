#include "gpu_trace_adaptive.hpp"
#include <algorithm>
#include <stdexcept>
#include <string>

namespace formwright_gpu {
namespace {
void check_error(const char *step) {
    const auto error = glGetError();
    if (error != GL_NO_ERROR)
        throw std::runtime_error(std::string("Adaptive sampling ") + step +
                                 ": GL error " + std::to_string(error));
}
constexpr auto kVertex = R"GLSL(#version 330 core
void main() {
  vec2 p=vec2(float((gl_VertexID<<1)&2),float(gl_VertexID&2));
  gl_Position=vec4(p*2.0-1.0,0.0,1.0);
}
)GLSL";
constexpr auto kFragment = R"GLSL(#version 330 core
uniform sampler2D t_color,t_normal,t_previous;
uniform usampler2D t_mask,t_candidates;
uniform int u_mode,u_samples,u_min;
uniform float u_threshold;
layout(location=0) out uint o_mask;
layout(location=1) out vec4 o_previous;
void main() {
  ivec2 p=ivec2(gl_FragCoord.xy),size=textureSize(t_mask,0);
  uint stopped=texelFetch(t_mask,p,0).r;
  if(u_mode==2) { if(stopped!=0u) discard; o_mask=0u; return; }
  vec4 prev=texelFetch(t_previous,p,0);
  ivec2 film=ivec2(p.x,size.y-1-p.y);
  vec4 c=texelFetch(t_color,film,0);
  if(u_mode==0) {
    if(stopped!=0u) { o_mask=1u; return; }
    bool settled=u_samples>=u_min;
    float count=float(u_samples), inv=1.0/count;
    float lum=dot(c.rgb,vec3(0.2126,0.7152,0.0722))*inv;
    float square=texelFetch(t_normal,film,0).a*inv;
    float error=sqrt(max(square-lum*lum,0.0)/(count-1.0));
    float alpha=clamp(c.a*inv,0.0,1.0);
    float coverage=sqrt(alpha*(1.0-alpha)/(count-1.0));
    settled=settled && !isnan(error) && !isinf(error) &&
      error<=u_threshold*max(0.1,abs(lum)) && coverage<=u_threshold;
    vec3 mean=c.rgb*inv;
    vec3 drift=abs((c.rgb-prev.rgb)/8.0-mean)*sqrt(8.0/count);
    settled=settled && !any(isnan(drift)) && !any(isinf(drift)) &&
      all(lessThanEqual(drift,u_threshold*max(vec3(0.1),abs(mean))));
    o_mask=settled ? 1u : 0u;
    return;
  }
  if(stopped!=0u) { o_mask=stopped; o_previous=prev; return; }
  bool settled=true;
  for(int dy=-1;dy<=1;++dy) for(int dx=-1;dx<=1;++dx) {
    ivec2 q=p+ivec2(dx,dy);
    if(all(greaterThanEqual(q,ivec2(0))) && all(lessThan(q,size)) &&
       texelFetch(t_candidates,q,0).r==0u) settled=false;
  }
  float stable=settled ? prev.a+1.0 : 0.0;
  o_mask=stable>=2.0 ? uint(u_samples) : 0u;
  o_previous=vec4(c.rgb,stable);
}
)GLSL";
GLuint shader(GLenum type, const char *source) {
    const auto id = glCreateShader(type);
    glShaderSource(id, 1, &source, nullptr);
    glCompileShader(id);
    GLint ok{};
    glGetShaderiv(id, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        GLint size{};
        glGetShaderiv(id, GL_INFO_LOG_LENGTH, &size);
        std::string log(static_cast<std::size_t>(std::max(size, 1)), '\0');
        glGetShaderInfoLog(id, size, nullptr, log.data());
        glDeleteShader(id);
        throw std::runtime_error("Adaptive sampling shader: " + log);
    }
    return id;
}
// Convergence is called from both a trace pass and a film publication. Keep
// the host's render state, including a non-default pack buffer, intact.
struct StateGuard {
    GLint framebuffer{}, read_framebuffer{}, program{}, vao{}, active{},
        pack{}, alignment{};
    GLint viewport[4]{};
    GLboolean color[4]{};
    GLboolean depth = glIsEnabled(GL_DEPTH_TEST),
              blend = glIsEnabled(GL_BLEND),
              scissor = glIsEnabled(GL_SCISSOR_TEST),
              cull = glIsEnabled(GL_CULL_FACE);
    StateGuard() {
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &framebuffer);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_framebuffer);
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        // A resolver may have deleted its currently bound program. Binding
        // ours finalizes that deletion, so it cannot subsequently be restored.
        if (program != 0) {
            GLint deleting{};
            glGetProgramiv(static_cast<GLuint>(program), GL_DELETE_STATUS,
                           &deleting);
            if (deleting)
                program = 0;
        }
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
        glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
        glGetIntegerv(GL_VIEWPORT, viewport);
        glGetBooleanv(GL_COLOR_WRITEMASK, color);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_CULL_FACE);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }
    ~StateGuard() {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,
                          static_cast<GLuint>(framebuffer));
        glBindFramebuffer(GL_READ_FRAMEBUFFER,
                          static_cast<GLuint>(read_framebuffer));
        glUseProgram(static_cast<GLuint>(program));
        glBindVertexArray(static_cast<GLuint>(vao));
        glActiveTexture(static_cast<GLenum>(active));
        glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(pack));
        glPixelStorei(GL_PACK_ALIGNMENT, alignment);
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        glColorMask(color[0], color[1], color[2], color[3]);
        if (depth)
            glEnable(GL_DEPTH_TEST);
        if (blend)
            glEnable(GL_BLEND);
        if (scissor)
            glEnable(GL_SCISSOR_TEST);
        if (cull)
            glEnable(GL_CULL_FACE);
    }
};
} // namespace
GpuAdaptive::~GpuAdaptive() {
    glDeleteProgram(program_);
    glDeleteVertexArrays(1, &vao_);
    glDeleteFramebuffers(1, &fbo_);
    glDeleteQueries(1, &query_);
    glDeleteTextures(1, &candidates_);
    glDeleteTextures(2, masks_.data());
    glDeleteTextures(2, previous_.data());
}
void GpuAdaptive::reset(std::uint32_t width, std::uint32_t height) {
    check_error("before reset");
    StateGuard guard;
    if (!program_) {
        GLuint vs = shader(GL_VERTEX_SHADER, kVertex), fs{};
        try {
            fs = shader(GL_FRAGMENT_SHADER, kFragment);
        } catch (...) {
            glDeleteShader(vs);
            throw;
        }
        program_ = glCreateProgram();
        glAttachShader(program_, vs);
        glAttachShader(program_, fs);
        glLinkProgram(program_);
        glDeleteShader(vs);
        glDeleteShader(fs);
        GLint ok{};
        glGetProgramiv(program_, GL_LINK_STATUS, &ok);
        if (!ok)
            throw std::runtime_error("Adaptive sampling shader link failed");
        glGenVertexArrays(1, &vao_);
        glGenFramebuffers(1, &fbo_);
        glGenQueries(1, &query_);
    }
    width_ = width;
    height_ = height;
    current_ = 0;
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    const auto target = [&](GLuint &texture, bool integer) {
        if (!texture)
            glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexImage2D(GL_TEXTURE_2D, 0, integer ? GL_R32UI : GL_RGBA32F,
                     static_cast<GLsizei>(width), static_cast<GLsizei>(height),
                     0, integer ? GL_RED_INTEGER : GL_RGBA,
                     integer ? GL_UNSIGNED_INT : GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, texture, 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) !=
            GL_FRAMEBUFFER_COMPLETE)
            throw std::runtime_error(
                "Adaptive sampling framebuffer incomplete");
        const GLuint zero[4]{};
        const GLfloat zeros[4]{};
        if (integer)
            glClearBufferuiv(GL_COLOR, 0, zero);
        else
            glClearBufferfv(GL_COLOR, 0, zeros);
    };
    // Detach the previous check's second output before resizing/clearing.
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D,
                           0, 0);
    for (auto &texture : masks_)
        target(texture, true);
    for (auto &texture : previous_)
        target(texture, false);
    target(candidates_, true);
    check_error("reset");
}
std::uint32_t GpuAdaptive::check(GLuint color, GLuint normal,
                                 std::uint32_t samples,
                                 const dcc::TraceSettings &settings) {
    check_error("before convergence");
    StateGuard guard;
    glUseProgram(program_);
    glBindVertexArray(vao_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glViewport(0, 0, static_cast<GLsizei>(width_),
               static_cast<GLsizei>(height_));
    const auto uniform = [&](const char *name) {
        return glGetUniformLocation(program_, name);
    };
    const auto bind = [&](GLuint unit, GLuint texture, const char *name) {
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(GL_TEXTURE_2D, texture);
        glUniform1i(uniform(name), static_cast<GLint>(unit));
    };
    bind(0, color, "t_color");
    bind(1, normal, "t_normal");
    bind(2, previous_[current_], "t_previous");
    bind(3, masks_[current_], "t_mask");
    // The candidates sampler must never alias an integer render target,
    // even in a branch where the shader does not read it.
    bind(4, masks_[current_], "t_candidates");
    glUniform1i(uniform("u_samples"), static_cast<GLint>(samples));
    glUniform1i(uniform("u_min"),
                static_cast<GLint>(settings.adaptive_min_samples));
    glUniform1f(uniform("u_threshold"), settings.noise_threshold);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           candidates_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D,
                           0, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glUniform1i(uniform("u_mode"), 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    check_error("candidate pass");
    const auto next = 1 - current_;
    bind(4, candidates_, "t_candidates");
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           masks_[next], 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D,
                           previous_[next], 0);
    const GLenum outputs[]{GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glDrawBuffers(2, outputs);
    glUniform1i(uniform("u_mode"), 1);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    check_error("stability pass");
    current_ = next;
    bind(3, masks_[current_], "t_mask");
    bind(4, masks_[current_], "t_candidates");
    bind(2, previous_[1 - current_], "t_previous");
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           candidates_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D,
                           0, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glUniform1i(uniform("u_mode"), 2);
    glBeginQuery(GL_SAMPLES_PASSED, query_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glEndQuery(GL_SAMPLES_PASSED);
    GLuint active{};
    glGetQueryObjectuiv(query_, GL_QUERY_RESULT, &active);
    check_error("active-pixel count");
    return active;
}
std::vector<std::uint32_t> GpuAdaptive::stopped_at() const {
    StateGuard guard;
    std::vector<std::uint32_t> values(static_cast<std::size_t>(width_) *
                                      height_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, mask());
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RED_INTEGER, GL_UNSIGNED_INT,
                  values.data());
    return values;
}
} // namespace formwright_gpu
