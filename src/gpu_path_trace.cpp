// The GPU path tracer's host side: shader, scene tables, accumulation
// targets and readback. See gpu_path_trace.hpp.

#include "gpu_path_trace.hpp"
#include "gpu_trace_adaptive.hpp"

#include "path_trace_internal.hpp"
#if FORMWRIGHT_VULKAN_RT
#include "vk_path_trace.hpp"
#else
namespace formwright_gpu {
class VkTracer {}; // never made without Vulkan
} // namespace formwright_gpu
#endif
#include "crash_log.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <stdexcept>
#include <vector>

namespace formwright_gpu {
namespace {

constexpr const char *kVertexShader = R"GLSL(#version 330 core
void main() {
  vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)GLSL";

// Joined from src/shaders by cmake/embed_glsl.cmake.
constexpr const char *kFragmentShader =
#include "gpu_path_trace_shader.inc"
    ;

// Texture units the tables are bound to during a pass. High enough to stay
// clear of the viewport's own units, which it rebinds every frame anyway.
constexpr GLint kFirstUnit = 4;
constexpr std::array<const char *, 11> kTableNames{
    "t_nodes",  "t_tris", "t_shading",  "t_materials", "t_texinfo", "t_texels",
    "t_lights", "t_env",  "t_marginal", "t_rows",      "t_paint"};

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
    error = "GPU tracer shader: " + log;
    glDeleteShader(shader);
    return 0;
}

GLuint link(GLuint vs, GLuint fs, std::string &error) {
    const GLuint program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindFragDataLocation(program, 0, "o_color");
    glBindFragDataLocation(program, 1, "o_albedo");
    glBindFragDataLocation(program, 2, "o_normal");
    for (GLuint i = 0; i < 5; ++i)
        glBindFragDataLocation(program, 3 + i,
                               ("o_pass" + std::to_string(i)).c_str());
    glLinkProgram(program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (ok == GL_TRUE)
        return program;
    GLint length = 0;
    glGetProgramiv(program, GL_INFO_LOG_LENGTH, &length);
    std::string log(static_cast<std::size_t>(std::max(length, 1)), '\0');
    glGetProgramInfoLog(program, length, nullptr, log.data());
    error = "GPU tracer link: " + log;
    glDeleteProgram(program);
    return 0;
}

GLint location(GLuint program, const char *name) {
    return glGetUniformLocation(program, name);
}

void set_vec3(GLuint program, const char *name, dcc::Vec3 v) {
    glUniform3f(location(program, name), v.x, v.y, v.z);
}

struct Basis {
    dcc::Vec3 forward, right, up;
    float half_w{}, half_h{};
    float aperture{}, focus{};
    float blades{}, blade_rotation{}, inv_ratio{1.F};
};

// Matches camera_basis in src/path_trace.cpp.
Basis camera_basis(const dcc::TraceCamera &camera, float aspect) {
    using namespace dcc::trace;
    Basis b;
    b.forward = normalize(camera.forward);
    const dcc::Vec3 side = cross(b.forward, camera.up);
    b.right = length(side) < 1e-6F ? Frame(b.forward).t : normalize(side);
    b.up = cross(b.right, b.forward);
    b.half_h =
        camera.orthographic
            ? camera.orthographic_half_height
            : std::tan(std::clamp(camera.vertical_fov, 1e-3F, 3.1F) * 0.5F);
    b.half_w = b.half_h * aspect;
    b.aperture = dcc::trace_aperture_radius(camera, aspect);
    b.focus = std::max(camera.focus_distance, 1e-4F);
    b.blades = camera.blades >= 3 ? static_cast<float>(camera.blades) : 0.F;
    b.blade_rotation = camera.blade_rotation;
    b.inv_ratio =
        camera.aperture_ratio > 0.F ? 1.F / camera.aperture_ratio : 1.F;
    return b;
}

// The texel count a table of `bytes` has in `format`.
std::size_t texels_in(GLenum format, std::size_t bytes) {
    switch (format) {
    case GL_RGBA32UI:
        return bytes / 16;
    case GL_R32UI:
        return bytes / 4;
    default:
        return bytes / 4; // GL_RGBA8
    }
}

} // namespace

GpuTracer::GpuTracer() = default;

GpuTracer::~GpuTracer() {
    if (sampling_texture_)
        glDeleteTextures(1, &sampling_texture_);
    release_targets();
    vk_.reset();
    for (auto &t : tables_) {
        if (t.texture != 0)
            glDeleteTextures(1, &t.texture);
        if (t.buffer != 0)
            glDeleteBuffers(1, &t.buffer);
    }
    if (vao_ != 0)
        glDeleteVertexArrays(1, &vao_);
    if (program_ != 0)
        glDeleteProgram(program_);
}

void GpuTracer::set_pipeline_cache(std::filesystem::path path) {
#if FORMWRIGHT_VULKAN_RT
    VkTracer::set_pipeline_cache(std::move(path));
#else
    (void)path;
#endif
}

double GpuTracer::startup_seconds() const {
#if FORMWRIGHT_VULKAN_RT
    return vk_ ? vk_->pipeline_seconds() : -1.0;
#else
    return -1.0;
#endif
}

bool GpuTracer::building() const {
#if FORMWRIGHT_VULKAN_RT
    return vk_ && vk_->building();
#else
    return false;
#endif
}

void GpuTracer::prewarm() {
#if FORMWRIGHT_VULKAN_RT
    if (vk_ || ready_)
        return;
    vk_ = VkTracer::create(hardware_note_, true);
    if (vk_)
        hardware_note_ = vk_->device_name();
#endif
}

bool GpuTracer::init(std::string &error, bool hardware, bool asynchronous) {
    if (ready_)
        return true;
#if FORMWRIGHT_VULKAN_RT
    if (vk_) {
        ready_ = vk_->ready(error);
        initializing_ = !ready_ && error.empty();
        return ready_;
    }
    if (hardware)
        vk_ = VkTracer::create(hardware_note_, asynchronous);
    else
        hardware_note_ = "the OpenGL walk was asked for";
    if (vk_) {
        // The OpenGL walk waits until an upload the hardware tracer cannot
        // hold needs it.
        hardware_note_ = vk_->device_name();
        ready_ = vk_->ready(error);
        initializing_ = !ready_ && error.empty();
        return ready_;
    }
#else
    (void)hardware;
    (void)asynchronous;
    hardware_note_ = "not built with Vulkan";
#endif
    ready_ = build_program(error);
    return ready_;
}

bool GpuTracer::build_program(std::string &error) {
    if (program_ != 0)
        return true;
    formwright_crash::step("GPU trace: compiling the OpenGL walk");
    const GLuint vs = compile(GL_VERTEX_SHADER, kVertexShader, error);
    if (vs == 0)
        return false;
    const GLuint fs = compile(GL_FRAGMENT_SHADER, kFragmentShader, error);
    if (fs == 0) {
        glDeleteShader(vs);
        return false;
    }
    program_ = link(vs, fs, error);
    if (program_ == 0)
        return false;
    glGenVertexArrays(1, &vao_);
    glUseProgram(program_);
    for (std::size_t i = 0; i < kTableNames.size(); ++i)
        glUniform1i(location(program_, kTableNames[i]),
                    kFirstUnit + static_cast<GLint>(i));
    glUseProgram(0);
    return true;
}

void GpuTracer::upload_table(Table &table, GLenum format, const void *data,
                             std::size_t bytes) {
    // An empty buffer texture is not valid everywhere; one zero texel is.
    static const std::array<std::uint32_t, 4> kZero{};
    if (bytes == 0) {
        data = kZero.data();
        bytes = sizeof kZero;
    }
    if (table.format == format && table.snapshot.matches(data, bytes))
        return;
    GLint limit = 0;
    glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &limit);
    if (texels_in(format, bytes) > static_cast<std::size_t>(limit))
        throw std::runtime_error("scene is larger than this GPU's buffer "
                                 "texture limit");
    if (table.buffer == 0)
        glGenBuffers(1, &table.buffer);
    if (table.texture == 0)
        glGenTextures(1, &table.texture);
    glBindBuffer(GL_TEXTURE_BUFFER, table.buffer);
    glBufferData(GL_TEXTURE_BUFFER, static_cast<GLsizeiptr>(bytes), data,
                 GL_STATIC_DRAW);
    glBindTexture(GL_TEXTURE_BUFFER, table.texture);
    glTexBuffer(GL_TEXTURE_BUFFER, format, table.buffer);
    glBindTexture(GL_TEXTURE_BUFFER, 0);
    glBindBuffer(GL_TEXTURE_BUFFER, 0);
    table.format = format;
    table.snapshot.remember(data, bytes);
    ++upload_stats_.table_uploads;
}

bool GpuTracer::asynchronous_hardware() const {
#if FORMWRIGHT_VULKAN_RT
    return vk_ && vk_->asynchronous_interop();
#else
    return false;
#endif
}

TraceUploadStats GpuTracer::upload_stats() const {
#if FORMWRIGHT_VULKAN_RT
    if (vk_)
        return vk_->upload_stats();
#endif
    return upload_stats_;
}

void GpuTracer::upload(const dcc::TraceScene &scene) {
    hidden_ray_flags_ = scene.hidden_ray_flags;
    dcc::TraceFilm name_film;
    dcc::enable_trace_crypto(name_film, scene);
    crypto_ = std::move(name_film.crypto);
    formwright_crash::step("GPU trace: scene upload");
    GLint limit = 0;
    glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &limit);
    const auto gl_texels = static_cast<std::size_t>(std::max(limit, 1));
    // The hardware tracer holds textures in a storage buffer, gigabytes
    // deep; only the OpenGL walk's buffer texture makes them halve to fit.
    std::size_t max_texels = gl_texels;
#if FORMWRIGHT_VULKAN_RT
    if (vk_)
        max_texels = std::max(gl_texels, vk_->max_texels());
#endif
    auto pack = dcc::trace::pack_gpu_scene(scene, max_texels);
    textures_reduced_ = pack.textures_reduced;
    light_count_ = pack.light_count;
    emitter_count_ = pack.emitter_count;
    tree_base_ = pack.tree_base;
    tree_nodes_ = pack.tree_nodes;
    env_width_ = pack.env_width;
    env_height_ = pack.env_height;
    env_total_ = pack.env_total;
    env_background_ = pack.env_background;
    environment_data_ = pack.environment;
    camera_background_.reset();
    camera_background_offset_ = 0;
    has_alpha_ = pack.has_alpha;
    has_volume_ = pack.has_volume;
    epsilon_ = pack.epsilon;
#if FORMWRIGHT_VULKAN_RT
    if (vk_) {
        try {
            vk_->upload(scene, pack);
            node_count_ =
                static_cast<std::uint32_t>(pack.triangles.size() / 12);
            has_scene_ = true;
            if (width_ > 0)
                reset(width_, height_, passes_);
            return;
        } catch (const std::exception &e) {
            // The OpenGL walk takes over for good; its targets replace the
            // hardware tracer's images.
            hardware_note_ = e.what();
            release_targets();
            vk_.reset();
            std::string error;
            if (!build_program(error))
                throw std::runtime_error(error);
            if (max_texels != gl_texels) {
                pack = dcc::trace::pack_gpu_scene(scene, gl_texels);
                textures_reduced_ = pack.textures_reduced;
            }
        }
    }
#endif
    const auto words = [](const std::vector<std::uint32_t> &v) {
        return v.size() * sizeof(std::uint32_t);
    };
    upload_table(tables_[0], GL_RGBA32UI, pack.nodes.data(),
                 words(pack.nodes));
    upload_table(tables_[1], GL_RGBA32UI, pack.triangles.data(),
                 words(pack.triangles));
    upload_table(tables_[2], GL_RGBA32UI, pack.shading.data(),
                 words(pack.shading));
    upload_table(tables_[3], GL_RGBA32UI, pack.materials.data(),
                 words(pack.materials));
    upload_table(tables_[4], GL_RGBA32UI, pack.texture_table.data(),
                 words(pack.texture_table));
    upload_table(tables_[5], GL_RGBA8, pack.texels.data(), pack.texels.size());
    upload_table(tables_[6], GL_RGBA32UI, pack.lights.data(),
                 words(pack.lights));
    upload_table(tables_[7], GL_RGBA32UI, pack.environment.data(),
                 words(pack.environment));
    upload_table(tables_[8], GL_R32UI, pack.marginal_cdf.data(),
                 words(pack.marginal_cdf));
    upload_table(tables_[9], GL_R32UI, pack.row_cdf.data(),
                 words(pack.row_cdf));
    upload_table(tables_[10], GL_R32UI, pack.paint.data(), words(pack.paint));
    node_count_ = static_cast<std::uint32_t>(pack.nodes.size() / 16);
    has_scene_ = true;
    if (width_ > 0)
        reset(width_, height_, passes_);
}

void GpuTracer::release_targets() {
    for (auto &t : targets_) {
        // The hardware tracer's images are its own to free.
        if (t != 0 && !vk_)
            glDeleteTextures(1, &t);
        t = 0;
    }
    if (fbo_ != 0)
        glDeleteFramebuffers(1, &fbo_);
    if (color_fbo_ != 0)
        glDeleteFramebuffers(1, &color_fbo_);
    fbo_ = 0;
    color_fbo_ = 0;
}

namespace {

GLuint float_target(std::uint32_t width, std::uint32_t height) {
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, static_cast<GLsizei>(width),
                 static_cast<GLsizei>(height), 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    return texture;
}

// The OpenGL tracer draws into at most eight targets at once.
constexpr std::size_t kGlDrawTargets = 8;

} // namespace

void GpuTracer::reset(std::uint32_t width, std::uint32_t height, bool passes,
                      bool cryptomatte) {
    sampling_ = {};
    gpu_sampling_.reset();
    gpu_active_pixels_ = 0;
    adaptive_ = false;
    if (sampling_texture_) {
        glDeleteTextures(1, &sampling_texture_);
        sampling_texture_ = 0;
    }
    passes = passes || cryptomatte;
    if (cryptomatte)
        crypto_.reset(static_cast<std::size_t>(std::max(width, 1U)) *
                      std::max(height, 1U));
    else {
        crypto_.objects.clear();
        crypto_.materials.clear();
    }
    formwright_crash::step("GPU trace: film reset");
    width = std::max(width, 1U);
    height = std::max(height, 1U);
    if (fbo_ == 0 || width != width_ || height != height_ ||
        passes != passes_) {
        release_targets();
        const std::size_t count = passes ? kFilmImages : kFilmBaseImages;
#if FORMWRIGHT_VULKAN_RT
        if (vk_)
            targets_ = vk_->resize(width, height, passes);
#endif
        if (!vk_)
            for (std::size_t i = 0; i < count; ++i)
                targets_[i] = float_target(width, height);
        // The first eight in one framebuffer, the colour passes in a
        // second, each where the shader's outputs put them.
        glGenFramebuffers(1, &fbo_);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
        for (std::size_t i = 0; i < std::min(count, kGlDrawTargets); ++i)
            glFramebufferTexture2D(
                GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + static_cast<GLenum>(i),
                GL_TEXTURE_2D, targets_[i], 0);
        if (passes) {
            glGenFramebuffers(1, &color_fbo_);
            glBindFramebuffer(GL_FRAMEBUFFER, color_fbo_);
            for (std::size_t i = kGlDrawTargets; i < kFilmImages; ++i)
                glFramebufferTexture2D(
                    GL_FRAMEBUFFER,
                    GL_COLOR_ATTACHMENT3 +
                        static_cast<GLenum>(i - kGlDrawTargets),
                    GL_TEXTURE_2D, targets_[i], 0);
        }
        glBindTexture(GL_TEXTURE_2D, 0);
        width_ = width;
        height_ = height;
        passes_ = passes;
    }
    samples_ = 0;
#if FORMWRIGHT_VULKAN_RT
    if (vk_) {
        // The clear's shared-resource handoff follows all earlier GL reads.
        vk_->clear();
        return;
    }
#endif
    const std::array<GLfloat, 4> zero{};
    const auto clear = [&](GLuint fbo, GLint first, GLint count) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        std::array<GLenum, kGlDrawTargets> buffers{};
        for (GLint i = 0; i < first + count; ++i)
            buffers[static_cast<std::size_t>(i)] =
                GL_COLOR_ATTACHMENT0 + static_cast<GLenum>(i);
        glDrawBuffers(first + count, buffers.data());
        for (GLint i = first; i < first + count; ++i)
            glClearBufferfv(GL_COLOR, i, zero.data());
    };
    clear(fbo_, 0, passes_ ? 8 : 3);
    if (passes_)
        clear(color_fbo_, 3, 2);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void GpuTracer::bind_tables() const {
    glActiveTexture(GL_TEXTURE0 + kFirstUnit +
                    static_cast<GLenum>(tables_.size()));
    glBindTexture(GL_TEXTURE_2D, sampling_texture());
    for (std::size_t i = 0; i < tables_.size(); ++i) {
        glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(kFirstUnit) +
                        static_cast<GLenum>(i));
        glBindTexture(GL_TEXTURE_BUFFER, tables_[i].texture);
    }
}

void GpuTracer::set_uniforms(const dcc::TraceCamera &camera,
                             const dcc::TraceSettings &settings) const {
    const float aspect =
        static_cast<float>(width_) / static_cast<float>(height_);
    const Basis b = camera_basis(camera, aspect);
    const GLuint p = program_;
    glUniform1i(location(p, "u_adaptive"), adaptive_ ? 1 : 0);
    glUniform1i(location(p, "t_sampling"),
                kFirstUnit + static_cast<GLint>(tables_.size()));
    glUniform1ui(location(p, "u_visibility_flags"), hidden_ray_flags_);
    glUniform1i(location(p, "u_node_count"), static_cast<GLint>(node_count_));
    glUniform1i(location(p, "u_light_count"),
                static_cast<GLint>(light_count_));
    glUniform1i(location(p, "u_tree_base"), static_cast<GLint>(tree_base_));
    glUniform1i(location(p, "u_has_volume"), has_volume_ ? 1 : 0);
    glUniform1i(location(p, "u_volume_bounces"),
                static_cast<GLint>(settings.volume_bounces));
    glUniform1i(location(p, "u_tree_nodes"),
                settings.light_tree ? static_cast<GLint>(tree_nodes_) : 0);
    glUniform1i(location(p, "u_emitter_count"),
                settings.emission_sampling ? static_cast<GLint>(emitter_count_)
                                           : 0);
    glUniform1i(location(p, "u_env_w"), static_cast<GLint>(env_width_));
    glUniform1i(location(p, "u_env_h"), static_cast<GLint>(env_height_));
    glUniform1f(location(p, "u_env_total"), env_total_);
    glUniform1f(location(p, "u_epsilon"), epsilon_);
    set_vec3(p, "u_cam_pos", camera.position);
    set_vec3(p, "u_cam_fwd", b.forward);
    set_vec3(p, "u_cam_right", b.right);
    set_vec3(p, "u_cam_up", b.up);
    glUniform1f(location(p, "u_half_w"), b.half_w);
    glUniform1f(location(p, "u_half_h"), b.half_h);
    glUniform1i(location(p, "u_ortho"), camera.orthographic ? 1 : 0);
    glUniform1f(location(p, "u_aperture"), b.aperture);
    glUniform1f(location(p, "u_focus"), b.focus);
    glUniform1f(location(p, "u_blades"), b.blades);
    glUniform1f(location(p, "u_blade_rotation"), b.blade_rotation);
    glUniform1f(location(p, "u_inv_ratio"), b.inv_ratio);
    glUniform1ui(location(p, "u_sample"), samples_);
    glUniform2i(location(p, "u_size"), static_cast<GLint>(width_),
                static_cast<GLint>(height_));
    glUniform1i(location(p, "u_max_bounces"),
                static_cast<GLint>(settings.max_bounces));
    glUniform1i(location(p, "u_diffuse_bounces"),
                static_cast<GLint>(settings.diffuse_bounces));
    glUniform1i(location(p, "u_glossy_bounces"),
                static_cast<GLint>(settings.glossy_bounces));
    glUniform1i(location(p, "u_transmission_bounces"),
                static_cast<GLint>(settings.transmission_bounces));
    glUniform1i(location(p, "u_transparent_bounces"),
                static_cast<GLint>(settings.transparent_bounces));
    glUniform1f(location(p, "u_env_exposure"), settings.env_exposure);
    glUniform1f(location(p, "u_emission_strength"),
                settings.emission_strength);
    glUniform1f(location(p, "u_height_strength"), settings.height_strength);
    glUniform1f(location(p, "u_indirect_clamp"), settings.indirect_clamp);
    glUniform1f(location(p, "u_sss_scale"), settings.subsurface_scale);
    glUniform1i(location(p, "u_show_env"), settings.show_environment ? 1 : 0);
    glUniform1i(location(p, "u_env_bg"), env_background_ ? 1 : 0);
    glUniform1i(location(p, "u_camera_bg"), camera_background_offset_);
    glUniform1i(location(p, "u_has_alpha"), has_alpha_ ? 1 : 0);
    glUniform1i(location(p, "u_passes"), passes_ ? 1 : 0);
    glUniform1f(location(p, "u_ao_distance"), settings.ao_distance);
}

void GpuTracer::update_camera_background(const dcc::TraceSettings &settings) {
    if (camera_background_ == settings.camera_background)
        return;
    auto data = environment_data_;
    camera_background_offset_ = 0;
    if (settings.camera_background) {
        camera_background_offset_ = static_cast<int>(data.size() / 4) + 1;
        const auto &rgb = settings.camera_background->rgb;
        data.reserve(data.size() + rgb.size() / 3 * 4);
        for (std::size_t i = 0; i < rgb.size(); i += 3)
            data.insert(data.end(),
                        {std::bit_cast<std::uint32_t>(rgb[i]),
                         std::bit_cast<std::uint32_t>(rgb[i + 1]),
                         std::bit_cast<std::uint32_t>(rgb[i + 2]), 0});
    }
#if FORMWRIGHT_VULKAN_RT
    if (vk_)
        vk_->environment(data);
    else
#endif
        upload_table(tables_[7], GL_RGBA32UI, data.data(),
                     data.size() * sizeof(std::uint32_t));
    camera_background_ = settings.camera_background;
}

void GpuTracer::pass(const dcc::TraceCamera &camera,
                     const dcc::TraceSettings &settings, int viewport_width,
                     int viewport_height) {
    dcc::validate_trace_limits(settings);
    if ((!vk_ && program_ == 0) || !has_scene_ || fbo_ == 0)
        return;
    if (samples_ && settings.adaptive_sampling != adaptive_)
        throw std::invalid_argument(
            "reset GPU film before changing sampling mode");
    if (sampling_done())
        return;
    if (samples_ == 0 && settings.adaptive_sampling) {
        adaptive_ = true;
        if (!crypto_.enabled()) {
            gpu_sampling_ = std::make_unique<GpuAdaptive>();
            gpu_sampling_->reset(width_, height_);
            gpu_active_pixels_ = width_ * height_;
#if FORMWRIGHT_VULKAN_RT
            if (vk_)
                vk_->sampling_mask_gpu(gpu_sampling_->mask(), width_, height_);
#endif
        } else {
            upload_sampling_mask();
        }
    }
    update_camera_background(settings);
    if (vk_) {
        formwright_crash::step("GPU trace: hardware pass");
        pass_hardware(camera, settings);
        if (crypto_.enabled())
            collect_crypto();
        ++samples_;
        update_sampling(settings);
        return;
    }
    formwright_crash::step("GPU trace: pass");
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    std::array<GLenum, kGlDrawTargets> buffers{};
    for (std::size_t i = 0; i < buffers.size(); ++i)
        buffers[i] = GL_COLOR_ATTACHMENT0 + static_cast<GLenum>(i);
    glDrawBuffers(passes_ ? 8 : 3, buffers.data());
    glViewport(0, 0, static_cast<GLsizei>(width_),
               static_cast<GLsizei>(height_));
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glUseProgram(program_);
    bind_tables();
    set_uniforms(camera, settings);
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (passes_) {
        // The colours: the same first hits again, the draw stopping there.
        glBindFramebuffer(GL_FRAMEBUFFER, color_fbo_);
        const std::array<GLenum, 5> colors{GL_NONE, GL_NONE, GL_NONE,
                                           GL_COLOR_ATTACHMENT3,
                                           GL_COLOR_ATTACHMENT4};
        glDrawBuffers(5, colors.data());
        glUniform1i(location(program_, "u_passes"), 2);
        glBlendFuncSeparate(GL_ONE, GL_ONE, GL_ONE, GL_ZERO);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    if (crypto_.enabled())
        collect_crypto();
    glBindVertexArray(0);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    glActiveTexture(GL_TEXTURE0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, viewport_width, viewport_height);
    ++samples_;
    update_sampling(settings);
}

std::uint32_t GpuTracer::passes(const dcc::TraceCamera &camera,
                                const dcc::TraceSettings &settings,
                                int viewport_width, int viewport_height,
                                std::uint32_t count) {
    if (count == 0)
        return 0;
    dcc::validate_trace_limits(settings);
    if (samples_ && settings.adaptive_sampling != adaptive_)
        throw std::invalid_argument(
            "reset GPU film before changing sampling mode");
    if (!has_scene_ || fbo_ == 0)
        return 0;
    const auto before = samples_;
    while (samples_ - before < count && !sampling_done()) {
        if (!vk_ || crypto_.enabled() || samples_ == 0) {
            pass(camera, settings, viewport_width, viewport_height);
            continue;
        }
        auto batch = count - (samples_ - before);
        if (adaptive_)
            batch = std::min(batch, 8U - samples_ % 8U);
        update_camera_background(settings);
        pass_hardware(camera, settings, batch);
        samples_ += batch;
        if (adaptive_)
            update_sampling(settings);
    }
    return samples_ - before;
}

std::uint32_t GpuTracer::passes_within(const dcc::TraceCamera &camera,
                                       const dcc::TraceSettings &settings,
                                       int viewport_width, int viewport_height,
                                       std::uint32_t limit, double budget_ms) {
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    const auto before = samples_;
    if (samples_ >= limit || sampling_done())
        return 0;
    pass(camera, settings, viewport_width, viewport_height);
    if (!vk_)
        return samples_ - before;
    const double wall_one =
        std::chrono::duration<double, std::milli>(Clock::now() - start)
            .count();
    double one = wall_one;
#if FORMWRIGHT_VULKAN_RT
    if (vk_->asynchronous_interop())
        one = std::max(vk_->sample_milliseconds(true), 0.05);
#endif
    // Bound estimated GPU work as well as CPU elapsed time. Submission time
    // alone would let asynchronous dispatches overrun the frame budget.
    double scheduled = one;
    while (samples_ < limit && !sampling_done()) {
        const double spent =
            std::chrono::duration<double, std::milli>(Clock::now() - start)
                .count();
        const double left = budget_ms - std::max(spent, scheduled);
        if (left < one * 0.5)
            break;
        const auto fit = static_cast<std::uint32_t>(
            std::clamp(left / std::max(one, 0.05), 1.0, 32.0));
        const auto done =
            passes(camera, settings, viewport_width, viewport_height,
                   std::min(fit, limit - samples_));
        if (!done)
            break;
        scheduled += static_cast<double>(done) * one;
#if FORMWRIGHT_VULKAN_RT
        if (vk_->asynchronous_interop())
            one = std::max(vk_->sample_milliseconds(), 0.05);
#endif
    }
    return samples_ - before;
}

void GpuTracer::pass_hardware(const dcc::TraceCamera &camera,
                              const dcc::TraceSettings &settings,
                              std::uint32_t batch) {
#if FORMWRIGHT_VULKAN_RT
    const float aspect =
        static_cast<float>(width_) / static_cast<float>(height_);
    const Basis b = camera_basis(camera, aspect);
    VkTraceParams p{};
    const auto put = [](float *out, dcc::Vec3 v) {
        out[0] = v.x;
        out[1] = v.y;
        out[2] = v.z;
    };
    put(p.cam_pos, camera.position);
    put(p.cam_fwd, b.forward);
    put(p.cam_right, b.right);
    put(p.cam_up, b.up);
    p.sss_scale = settings.subsurface_scale;
    p.half_w = b.half_w;
    p.half_h = b.half_h;
    p.aperture = b.aperture;
    p.focus = b.focus;
    p.blades = b.blades;
    p.blade_rotation = b.blade_rotation;
    p.inv_ratio = b.inv_ratio;
    p.env_total = env_total_;
    p.epsilon = epsilon_;
    p.env_exposure = settings.env_exposure;
    p.size[0] = static_cast<std::int32_t>(width_);
    p.size[1] = static_cast<std::int32_t>(height_);
    p.triangle_count = static_cast<std::int32_t>(node_count_);
    p.light_count = static_cast<std::int32_t>(light_count_);
    p.tree_base = static_cast<std::int32_t>(tree_base_);
    p.has_volume = has_volume_ ? 1 : 0;
    p.volume_bounces = static_cast<std::int32_t>(settings.volume_bounces);
    p.tree_nodes =
        settings.light_tree ? static_cast<std::int32_t>(tree_nodes_) : 0;
    p.emitter_count = settings.emission_sampling
                          ? static_cast<std::int32_t>(emitter_count_)
                          : 0;
    p.env_w = static_cast<std::int32_t>(env_width_);
    p.env_h = static_cast<std::int32_t>(env_height_);
    p.ortho = camera.orthographic ? 1 : 0;
    p.sample = samples_;
    p.batch = batch;
    p.visibility_flags = hidden_ray_flags_;
    p.adaptive = adaptive_ ? 1U : 0U;
    p.diffuse_bounces = static_cast<std::int32_t>(settings.diffuse_bounces);
    p.glossy_bounces = static_cast<std::int32_t>(settings.glossy_bounces);
    p.transmission_bounces =
        static_cast<std::int32_t>(settings.transmission_bounces);
    p.transparent_bounces =
        static_cast<std::int32_t>(settings.transparent_bounces);
    p.max_bounces = static_cast<std::int32_t>(settings.max_bounces);
    p.emission_strength = settings.emission_strength;
    p.height_strength = settings.height_strength;
    p.indirect_clamp = settings.indirect_clamp;
    p.show_env = settings.show_environment ? 1 : 0;
    p.env_bg = env_background_ ? 1 : 0;
    p.camera_bg = camera_background_offset_;
    p.has_alpha = has_alpha_ ? 1 : 0;
    p.passes = passes_ ? 1 : 0;
    p.ao_distance = settings.ao_distance;
    // The hardware tracer orders shared image access through external GPU
    // semaphores, or retains the blocking handoff on unsupported drivers.
    vk_->dispatch(p);
#else
    (void)camera;
    (void)settings;
    (void)batch;
#endif
}

void GpuTracer::collect_crypto() {
    const auto pixels = static_cast<std::size_t>(width_) * height_;
    std::vector<float> objects(pixels * 4), materials(pixels * 4);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, color_fbo_);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadBuffer(GL_COLOR_ATTACHMENT3);
    glReadPixels(0, 0, static_cast<GLsizei>(width_),
                 static_cast<GLsizei>(height_), GL_RGBA, GL_FLOAT,
                 objects.data());
    glReadBuffer(GL_COLOR_ATTACHMENT4);
    glReadPixels(0, 0, static_cast<GLsizei>(width_),
                 static_cast<GLsizei>(height_), GL_RGBA, GL_FLOAT,
                 materials.data());
    for (std::size_t y = 0; y < height_; ++y)
        for (std::size_t x = 0; x < width_; ++x) {
            if (!sampling_.active.empty() && !sampling_.active[y * width_ + x])
                continue;
            const auto src = ((height_ - 1 - y) * width_ + x) * 4 + 3;
            crypto_.add(y * width_ + x,
                        static_cast<std::uint32_t>(objects[src]),
                        static_cast<std::uint32_t>(materials[src]));
        }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glReadBuffer(GL_BACK);
}

dcc::TraceFilm GpuTracer::read_film(bool include_passes) const {
    formwright_crash::step("GPU trace: film readback");
    auto film =
        dcc::make_trace_film(width_, height_, passes_ && include_passes);
    film.samples = samples_;
    if (include_passes)
        film.crypto = crypto_;
    film.sampling.counts = sampling_.counts;
    film.sampling.active = sampling_.active;
    film.sampling.active_pixels = sampling_.active_pixels;
    if (gpu_sampling_) {
        const auto stopped = gpu_sampling_->stopped_at();
        film.sampling.counts.resize(stopped.size());
        film.sampling.active.resize(stopped.size());
        film.sampling.active_pixels = gpu_active_pixels_;
        for (std::size_t i = 0; i < stopped.size(); ++i) {
            film.sampling.counts[i] = stopped[i] ? stopped[i] : samples_;
            film.sampling.active[i] = stopped[i] == 0 ? 1 : 0;
        }
    }
    if (fbo_ == 0 || samples_ == 0)
        return film;
    const auto pixels = static_cast<std::size_t>(width_) * height_;
    std::vector<float> rows(pixels * 4);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    for (GLenum target = 0; target < 3; ++target) {
        glReadBuffer(GL_COLOR_ATTACHMENT0 + target);
        glReadPixels(0, 0, static_cast<GLsizei>(width_),
                     static_cast<GLsizei>(height_), GL_RGBA, GL_FLOAT,
                     rows.data());
        // GL rows run bottom-up; films run top-down.
        for (std::size_t y = 0; y < height_; ++y) {
            const std::size_t src = (height_ - 1 - y) * width_;
            for (std::size_t x = 0; x < width_; ++x) {
                const float *texel = &rows[(src + x) * 4];
                const std::size_t i = y * width_ + x;
                float *feature = &film.features[i * dcc::kTraceFeatureCount];
                if (target == 0) {
                    std::copy(texel, texel + 4, &film.rgba[i * 4]);
                } else if (target == 1) {
                    std::copy(texel, texel + 3, feature);
                    feature[6] = texel[3];
                } else {
                    std::copy(texel, texel + 3, feature + 3);
                    feature[7] = texel[3];
                }
            }
        }
    }
    if (passes_ && include_passes) {
        // Each pass image through a scratch framebuffer of its own.
        GLuint read = 0;
        glGenFramebuffers(1, &read);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        for (std::size_t k = kFilmBaseImages; k < kFilmImages; ++k) {
            glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                   GL_TEXTURE_2D, targets_[k], 0);
            glReadPixels(0, 0, static_cast<GLsizei>(width_),
                         static_cast<GLsizei>(height_), GL_RGBA, GL_FLOAT,
                         rows.data());
            const std::size_t group = (k - kFilmBaseImages) * 4;
            for (std::size_t y = 0; y < height_; ++y) {
                const std::size_t src = (height_ - 1 - y) * width_;
                for (std::size_t x = 0; x < width_; ++x)
                    std::copy_n(
                        &rows[(src + x) * 4], 4,
                        &film.aovs[(y * width_ + x) * dcc::kTraceAovCount +
                                   group]);
            }
        }
        for (std::size_t i = 0; i < pixels; ++i) {
            film.aovs[i * dcc::kTraceAovCount + 23] = 0.F;
            film.aovs[i * dcc::kTraceAovCount + 27] = 0.F;
        }
        glDeleteFramebuffers(1, &read);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glReadBuffer(GL_BACK);
    return film;
}

void GpuTracer::upload_sampling_mask() {
    const auto pixels = static_cast<std::size_t>(width_) * height_;
    std::vector<std::uint32_t> stopped_at(pixels, 0);
    for (std::size_t i = 0; i < sampling_.counts.size(); ++i)
        if (!sampling_.active[i])
            stopped_at[i] = sampling_.counts[i];
    if (!sampling_texture_)
        glGenTextures(1, &sampling_texture_);
    glBindTexture(GL_TEXTURE_2D, sampling_texture_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32UI, static_cast<GLsizei>(width_),
                 static_cast<GLsizei>(height_), 0, GL_RED_INTEGER,
                 GL_UNSIGNED_INT, stopped_at.data());
#if FORMWRIGHT_VULKAN_RT
    if (vk_)
        vk_->sampling_mask(stopped_at);
#endif
}

GLuint GpuTracer::sampling_texture() const {
    return gpu_sampling_ ? gpu_sampling_->mask() : sampling_texture_;
}

void GpuTracer::update_sampling(const dcc::TraceSettings &settings) {
    if (!adaptive_)
        return;
    if (gpu_sampling_) {
        if (samples_ % 8 != 0 || samples_ + 8 < settings.adaptive_min_samples)
            return;
        gpu_active_pixels_ =
            gpu_sampling_->check(targets_[0], targets_[2], samples_, settings);
#if FORMWRIGHT_VULKAN_RT
        if (vk_)
            vk_->sampling_mask_gpu(gpu_sampling_->mask(), width_, height_);
#endif
        return;
    }
    dcc::advance_trace_sampling(sampling_,
                                static_cast<std::size_t>(width_) * height_);
    if (samples_ % 8 != 0 || samples_ + 8 < settings.adaptive_min_samples)
        return;
    const auto before = sampling_.active_pixels;
    const auto film = read_film(false);
    dcc::check_trace_sampling(sampling_, film, settings);
    if (before != sampling_.active_pixels)
        upload_sampling_mask();
}

} // namespace formwright_gpu
