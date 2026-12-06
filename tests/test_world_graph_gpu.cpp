// Compare the CPU panorama to the generated World shader at identical input
// directions, before tone mapping. No display transform can hide an error.
#include "dcc/realtime_render.hpp"
#include "sdl_compat.hpp"
#include "world_node_cases.hpp"

#include <GL/glew.h>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
constexpr unsigned kWidth = 8, kHeight = 4;
GLuint compile(GLenum kind, const std::string &source) {
    const auto shader = glCreateShader(kind);
    const auto *text = source.c_str();
    glShaderSource(shader, 1, &text, nullptr);
    glCompileShader(shader);
    GLint ok{};
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096]{};
        glGetShaderInfoLog(shader, 4096, nullptr, log);
        glDeleteShader(shader);
        throw std::runtime_error(log);
    }
    return shader;
}
GLuint texture(GLint format, GLenum input, unsigned width, unsigned height,
               const float *data) {
    GLuint tex{};
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, format, static_cast<GLsizei>(width),
                 static_cast<GLsizei>(height), 0, input, GL_FLOAT, data);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    return tex;
}
void compare(const WorldNodeCase &test) {
    const auto graph = dcc::world::parse_graph(test.json, ".");
    const auto cpu = dcc::world::render(graph, kWidth, kHeight);
    const auto world = dcc::world::shader(graph);
    const auto vs = compile(GL_VERTEX_SHADER, R"(#version 330 core
      void main(){vec2 p=vec2(float((gl_VertexID<<1)&2),float(gl_VertexID&2));
      gl_Position=vec4(p*2.0-1.0,0.0,1.0);})");
    const auto fs = compile(
        GL_FRAGMENT_SHADER,
        "#version 330 core\nuniform sampler2D test_dirs;\nout vec4 color;\n"
        "vec2 equirect_uv(vec3 d){return vec2(0.0);}\n" +
            world.source +
            "\nvoid main(){vec3 "
            "d=texelFetch(test_dirs,ivec2(gl_FragCoord.xy),0).xyz;"
            "color=vec4(world_radiance(d," +
            std::to_string(3.14159265358979323846 / kHeight) +
            ",0.5,0.0),1.0);}");
    const auto program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glLinkProgram(program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok{};
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok)
        throw std::runtime_error("World shader link failed");
    glUseProgram(program);
    glUniform1fv(glGetUniformLocation(program, "wp[0]"),
                 static_cast<GLsizei>(world.values.size()),
                 world.values.data());
    glActiveTexture(GL_TEXTURE0);
    const auto perm =
        texture(GL_R32F, GL_RED, 256, world.perm_rows, world.perm.data());
    glUniform1i(glGetUniformLocation(program, "world_perm"), 0);
    std::vector<float> directions;
    for (unsigned y = 0; y < kHeight; ++y)
        for (unsigned x = 0; x < kWidth; ++x) {
            const auto d = dcc::probe_to_world(
                dcc::equirect_direction(x, y, kWidth, kHeight));
            directions.insert(directions.end(), {d.x, d.y, d.z});
        }
    glActiveTexture(GL_TEXTURE1);
    const auto dirs =
        texture(GL_RGB32F, GL_RGB, kWidth, kHeight, directions.data());
    glUniform1i(glGetUniformLocation(program, "test_dirs"), 1);
    glActiveTexture(GL_TEXTURE2);
    const auto target = texture(GL_RGBA32F, GL_RGBA, kWidth, kHeight, nullptr);
    GLuint fbo{}, vao{};
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           target, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        throw std::runtime_error("World test framebuffer incomplete");
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glViewport(0, 0, kWidth, kHeight);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    std::vector<float> gpu(kWidth * kHeight * 4);
    glReadPixels(0, 0, kWidth, kHeight, GL_RGBA, GL_FLOAT, gpu.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindVertexArray(0);
    glDeleteVertexArrays(1, &vao);
    glDeleteFramebuffers(1, &fbo);
    for (const auto tex : {perm, dirs, target})
        glDeleteTextures(1, &tex);
    glDeleteProgram(program);
    if (glGetError() != GL_NO_ERROR)
        throw std::runtime_error("World test GL error");
    for (std::size_t i = 0; i < cpu.size(); ++i) {
        const float a = cpu[i], b = gpu[(i / 3) * 4 + i % 3];
        if (!std::isfinite(a) || !std::isfinite(b) ||
            std::abs(a - b) >
                5e-4F * std::max({1.F, std::abs(a), std::abs(b)}))
            throw std::runtime_error(test.name + ": CPU " + std::to_string(a) +
                                     " GPU " + std::to_string(b));
    }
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
        "World parity test", 16, 16, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    auto context = window ? SDL_GL_CreateContext(window) : nullptr;
    glewExperimental = GL_TRUE;
    if (!context || glewInit() != GLEW_OK || !GLEW_VERSION_3_3) {
        std::cout << "SKIP: OpenGL 3.3 unavailable\n";
        if (context)
            SDL_GL_DeleteContext(context);
        if (window)
            SDL_DestroyWindow(window);
        SDL_Quit();
        return 77;
    }
    while (glGetError() != GL_NO_ERROR) {
    }
    int result = 0;
    try {
        const auto cases = world_node_cases();
        for (const auto &test : cases)
            compare(test);
        std::cout << cases.size() << " World CPU/GPU cases passed\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        result = 1;
    }
    SDL_GL_DeleteContext(context);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return result;
}
