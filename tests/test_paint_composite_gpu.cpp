#include "dcc/brush_image.hpp"
#include "dcc/layer_filter.hpp"
#include "dcc/paint_composite_shader.hpp"
#include "sdl_compat.hpp"
#include <GL/glew.h>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
void require(bool ok, const char *why) {
    if (!ok)
        throw std::runtime_error(why);
}
GLuint compile(GLenum kind, const char *source) {
    const auto s = glCreateShader(kind);
    glShaderSource(s, 1, &source, nullptr);
    glCompileShader(s);
    GLint ok{};
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096]{};
        glGetShaderInfoLog(s, 4096, nullptr, log);
        throw std::runtime_error(log);
    }
    return s;
}
GLuint program(const char *vs, const char *fs) {
    const auto v = compile(GL_VERTEX_SHADER, vs),
               f = compile(GL_FRAGMENT_SHADER, fs);
    const auto p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    GLint ok{};
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    require(ok != 0, "shader link");
    glDeleteShader(v);
    glDeleteShader(f);
    return p;
}
GLuint texture(GLint format, GLenum input, const void *data) {
    GLuint t{};
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, format, 16, 16, 0, input, GL_FLOAT, data);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    return t;
}
void test() {
    const auto p =
        program(dcc::kPaintCompositeVertex, dcc::kPaintCompositeFragment);
    const auto mask_program =
        program(dcc::kPaintUvMaskVertex, dcc::kPaintUvMaskFragment);
    GLuint vao{}, fbo{};
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    std::array<GLuint, 7> source{}, output{};
    std::array<GLenum, 7> attachments{};
    for (std::size_t c = 0; c < 7; ++c) {
        std::vector<float> pixels(16U * 16U * 4U, 0.F);
        // Two occupied islands, red and green. A half-opacity premultiplied
        // layer.
        for (int y = 4; y <= 11; ++y)
            for (int x : {4, 5, 9, 10}) {
                const auto i = static_cast<std::size_t>((y * 16 + x) * 4);
                pixels[i + (x < 7 ? 0U : 1U)] =
                    0.1F + static_cast<float>(c) * 0.05F;
                pixels[i + 3] = 0.5F;
            }
        source[c] = texture(GL_RGBA32F, GL_RGBA, pixels.data());
        output[c] = texture(GL_RGBA32F, GL_RGBA, nullptr);
        attachments[c] = static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + c);
        glFramebufferTexture2D(GL_FRAMEBUFFER, attachments[c], GL_TEXTURE_2D,
                               output[c], 0);
    }
    glDrawBuffers(7, attachments.data());
    require(glCheckFramebufferStatus(GL_FRAMEBUFFER) ==
                GL_FRAMEBUFFER_COMPLETE,
            "MRT framebuffer");
    std::vector<float> occupied(256, 0.F);
    for (int y = 4; y <= 11; ++y)
        for (int x : {4, 5, 9, 10})
            occupied[static_cast<std::size_t>(y * 16 + x)] = 1.F;
    const auto mask = texture(GL_R32F, GL_RED, occupied.data());
    glUseProgram(p);
    const std::array<GLint, 7> units{0, 1, 2, 3, 4, 5, 6};
    const std::array<float, 7> opacity{1.F, 1.F, 1.F, 1.F, 1.F, 1.F, 1.F};
    glUniform1iv(glGetUniformLocation(p, "layer_channel"), 7, units.data());
    glUniform1fv(glGetUniformLocation(p, "channel_alpha"), 7, opacity.data());
    glUniform1i(glGetUniformLocation(p, "uv_coverage"), 7);
    glActiveTexture(GL_TEXTURE7);
    glBindTexture(GL_TEXTURE_2D, mask);
    for (std::size_t c = 0; c < 7; ++c) {
        glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + c));
        glBindTexture(GL_TEXTURE_2D, source[c]);
    }
    glViewport(0, 0, 16, 16);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    for (const int pad : {0, 1}) {
        glUniform1i(glGetUniformLocation(p, "pad_uv"), pad);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        for (std::size_t c = 0; c < 7; ++c) {
            glReadBuffer(attachments[c]);
            std::vector<float> pixels(1024);
            glReadPixels(0, 0, 16, 16, GL_RGBA, GL_FLOAT, pixels.data());
            const auto value = [&](int x, int component) {
                return pixels[static_cast<std::size_t>((8 * 16 + x) * 4 +
                                                       component)];
            };
            const float expected = 0.1F + static_cast<float>(c) * 0.05F;
            require(std::abs(value(5, 0) - expected) < 1e-5F,
                    "occupied island changed");
            require(std::abs(value(9, 1) - expected) < 1e-5F &&
                        value(9, 0) == 0.F,
                    "neighbor island overwritten");
            require(value(0, 3) == 0.F, "dilation exceeded two texels");
            require(std::abs(value(6, 0) - (pad ? expected : 0.F)) < 1e-5F,
                    "left gutter wrong");
            require(std::abs(value(8, 1) - (pad ? expected : 0.F)) < 1e-5F,
                    "right gutter wrong");
            require(std::abs(value(6, 3) - (pad ? 0.5F : 0.F)) < 1e-5F,
                    "premultiplied alpha changed");
        }
    }
    require(glGetError() == GL_NO_ERROR, "OpenGL error");
    glDeleteTextures(7, source.data());
    glDeleteTextures(7, output.data());
    glDeleteTextures(1, &mask);
    glDeleteFramebuffers(1, &fbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    glDeleteProgram(mask_program);
}
// Filter layers: the shader's filters against dcc::filter_over, the CPU
// flattener's, over a spread of premultiplied backdrops -- every kind and
// preset, at partial coverage, and with the channel switched off.
void test_filters() {
    const auto p =
        program(dcc::kPaintCompositeVertex, dcc::kPaintCompositeFragment);
    GLuint vao{}, fbo{};
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    std::vector<float> below(16U * 16U * 4U);
    for (std::size_t i = 0; i < 256; ++i) {
        // Hues all round, several saturations, and alpha from 0 to 1.
        const float a = static_cast<float>(i % 5) / 4.F;
        below[i * 4 + 0] = static_cast<float>((i * 37) % 256) / 255.F * a;
        below[i * 4 + 1] = static_cast<float>((i * 91) % 256) / 255.F * a;
        below[i * 4 + 2] = static_cast<float>((i * 13) % 256) / 255.F * a;
        below[i * 4 + 3] = a;
    }
    std::array<GLuint, 7> backdrop{}, output{};
    std::array<GLenum, 7> attachments{};
    for (std::size_t c = 0; c < 7; ++c) {
        backdrop[c] = texture(GL_RGBA32F, GL_RGBA, below.data());
        output[c] = texture(GL_RGBA32F, GL_RGBA, nullptr);
        attachments[c] = static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + c);
        glFramebufferTexture2D(GL_FRAMEBUFFER, attachments[c], GL_TEXTURE_2D,
                               output[c], 0);
    }
    glDrawBuffers(7, attachments.data());
    require(glCheckFramebufferStatus(GL_FRAMEBUFFER) ==
                GL_FRAMEBUFFER_COMPLETE,
            "filter framebuffer");
    glUseProgram(p);
    const std::array<GLint, 7> below_units{8, 9, 10, 11, 12, 13, 14};
    glUniform1iv(glGetUniformLocation(p, "below"), 7, below_units.data());
    for (std::size_t c = 0; c < 7; ++c) {
        glActiveTexture(static_cast<GLenum>(GL_TEXTURE8 + c));
        glBindTexture(GL_TEXTURE_2D, backdrop[c]);
    }
    // Units the filter never reads still point at a real texture.
    for (GLint unit = 0; unit < 8; ++unit) {
        glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + unit));
        glBindTexture(GL_TEXTURE_2D, backdrop[0]);
    }
    glActiveTexture(GL_TEXTURE15);
    glBindTexture(GL_TEXTURE_2D, backdrop[0]);
    glUniform1i(glGetUniformLocation(p, "uv_coverage"), 7);
    glUniform1i(glGetUniformLocation(p, "layer_mask"), 15);
    glUniform1i(glGetUniformLocation(p, "pad_uv"), 0);
    glUniform1i(glGetUniformLocation(p, "use_mask"), 0);
    glUniform1i(glGetUniformLocation(p, "has_below"), 1);
    // Channel 0 at 0.7, channel 1 at full, channel 2 off.
    const std::array<float, 7> alpha{0.7F, 1.F, 0.F, 1.F, 1.F, 1.F, 1.F};
    glUniform1fv(glGetUniformLocation(p, "channel_alpha"), 7, alpha.data());
    glViewport(0, 0, 16, 16);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    std::vector<dcc::LayerFilter> filters;
    for (const auto &preset : dcc::layer_filter_presets())
        filters.push_back(preset.filter);
    filters.push_back(
        {dcc::LayerFilterKind::levels, 0.1F, 0.9F, 0.45F, 0.05F, 0.8F});
    filters.push_back({.kind = dcc::LayerFilterKind::hsv,
                       .hue = -0.3F,
                       .saturation = 1.7F,
                       .value = 0.6F});
    for (const auto &f : filters) {
        glUniform1i(glGetUniformLocation(p, "filter_kind"),
                    static_cast<GLint>(f.kind) + 1);
        const std::array<float, 5> levels{f.in_low, f.in_high, f.gamma,
                                          f.out_low, f.out_high};
        glUniform1fv(glGetUniformLocation(p, "filter_levels"), 5,
                     levels.data());
        glUniform3f(glGetUniformLocation(p, "filter_hsv"), f.hue, f.saturation,
                    f.value);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        for (std::size_t c = 0; c < 3; ++c) {
            glReadBuffer(attachments[c]);
            std::vector<float> got(1024);
            glReadPixels(0, 0, 16, 16, GL_RGBA, GL_FLOAT, got.data());
            for (std::size_t i = 0; i < 256; ++i) {
                const auto want =
                    dcc::filter_over({below[i * 4], below[i * 4 + 1],
                                      below[i * 4 + 2], below[i * 4 + 3]},
                                     f, alpha[c]);
                const std::array<float, 4> w{want.r, want.g, want.b, want.a};
                for (std::size_t k = 0; k < 4; ++k)
                    require(std::abs(got[i * 4 + k] - w[k]) < 2e-4F,
                            "GPU filter differs from dcc::filter_over");
            }
        }
    }
    require(glGetError() == GL_NO_ERROR, "OpenGL error in filters");
    glDeleteTextures(7, backdrop.data());
    glDeleteTextures(7, output.data());
    glDeleteFramebuffers(1, &fbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}
// Blur and sharpen: the row pass, the column pass and the mix against
// dcc::blur_premultiplied and dcc::apply_spatial_filter, on a backdrop with
// hard edges, a transparent gutter and partial coverage.
void test_spatial_filters() {
    const auto blur =
        program(dcc::kPaintCompositeVertex, dcc::kPaintBlurFragment);
    const auto mix =
        program(dcc::kPaintCompositeVertex, dcc::kPaintSpatialFragment);
    GLuint vao{}, fbo{};
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    std::vector<dcc::PremultipliedRgba> below(256);
    std::vector<float> texels(256U * 4U);
    for (std::size_t i = 0; i < 256; ++i) {
        const auto x = i % 16, y = i / 16;
        const float a = x >= 13 ? 0.F : (y % 3 == 0 ? 0.5F : 1.F);
        const float r = x < 6 ? 0.1F : 0.9F, g = y < 8 ? 0.3F : 0.7F;
        below[i] = {r * a, g * a, 0.5F * a, a};
        texels[i * 4 + 0] = below[i].r;
        texels[i * 4 + 1] = below[i].g;
        texels[i * 4 + 2] = below[i].b;
        texels[i * 4 + 3] = below[i].a;
    }
    const auto source = texture(GL_RGBA32F, GL_RGBA, texels.data());
    const auto rows = texture(GL_RGBA32F, GL_RGBA, nullptr);
    const auto both = texture(GL_RGBA32F, GL_RGBA, nullptr);
    const auto out = texture(GL_RGBA32F, GL_RGBA, nullptr);
    glViewport(0, 0, 16, 16);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    const auto pass = [&](GLuint prog, GLuint target) {
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, target, 0);
        const GLenum attachment = GL_COLOR_ATTACHMENT0;
        glDrawBuffers(1, &attachment);
        require(glCheckFramebufferStatus(GL_FRAMEBUFFER) ==
                    GL_FRAMEBUFFER_COMPLETE,
                "spatial framebuffer");
        glUseProgram(prog);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    };
    for (const auto &f :
         {dcc::LayerFilter{.kind = dcc::LayerFilterKind::blur, .radius = 0.2F},
          dcc::LayerFilter{.kind = dcc::LayerFilterKind::sharpen,
                           .radius = 0.1F,
                           .amount = 1.5F}}) {
        const auto radius = dcc::filter_radius_texels(f, 16);
        auto weights = dcc::filter_kernel(radius);
        weights.resize(65, 0.F);
        glUseProgram(blur);
        glUniform1i(glGetUniformLocation(blur, "source"), 0);
        glUniform1i(glGetUniformLocation(blur, "radius"),
                    static_cast<GLint>(radius));
        glUniform1fv(glGetUniformLocation(blur, "weights"), 65,
                     weights.data());
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, source);
        glUniform2i(glGetUniformLocation(blur, "direction"), 1, 0);
        pass(blur, rows);
        glBindTexture(GL_TEXTURE_2D, rows);
        glUniform2i(glGetUniformLocation(blur, "direction"), 0, 1);
        pass(blur, both);
        glUseProgram(mix);
        glUniform1i(glGetUniformLocation(mix, "below_channel"), 0);
        glUniform1i(glGetUniformLocation(mix, "blurred"), 1);
        glUniform1i(glGetUniformLocation(mix, "layer_mask"), 2);
        glUniform1i(glGetUniformLocation(mix, "use_mask"), 0);
        glUniform1f(glGetUniformLocation(mix, "alpha"), 0.8F);
        glUniform1i(glGetUniformLocation(mix, "kind"),
                    f.kind == dcc::LayerFilterKind::blur ? 0 : 1);
        glUniform1f(glGetUniformLocation(mix, "amount"), f.amount);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, source);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, both);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, source);
        pass(mix, out);
        glActiveTexture(GL_TEXTURE0);
        std::vector<float> got(1024);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glReadPixels(0, 0, 16, 16, GL_RGBA, GL_FLOAT, got.data());
        const auto around = dcc::blur_premultiplied(below, 16, 16, radius);
        for (std::size_t i = 0; i < 256; ++i) {
            const auto to = dcc::apply_spatial_filter(below[i], around[i], f);
            const auto &b = below[i];
            const std::array<float, 4> want{b.r + (to.r - b.r) * 0.8F,
                                            b.g + (to.g - b.g) * 0.8F,
                                            b.b + (to.b - b.b) * 0.8F, b.a};
            for (std::size_t k = 0; k < 4; ++k)
                require(std::abs(got[i * 4 + k] - want[k]) < 2e-4F,
                        "GPU spatial filter differs from the CPU one");
        }
    }
    require(glGetError() == GL_NO_ERROR, "OpenGL error in spatial filters");
    for (const auto t : {source, rows, both, out})
        glDeleteTextures(1, &t);
    glDeleteFramebuffers(1, &fbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(blur);
    glDeleteProgram(mix);
}
// The seam skirt's no-double-blend property, which is invisible in code
// review. The dab pass blends premultiplied "over" (GL_ONE,
// GL_ONE_MINUS_SRC_ALPHA), so a texel that receives two contributions lands at
// 1-(1-f)^2 instead of f. The skirt overlaps in two ways it cannot avoid:
// inward against the mesh pass by half a texel, and against itself in the
// wedge where two consecutive island border quads meet at a convex corner. The
// stencil recipe in submit_batches -- mesh with ALWAYS/REPLACE 1, skirt with
// EQUAL 0/INCR, cleared per batch -- is what holds both to exactly one "over".
// This runs the real recipe, including drawing every skirt quad in a single
// call the way the real skirt VBO does, and checks the same geometry with the
// stencil off so the assertions cannot pass for the wrong reason.
void test_skirt_stencil() {
    const auto p = program(R"(#version 330 core
layout(location=0) in vec2 a_pos;
void main() { gl_Position = vec4(a_pos, 0.0, 1.0); }
)",
                           R"(#version 330 core
uniform vec4 value;
layout(location=0) out vec4 out_color;
void main() { out_color = value; }
)");
    GLuint vao{}, vbo{}, fbo{}, rb{};
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    // Texel rectangles -> clip space. Mesh covers the left half; the two skirt
    // quads overlap each other in x[6,12) y[4,8) and the mesh in x[6,8).
    const auto quad = [](std::vector<float> &out, float x0, float y0, float x1,
                         float y1) {
        const auto n = [](float t) { return t / 16.F * 2.F - 1.F; };
        const float ax = n(x0), ay = n(y0), bx = n(x1), by = n(y1);
        for (const float v : {ax, ay, bx, ay, bx, by, ax, ay, bx, by, ax, by})
            out.push_back(v);
    };
    std::vector<float> verts;
    quad(verts, 0.F, 0.F, 8.F, 16.F);  // the mesh pass
    quad(verts, 6.F, 0.F, 12.F, 8.F);  // skirt quad, overlapping the mesh
    quad(verts, 6.F, 4.F, 12.F, 16.F); // and the next one along the border
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(verts.size() * sizeof(float)),
                 verts.data(), GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(0);
    const auto target = texture(GL_RGBA32F, GL_RGBA, nullptr);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           target, 0);
    // A colour-only layer FBO stays complete once the shared stencil is hung
    // on it, which is the whole premise of attaching it per flush.
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, 16, 16);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT,
                              GL_RENDERBUFFER, rb);
    require(glCheckFramebufferStatus(GL_FRAMEBUFFER) ==
                GL_FRAMEBUFFER_COMPLETE,
            "stencil framebuffer");
    const GLenum attachment = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &attachment);
    glUseProgram(p);
    const auto value_loc = glGetUniformLocation(p, "value");
    glViewport(0, 0, 16, 16);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    for (const bool stencil : {true, false}) {
        glDisable(GL_BLEND);
        glClearColor(0.F, 0.F, 0.F, 0.F);
        glClearStencil(0);
        glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        if (stencil) {
            glEnable(GL_STENCIL_TEST);
            glStencilMask(0xFF);
        } else
            glDisable(GL_STENCIL_TEST);
        if (stencil) {
            glStencilFunc(GL_ALWAYS, 1, 0xFF);
            glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
        }
        glUniform4f(value_loc, 0.5F, 0.F, 0.F,
                    0.5F); // premultiplied red, f = 0.5
        glDrawArrays(GL_TRIANGLES, 0, 6);
        if (stencil) {
            glStencilFunc(GL_EQUAL, 0, 0xFF);
            glStencilOp(GL_KEEP, GL_KEEP, GL_INCR);
        }
        glUniform4f(value_loc, 0.F, 0.5F, 0.F,
                    0.5F);                 // premultiplied green, f = 0.5
        glDrawArrays(GL_TRIANGLES, 6, 12); // both quads, one call
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_BLEND);
        std::vector<float> pixels(1024);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glReadPixels(0, 0, 16, 16, GL_RGBA, GL_FLOAT, pixels.data());
        const auto at = [&](int x, int y, int c) {
            return pixels[static_cast<std::size_t>((y * 16 + x) * 4 + c)];
        };
        const float doubled =
            1.F -
            0.5F * 0.5F; // 1-(1-f)^2, what an unmasked second "over" lands on
        require(std::abs(at(2, 2, 3) - 0.5F) < 1e-5F &&
                    std::abs(at(2, 2, 0) - 0.5F) < 1e-5F,
                "mesh-only texel");
        require(std::abs(at(10, 1, 3) - 0.5F) < 1e-5F &&
                    std::abs(at(10, 1, 1) - 0.5F) < 1e-5F,
                "skirt-only texel");
        require(at(14, 1, 3) == 0.F, "texel outside both");
        // Where two skirt quads meet, and where the skirt laps over the mesh.
        require(std::abs(at(10, 5, 3) - (stencil ? 0.5F : doubled)) < 1e-5F,
                "skirt corner wedge blended twice");
        require(std::abs(at(7, 1, 3) - (stencil ? 0.5F : doubled)) < 1e-5F,
                "skirt lapped over the mesh twice");
        // With the mask on, the mesh keeps the texel outright: no green at
        // all.
        require(std::abs(at(7, 1, 1) - (stencil ? 0.F : 0.5F)) < 1e-5F,
                "skirt overwrote a mesh texel");
        require(std::abs(at(7, 1, 0) - (stencil ? 0.5F : 0.25F)) < 1e-5F,
                "mesh contribution wrong");
    }
    require(glGetError() == GL_NO_ERROR, "OpenGL error");
    glDepthMask(GL_TRUE);
    glDeleteTextures(1, &target);
    glDeleteRenderbuffers(1, &rb);
    glDeleteFramebuffers(1, &fbo);
    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}
void test_image_profiles() {
    const char *vs = R"(#version 330 core
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
})";
    const std::string fs =
        std::string("#version 330 core\n") + dcc::brush_image_glsl() + R"(
uniform sampler2D source;
uniform int channel;
uniform float strength;
uniform bool invert;
out vec4 color;
void main() {
  vec3 n = profile_normal(source, gl_FragCoord.xy / vec2(16), channel, strength, invert);
  color = vec4(compose_image_normal(vec3(0.6, 0.5, 0.99), n), 1.0);
})";
    const auto pipe = program(vs, fs.c_str());
    dcc::BrushImage image{16, 16, {}};
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) {
            const float h = (float(x) + 0.5F) / 16.F;
            image.rgba.insert(image.rgba.end(),
                              {h, h, h, (float(y) + 0.5F) / 16.F});
        }
    glActiveTexture(GL_TEXTURE0);
    const auto input = texture(GL_RGBA32F, GL_RGBA, image.rgba.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    const auto output = texture(GL_RGBA32F, GL_RGBA, nullptr);
    GLuint fbo{}, vao{};
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           output, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    require(glCheckFramebufferStatus(GL_FRAMEBUFFER) ==
                GL_FRAMEBUFFER_COMPLETE,
            "profile framebuffer");
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glViewport(0, 0, 16, 16);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glUseProgram(pipe);
    glBindTexture(GL_TEXTURE_2D, input);
    glUniform1i(glGetUniformLocation(pipe, "source"), 0);
    for (const int channel : {0, 1})
        for (const bool invert : {false, true})
            for (const float strength : {0.F, 0.3F, 1.F, 2.F}) {
                glUniform1i(glGetUniformLocation(pipe, "channel"), channel);
                glUniform1i(glGetUniformLocation(pipe, "invert"),
                            invert ? 1 : 0);
                glUniform1f(glGetUniformLocation(pipe, "strength"), strength);
                glDrawArrays(GL_TRIANGLES, 0, 3);
                std::array<float, 4> pixel{};
                glReadPixels(8, 8, 1, 1, GL_RGBA, GL_FLOAT, pixel.data());
                const auto normal = dcc::brush_profile_normal(
                    image, 8.5F / 16.F, 8.5F / 16.F,
                    static_cast<dcc::BrushImageChannel>(channel), strength,
                    invert);
                const auto expected =
                    dcc::compose_brush_normal({0.6F, 0.5F, 0.99F}, normal);
                for (std::size_t c = 0; c < 3; ++c)
                    require(std::abs(pixel[c] - expected[c]) < 2e-5F,
                            "GPU profile/CPU contract mismatch");
            }
    glDeleteTextures(1, &input);
    glDeleteTextures(1, &output);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(pipe);
}
} // namespace
int main() {
    SDL_SetMainReady();
    if (!formwright_sdl::init_video()) {
        std::cout << "SKIP: " << SDL_GetError() << '\n';
        return 77;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,
                        SDL_GL_CONTEXT_PROFILE_CORE);
    auto *window = formwright_sdl::create_window(
        "paint GPU test", 16, 16, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    auto context = window ? SDL_GL_CreateContext(window) : nullptr;
    if (!context) {
        std::cout << "SKIP: " << SDL_GetError() << '\n';
        if (window)
            SDL_DestroyWindow(window);
        SDL_Quit();
        return 77;
    }
    glewExperimental = GL_TRUE;
    // GitHub's Windows runners have no GPU: Windows hands out its OpenGL 1.1
    // software context, whose missing entry points are null and crashed the
    // first call through them. That is a machine without the feature, not a
    // failure.
    if (glewInit() != GLEW_OK || !GLEW_VERSION_3_3 ||
        glCreateShader == nullptr) {
        const auto *renderer = glGetString(GL_RENDERER);
        std::cout << "SKIP: no OpenGL 3.3 ("
                  << (renderer ? reinterpret_cast<const char *>(renderer)
                               : "no renderer")
                  << ")\n";
        SDL_GL_DeleteContext(context);
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 77;
    }
    while (glGetError() != GL_NO_ERROR) {
    }
    int result = 0;
    try {
        test();
        test_filters();
        test_spatial_filters();
        test_skirt_stencil();
        test_image_profiles();
        std::cout
            << "GPU gutter/composite and seam-skirt stencil tests passed\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        result = 1;
    }
    SDL_GL_DeleteContext(context);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return result;
}
