// The viewport's entry point, setup, frame loop and camera.
#include "crash_log.hpp"
#include "parallel_for.hpp"
#include "viewport_app.hpp"

#include "dcc/blend_io.hpp"
#include "dcc/smart_material.hpp"
#include "dcc/stamp_import.hpp"
#include "dcc/texture_set.hpp"

#include "dcc/paint_binding.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace formwright_viewport {
namespace {
// The driver's own account of what it rejects or warns about, synchronous
// so each message is logged inside the call that caused it -- for chasing
// a crash that leaves only a driver frame on the stack. Diagnostics only:
// nothing is logged unless FORMWRIGHT_GL_DEBUG names a file.
std::ofstream &gl_debug_file() {
    static std::ofstream file;
    return file;
}
void GLAPIENTRY gl_debug_message(GLenum source, GLenum type, GLuint id,
                                 GLenum severity, GLsizei length,
                                 const GLchar *message, const void *) {
    if (severity == GL_DEBUG_SEVERITY_NOTIFICATION)
        return;
    auto &out = gl_debug_file();
    out << std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
               .count()
        << " src " << source << " type " << type << " id " << id << " sev "
        << severity << ": "
        << std::string_view(message, length > 0
                                         ? static_cast<std::size_t>(length)
                                         : std::strlen(message))
        << std::endl;
}
void enable_gl_debug_log() {
    const char *path = SDL_getenv("FORMWRIGHT_GL_DEBUG");
    if (path == nullptr || glDebugMessageCallback == nullptr)
        return;
    gl_debug_file().open(path, std::ios::app);
    if (!gl_debug_file())
        return;
    gl_debug_file() << "--- GL debug log: " << glGetString(GL_RENDERER)
                    << " / " << glGetString(GL_VERSION) << std::endl;
    glEnable(GL_DEBUG_OUTPUT);
    glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
    glDebugMessageCallback(gl_debug_message, nullptr);
}
} // namespace

namespace {
// The UI zoom and the handedness outlive the session, in one-line files
// beside the crash log (%LOCALAPPDATA%\Formwright) or in ~/.config/formwright.
std::filesystem::path settings_path(const char *name) {
#if defined(_WIN32)
    const char *base = SDL_getenv("LOCALAPPDATA");
    if (base == nullptr)
        return {};
    return std::filesystem::path(base) / "Formwright" / name;
#else
    const char *home = SDL_getenv("HOME");
    if (home == nullptr)
        return {};
    return std::filesystem::path(home) / ".config" / "formwright" / name;
#endif
}

std::filesystem::path ui_zoom_path() { return settings_path("ui_zoom.txt"); }
} // namespace

std::filesystem::path user_settings_path(const char *name) {
    return settings_path(name);
}

namespace {
std::filesystem::path brush_materials_path() {
    return settings_path("brush_materials.tsv");
}
std::filesystem::path brush_presets_path() {
    return settings_path("brush_presets.tsv");
}

bool load_flat_ui() {
    std::ifstream in(settings_path("flat_ui.txt"));
    // With no choice saved yet: flat panels, or frosted glass in the public
    // edition.
    int flat = 0;
    in >> flat;
    return flat != 0;
}

void save_flat_ui(bool flat) {
    const auto path = settings_path("flat_ui.txt");
    if (path.empty())
        return;
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream(path) << (flat ? 1 : 0) << '\n';
}

bool load_right_handed() {
    std::ifstream in(settings_path("handedness.txt"));
    std::string side;
    return in >> side && side == "right";
}

void save_right_handed(bool right) {
    const auto path = settings_path("handedness.txt");
    if (path.empty())
        return;
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream(path) << (right ? "right" : "left") << '\n';
}

float load_ui_zoom() {
    const auto path = ui_zoom_path();
    std::ifstream in(path);
    float zoom = 1.F;
    if (path.empty() || !(in >> zoom) || !(zoom >= 0.5F && zoom <= 3.F))
        return 1.F;
    return zoom;
}

void save_ui_zoom(float zoom) {
    const auto path = ui_zoom_path();
    if (path.empty())
        return;
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream(path) << zoom << '\n';
}

class RenderHash {
  public:
    template <class T> void value(const T &input) noexcept {
        const auto *bytes = reinterpret_cast<const std::uint8_t *>(&input);
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            hash_ ^= bytes[i];
            hash_ *= 1099511628211ULL;
        }
    }
    void real(float input) noexcept {
        value(std::bit_cast<std::uint32_t>(input));
    }
    [[nodiscard]] std::uint64_t get() const noexcept { return hash_; }

  private:
    std::uint64_t hash_{1469598103934665603ULL};
};
} // namespace

std::uint64_t Viewport::render_dependency_hash() const noexcept {
    RenderHash hash;
    hash.value(preview_dependency_hash);
    // The camera is applied live each frame. Putting it in this hash made
    // every orbit step republish the scene, which serializes every mesh.
    hash.real(exposure);
    hash.real(env_exposure);
    hash.value(ortho);
    hash.value(shadows_on);
    hash.value(shade);
    hash.value(fixture_revision);
    hash.value(sculpt_on && sculpt_isolate);
    hash.value(dcc::preview_visibility_hash(scene, object_deleted));
    return hash.get();
}

// Everything a still frame's scene is drawn from that can change without
// input reaching handle_events.
std::uint64_t Viewport::scene_still_key() {
    RenderHash hash;
    hash.value(render_dependency_hash());
    hash.value(geometry_revision);
    hash.value(evaluation.snapshot()->revision);
    hash.value(target);
    hash.real(yaw);
    hash.real(pitch);
    hash.real(distance);
    hash.real(view_half);
    hash.real(camera_ortho_half);
    hash.real(view_shift[0]);
    hash.real(view_shift[1]);
    hash.value(cursor);
    for (const int object : selected_objects)
        hash.value(object);
    hash.value(outliner_open);
    hash.value(show_grid);
    hash.value(sculpt_on);
    hash.value(cull_back_faces);
    hash.value(flat_shading);
    // The World as Rendered shading shows it (viewport_sky.cpp).
    hash.value(world_revision);
    hash.value(world_graph.get());
    hash.real(world_rotation);
    hash.real(world_strength);
    hash.real(trace_exposure);
    hash.value(trace_tone_map);
    hash.value(world_background);
    int fb_w{}, fb_h{};
    framebuffer_size(fb_w, fb_h);
    hash.value(fb_w);
    hash.value(fb_h);
    return hash.get();
}

bool Viewport::scene_may_reuse() {
    static const bool disabled = SDL_getenv("FORMWRIGHT_NO_SCENE_CACHE");
    const auto key = scene_still_key();
    const bool same = key == still_key;
    still_key = key;
    // Anything that moves on its own, or follows the pointer, draws every
    // frame: sculpting, painting, editing, transforms, the path tracer's
    // samples, jobs that land results, the F flash, Lookdev's sliders.
    bool experiment_busy = false;
    const bool busy =
        experiment_busy || sculpt_on || paint.active() || edit_mode ||
        mesh_edit || stroke_active || sculpt_stroke || xf != Xf::none ||
        pose_xf != PoseXf::none || gesture.armed || gesture.dragging ||
        filter_tool.armed || shade == Shade::path || lookdev_open ||
        replay != nullptr || uv_unwrap_job != nullptr ||
        formwright_sdl::ticks() < flash_until || !world_sky.settled;
    scene_busy = busy;
    return !disabled && scene_cached && same && !scene_input && !busy &&
           scene_age < 30;
}

void Viewport::reuse_scene(FrameLocals &locals) {
    drawable_size(locals.width, locals.height);
    locals.have_cursor = cursor >= 0 && cursor < object_count();
    locals.cursor_index = static_cast<std::size_t>(std::max(cursor, 0));
    int fb_w{}, fb_h{};
    framebuffer_size(fb_w, fb_h);
    // The blur shader at offset 0 averages one pixel with itself: a copy.
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, fb_w, fb_h);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glUseProgram(blur_pipe);
    glUniform1i(glGetUniformLocation(blur_pipe, "src"), 0);
    glUniform2f(glGetUniformLocation(blur_pipe, "texel"),
                1.F / static_cast<float>(fb_w),
                1.F / static_cast<float>(fb_h));
    glUniform1f(glGetUniformLocation(blur_pipe, "offset"), 0.F);
    glUniform1i(glGetUniformLocation(blur_pipe, "box"), 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, glass_tex[0]);
    glBindVertexArray(blur_vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

void Viewport::swap_handedness() {
    right_handed = !right_handed;
    save_right_handed(right_handed);
    say(right_handed ? "Right-handed: panels on the right"
                     : "Left-handed: panels on the left");
}

// Pinned, the Outliner's filter choices outlast the session.
void Viewport::save_outliner_pin() const {
    const auto path = settings_path("outliner_filters.txt");
    if (!outliner_filters_pinned) {
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
        return;
    }
    if (path.empty())
        return;
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::trunc);
    for (const bool on : outliner_shown_columns)
        out << (on ? 1 : 0) << ' ';
    const auto &f = outliner_filter;
    for (const bool on :
         {f.meshes, f.lights, f.cameras, f.others, f.object_children,
          f.sort_alphabetically, outliner_show_contents})
        out << (on ? 1 : 0) << ' ';
}

void Viewport::load_outliner_pin() {
    std::ifstream in(settings_path("outliner_filters.txt"));
    if (!in)
        return;
    std::array<int, 13> bits{};
    for (auto &bit : bits)
        if (!(in >> bit))
            return;
    for (std::size_t i = 0; i < 6; ++i)
        outliner_shown_columns[i] = bits[i] != 0;
    auto &f = outliner_filter;
    f.meshes = bits[6] != 0;
    f.lights = bits[7] != 0;
    f.cameras = bits[8] != 0;
    f.others = bits[9] != 0;
    f.object_children = bits[10] != 0;
    f.sort_alphabetically = bits[11] != 0;
    outliner_show_contents = bits[12] != 0;
    outliner_filters_pinned = true;
}

// A failure before the first frame has nowhere else to go: the release build
// has no console, so a stderr line alone made the app vanish without a word.
static int startup_failed(bool headless, const std::string &what) {
    std::cerr << what << '\n';
    if (!headless)
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Formwright",
                                 what.c_str(), nullptr);
    return 1;
}

static std::string graphics_advice(const char *detail) {
    std::string text =
        "Formwright could not start its graphics. It needs a graphics card "
        "and driver with OpenGL 3.3 or later.\n\nUpdating the graphics "
        "driver from the card maker's website (NVIDIA, AMD or Intel) "
        "usually fixes this.";
    if (detail != nullptr && *detail != '\0')
        text += std::string("\n\nDetails: ") + detail;
    return text;
}

int Viewport::setup() {
    load_outliner_pin();
    SDL_SetMainReady();
    if (!formwright_sdl::init_video())
        return startup_failed(headless, graphics_advice(SDL_GetError()));
    formwright_sdl::enable_drop_events();
#if defined(_WIN32)
    // Ask SDL2 to forward native WM_POINTER messages so Windows Ink and XP-Pen
    // drivers can provide pressure/tilt alongside the synthesized mouse
    // events.
    SDL_EventState(SDL_SYSWMEVENT, SDL_ENABLE);
#endif
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,
                        SDL_GL_CONTEXT_PROFILE_CORE);
    // FORMWRIGHT_GL_DEBUG=<file> asks for a debug context and logs what the
    // driver reports to that file (see enable_gl_debug_log).
    if (SDL_getenv("FORMWRIGHT_GL_DEBUG") != nullptr)
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_DEBUG_FLAG);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    // Alpha carries the selection out of the mesh pass for the outline
    // (render_scene); the frame is made opaque again before every swap.
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 1);
    SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, 4);
    const auto window_flags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE |
                              SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_MAXIMIZED |
                              SDL_WINDOW_HIDDEN;
    window = formwright_sdl::create_window("Formwright", 960, 640, window_flags);
    if (!window) {
        SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 0);
        SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, 0);
        window =
            formwright_sdl::create_window("Formwright", 960, 640, window_flags);
    }
    if (!window) {
        const std::string text = graphics_advice(SDL_GetError());
        SDL_Quit();
        return startup_failed(headless, text);
    }
    formwright_sdl::text_window() = window;
#if defined(_WIN32)
    SDL_SysWMinfo window_info{};
    SDL_VERSION(&window_info.version);
    if (SDL_GetWindowWMInfo(window, &window_info) != SDL_TRUE ||
        window_info.subsystem != SDL_SYSWM_WINDOWS ||
        window_info.info.win.window == nullptr) {
        std::cerr << "SDL did not create a native Win32 HWND: "
                  << SDL_GetError() << '\n';
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }
    apply_dark_win32_frame(window_info.info.win.window);
    // The watcher's view of the window: is the user at it, with no input
    // reaching the queue (formwright_crash::take_input_stall)?
    formwright_crash::set_window(window_info.info.win.window);
#endif
    {
        SDL_Surface *icon =
            formwright_sdl::create_rgba_surface(kBrandLogo.w, kBrandLogo.h);
        if (icon != nullptr) {
            auto *dst = static_cast<unsigned char *>(icon->pixels);
            for (int y = 0; y < kBrandLogo.h; ++y) {
                const unsigned char *src =
                    icon_atlas_pixels() +
                    ((kBrandLogo.y + y) * kIconAtlasW + kBrandLogo.x) * 4;
                std::memcpy(dst + y * icon->pitch, src,
                            static_cast<std::size_t>(kBrandLogo.w) * 4);
            }
            SDL_SetWindowIcon(window, icon);
            formwright_sdl::destroy_surface(icon);
        }
    }
    // Headless, the window stays hidden at a fixed size: everything is
    // still drawn, and screenshots read it back.
    // FORMWRIGHT_HEADLESS_SIZE=WxH changes it, e.g. 1920x1080 for video.
    if (headless) {
        int headless_w = 1600, headless_h = 1000;
        if (const char *size = SDL_getenv("FORMWRIGHT_HEADLESS_SIZE")) {
            char *rest = nullptr;
            const long w = std::strtol(size, &rest, 10);
            const long h = rest != nullptr && *rest == 'x'
                               ? std::strtol(rest + 1, nullptr, 10)
                               : 0;
            if (w >= 320 && h >= 240 && w <= 7680 && h <= 4320) {
                headless_w = static_cast<int>(w);
                headless_h = static_cast<int>(h);
            }
        }
        SDL_RestoreWindow(window);
        SDL_SetWindowSize(window, headless_w, headless_h);
    } else {
        SDL_ShowWindow(window);
    }
    context = SDL_GL_CreateContext(window);
    if (!context) {
        const std::string text = graphics_advice(SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        return startup_failed(headless, text);
    }
    glewExperimental = GL_TRUE;
    if (glewInit() != GLEW_OK) {
        const auto *renderer =
            reinterpret_cast<const char *>(glGetString(GL_RENDERER));
        return startup_failed(
            headless, graphics_advice(renderer != nullptr
                                          ? renderer
                                          : "GLEW initialization failed"));
    }
    enable_gl_debug_log();
#if defined(_WIN32)
    gpu_adapter = open_gpu_adapter();
#endif
    glGetError();
    {
        GLint alpha_bits = 0;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glGetFramebufferAttachmentParameteriv(
            GL_FRAMEBUFFER, GL_BACK_LEFT, GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE,
            &alpha_bits);
        glGetError();
        // FORMWRIGHT_OUTLINE_REDRAW=1 keeps the older outline, which draws the
        // selection a second time.
        frame_alpha = alpha_bits >= 8 &&
                      SDL_getenv("FORMWRIGHT_OUTLINE_REDRAW") == nullptr;
    }
    glEnable(GL_MULTISAMPLE);
    SDL_GL_SetSwapInterval(1);
    // What the loading screen draws with, made before the scene exists.
    ui_pipe = ui_program();
    glass_card_pipe = glass_card_program(glass_card_fragment_default());
    start_theme();
    glGenVertexArrays(1, &glass_vao);
    glGenVertexArrays(1, &ui_vao);
    glGenBuffers(1, &ui_vbo);
    glBindVertexArray(ui_vao);
    glBindBuffer(GL_ARRAY_BUFFER, ui_vbo);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(UiVertex), nullptr);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(UiVertex),
                          reinterpret_cast<void *>(2 * sizeof(float)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(UiVertex),
                          reinterpret_cast<void *>(4 * sizeof(float)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, sizeof(UiVertex),
                          reinterpret_cast<void *>(8 * sizeof(float)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, sizeof(UiVertex),
                          reinterpret_cast<void *>(9 * sizeof(float)));
    glEnableVertexAttribArray(4);
    ui_scale_forced = SDL_getenv("FORMWRIGHT_UI_SCALE") != nullptr;
    display_scale = formwright_sdl::display_scale(window);
    // Headless, the hidden window's pixels are the screenshots: no display
    // scaling, so 1600 x 1000 is a full-sized layout.
    if (headless && !ui_scale_forced)
        display_scale = 1.F;
    ui_zoom = load_ui_zoom();
    right_handed = load_right_handed();
    load_panel_widths();
    load_atlas_layout();
    kFlatUi = load_flat_ui();
    // The RTX tracer's compiled pipeline, kept between sessions.
    formwright_gpu::GpuTracer::set_pipeline_cache(
        settings_path("rtx_pipeline.cache"));
    ui_fonts_init(1.F);
    apply_ui_scale();
    icon_atlas = upload_icon_atlas();
    splash_texture = upload_splash_texture(splash_width, splash_height);
    if (!load_with_progress())
        return 1;
    tile_backend = std::make_shared<dcc::OpenGlGpuTileStorage>();
    viewport_image.attach_gpu(tile_backend);
    viewport_image.sync_to_gpu();
    glGenVertexArrays(1, &vao);
    glGenBuffers(1, &vbo);
    glGenBuffers(1, &ebo);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(scene.vertices.size() *
                                         sizeof(dcc::PreviewVertex)),
                 scene.vertices.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
    glBufferData(
        GL_ELEMENT_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(scene.indices.size() * sizeof(std::uint32_t)),
        scene.indices.data(), GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(dcc::PreviewVertex),
                          nullptr);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(dcc::PreviewVertex),
                          reinterpret_cast<void *>(sizeof(dcc::Vec3)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(dcc::PreviewVertex),
                          reinterpret_cast<void *>(sizeof(dcc::Vec3) * 2));
    glEnableVertexAttribArray(2);
    pipeline = mesh_program();
    grid_pipe = grid_program(false);
    grid_backdrop_pipe = grid_program(true);
    grid_cached_pipe = grid_cached_program();
    blur_pipe = blur_program();
    shadow_pipe = shadow_program();
    paint_depth_pipe = paint_depth_program();
    stencil_overlay_pipe = stencil_overlay_program();
    paint_dab_pipe = paint_dab_program(false);
    paint_coverage_pipe = paint_dab_program(true);
    reduce_pipe = coverage_reduce_program();
    seed_pipe = channel_seed_program();
    triplanar_pipe = triplanar_fill_program();
    layer_pipe = layer_composite_program();
    mask_combine_pipe = mask_combine_program();
    anchor_pipe = anchor_program();
    filter_blur_pipe = filter_blur_program();
    filter_spatial_pipe = filter_spatial_program();
    paint_uv_pipe = paint_screen_uv_program();
    paint_fill_pipe = paint_fill_program();
    uv_mask_pipe = uv_mask_program();
    freeze_raster_pipe = paint_freeze_raster_program();
    freeze_finish_pipe = paint_freeze_finish_program();
    environment = build_environment();
    for (std::size_t i = 0; i < 9; ++i) {
        probe_coefficients[i * 3 + 0] = environment.probe.coefficients[i].x;
        probe_coefficients[i * 3 + 1] = environment.probe.coefficients[i].y;
        probe_coefficients[i * 3 + 2] = environment.probe.coefficients[i].z;
    }
    glGenVertexArrays(1, &blur_vao);
    const auto grid_lines = make_xy_plane_grid(100.0F);
    glGenVertexArrays(1, &grid_vao);
    glGenBuffers(1, &grid_vbo);
    glBindVertexArray(grid_vao);
    glBindBuffer(GL_ARRAY_BUFFER, grid_vbo);
    glBufferData(
        GL_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(grid_lines.size() * sizeof(GridVertex)),
        grid_lines.data(), GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(GridVertex),
                          nullptr);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(GridVertex),
                          reinterpret_cast<void *>(3 * sizeof(float)));
    glEnableVertexAttribArray(1);
    outline_mask_pipe = outline_mask_program();
    outline_pipe = outline_program();
    overlay_pipe = overlay_program();
    overlay_point_pipe = overlay_program(true);
    uv_overlay_pipe = uv_overlay_program();
    uv_overlay_point_pipe = uv_overlay_program(true);
    atlas_pipe = uv_atlas_program();
    atlas_point_pipe = uv_atlas_program(true);
    atlas_line_pipe = uv_atlas_line_program();
    glGenVertexArrays(1, &overlay_vao);
    glGenBuffers(1, &overlay_vbo);
    glBindVertexArray(overlay_vao);
    glBindBuffer(GL_ARRAY_BUFFER, overlay_vbo);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(OverlayVertex),
                          nullptr);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(OverlayVertex),
                          reinterpret_cast<void *>(3 * sizeof(float)));
    glEnableVertexAttribArray(1);
    // Attribute 2 stays disabled except under the checker fill, so every
    // other overlay draw reads the constant (0, 0) and ignores it.
    glGenBuffers(1, &overlay_uv_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, overlay_uv_vbo);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float),
                          nullptr);
    glBindBuffer(GL_ARRAY_BUFFER, overlay_vbo);
    // The startup splash, in the public edition only. Never for a session
    // nobody watches, and once per process: a reload restarts the viewport
    // but not the app. A click or key dismisses it early.
    static bool splash_shown = false;
    if (!splash_shown && !headless &&
        SDL_getenv("FORMWRIGHT_BENCH") == nullptr &&
        SDL_getenv("FORMWRIGHT_REPLAY") == nullptr) {
        splash_shown = true;
        splash_until = formwright_sdl::ticks() + 2500;
    }
    object_frames = compute_object_frames(scene);
    rebuild_outliner_tree();
    // The outliner as the project was saved with it; otherwise, and for an
    // import, only the roots open: a production scene's every collection
    // expanded is a list too long to find anything in.
    expanded = std::vector<char>(scene.objects.size(), 0);
    if (opened_project && opened_project->outliner_expanded) {
        const auto &open_ids = *opened_project->outliner_expanded;
        for (std::size_t i = 0; i < scene.objects.size(); ++i)
            expanded[i] =
                std::find(open_ids.begin(), open_ids.end(),
                          scene.objects[i].persistent_id) != open_ids.end()
                    ? 1
                    : 0;
    } else {
        for (std::size_t i = 0; i < scene.objects.size(); ++i)
            if (scene.objects[i].parent < 0)
                expanded[i] = 1;
    }
    object_memory = compute_object_memory(scene);
    object_xform = std::vector<dcc::Transform>(scene.objects.size());
    object_model = std::vector<Mat4>(scene.objects.size());
    bridge.attach(scene, journal,
                  opened_project ? &opened_project->scene : nullptr);
    rehash_preview();
    hashed_geometry_revision = geometry_revision;
    evaluation_render_hash = render_dependency_hash();
    evaluation_revision =
        evaluation.publish(bridge.history().scene(), evaluation_render_hash);
    object_deleted = std::vector<char>(scene.objects.size(), 0);
    sync_from_scene();
    std::cout << "Scene bridge: " << bridge.history().scene().objects().size()
              << " transactional objects, journal "
              << (bridge.has_journal() ? bridge.journal_path().string()
                                       : std::string("(none)"))
              << '\n'
              << std::flush;
    draw_owner = std::vector<int>(scene.draws.size(), -1);
    for (std::size_t oi = 0; oi < scene.objects.size(); ++oi) {
        const auto &object = scene.objects[oi];
        for (std::uint32_t d = 0; d < object.draw_count; ++d) {
            const auto index = static_cast<std::size_t>(object.first_draw) + d;
            if (index < draw_owner.size())
                draw_owner[index] = static_cast<int>(oi);
        }
    }
    for (const auto &vertex : scene.vertices) {
        const float p[3]{vertex.position.x, vertex.position.y,
                         vertex.position.z};
        for (int i = 0; i < 3; ++i) {
            lo[i] = std::min(lo[i], p[i]);
            hi[i] = std::max(hi[i], p[i]);
        }
    }
    std::cout << "framed AABB lo " << lo[0] << ' ' << lo[1] << ' ' << lo[2]
              << " hi " << hi[0] << ' ' << hi[1] << ' ' << hi[2] << '\n'
              << std::flush;
    glEnable(GL_DEPTH_TEST);
    // Saved paint was bound to the scene's textures on the loading thread.
    textures.reserve(scene.textures.size());
    texture_hashes.reserve(scene.textures.size());
    for (const auto &tex : scene.textures) {
        textures.push_back(upload_texture(tex));
        texture_hashes.push_back(dcc::preview_texture_hash(tex));
    }
    draw_channels = std::vector<ChannelSet>(scene.draws.size());
    rebuild_channels();
    texture_dependency_hash = dcc::combine_texture_hashes(texture_hashes);
    // The hash above was taken before saved paint was bound, and the channel
    // cache was published before these textures existed. The next frame has to
    // publish again or Material mode keeps the unbound constants.
    rehash_preview();
    evaluation_render_hash = 0;
    {
        // An import is only as good as what reaches the shader, so say how
        // many channels arrived with a real map rather than a flat constant.
        std::array<int, kChannelCount> mapped{};
        for (const auto &draw : scene.draws)
            for (std::size_t c = 0;
                 c < kChannelCount && c < dcc::kPreviewChannelCount; ++c)
                if (draw.textures[c] >= 0)
                    ++mapped[c];
        std::cout << "Channel maps:";
        for (std::size_t c = 0; c < kChannelCount; ++c)
            std::cout << ' ' << kChannelShort[c] << '=' << mapped[c];
        std::cout << " of " << scene.draws.size() << " draws\n";
    }
    std::cout << "Channel constants deduplicated to " << constants.size()
              << " textures for " << scene.draws.size() << " draws\n"
              << std::flush;
    light_count =
        static_cast<int>(std::min<std::size_t>(scene.lights.size(), 8));
    for (int i = 0; i < light_count; ++i) {
        const auto &light = scene.lights[static_cast<std::size_t>(i)];
        light_color[static_cast<std::size_t>(i * 3 + 0)] = light.color.x;
        light_color[static_cast<std::size_t>(i * 3 + 1)] = light.color.y;
        light_color[static_cast<std::size_t>(i * 3 + 2)] = light.color.z;
        light_position[static_cast<std::size_t>(i * 3 + 0)] = light.position.x;
        light_position[static_cast<std::size_t>(i * 3 + 1)] = light.position.y;
        light_position[static_cast<std::size_t>(i * 3 + 2)] = light.position.z;
        auto direction = light.direction;
        if (dot(direction, direction) < 1e-10F)
            direction = {0.F, -1.F, 0.F};
        direction = normalize(direction);
        light_direction[static_cast<std::size_t>(i * 3 + 0)] = direction.x;
        light_direction[static_cast<std::size_t>(i * 3 + 1)] = direction.y;
        light_direction[static_cast<std::size_t>(i * 3 + 2)] = direction.z;
        light_params[static_cast<std::size_t>(i * 4 + 0)] =
            static_cast<float>(static_cast<std::uint8_t>(light.type));
        light_params[static_cast<std::size_t>(i * 4 + 1)] = light.intensity;
        light_params[static_cast<std::size_t>(i * 4 + 2)] = light.inner_cos;
        light_params[static_cast<std::size_t>(i * 4 + 3)] = light.outer_cos;
    }

    std::cout << "Viewport ready\n" << std::flush;
    // An agent's or a headless session keeps its project in the working
    // folder, where its caller looks, and never opens a dialog to save.
    project_untitled = preview.empty() && !headless && agent_dir.empty();
    paint_project_path =
        !preview.empty()
            ? std::filesystem::path(preview).replace_extension(".andcc")
            : std::filesystem::path("formwright_project.andcc");
    if (project_untitled) {
        if (const auto dir = settings_path("untitled"); !dir.empty()) {
            std::error_code ignored;
            std::filesystem::create_directories(dir, ignored);
            if (std::filesystem::is_directory(dir))
                paint_project_path = dir / "formwright_project.andcc";
        }
    }
    resume_from_proposal(paint_project_path);
    refresh_window_title();
    say("Project " +
        (project_untitled ? std::string("Untitled")
                          : paint_project_path.filename().string()) +
        "  Ctrl+S save  Ctrl+Shift+S Save As");
    load_simple_ui();
    if (!headless && agent_dir.empty()) {
        load_recent_files();
        if (!preview.empty())
            remember_recent(preview);
        else if (project_untitled && !replay)
            open_welcome();
    } else if (SDL_getenv("FORMWRIGHT_SHOW_WELCOME") != nullptr) {
        // For screenshots of the card from a headless session.
        load_recent_files();
        open_welcome();
    }
    autosaved_key = unsaved_key();
    autosave_ticks = formwright_sdl::ticks();
    if (opened_recovery) {
        say_error("Opened the recovery copy of " +
                  paint_project_path.filename().string() +
                  ", newer than its last save. Ctrl+S saves it over the "
                  "project; until then the file on disk is unchanged.");
    } else if (preview.empty() && std::filesystem::exists(recovery_path())) {
        say_error("A recovery copy of an unsaved session is at " +
                  recovery_path().string() + " (File > Open).");
    }
    // load_project falls back to the .bak silently; the user has to know the
    // file they asked for is not what is on screen.
    if (opened_project && opened_project->world)
        apply_project_world(*opened_project->world, paint_project_path);
    if (opened_from_backup)
        say_error(preview.filename().string() +
                  " could not be read; opened its backup " +
                  preview.filename().string() + ".bak instead.");
    channel_armed[kChBase] = true;
    for (std::size_t c = 0; c < kChannelCount; ++c)
        apply_swatch(c, paint_swatch);
    // What arming a value channel most often means: a mid roughness, metal,
    // raised height, scattering; a flat normal. (C's presets still step
    // through the ramp.)
    channel_scalar[kChRoughness] = 0.5F;
    channel_scalar[kChMetallic] = 1.F;
    channel_scalar[kChNormal] = 0.5F;
    channel_scalar[kChHeight] = 1.F;
    channel_scalar[kChSubsurface] = 1.F;
    // Strength 1, Blender's skin-like radius at its default 0.05 scale.
    channel_scalar[kChEmissionStrength] = 1.F / kEmissionStrengthRange;
    channel_hsv[kChSubsurfaceRadius] = dcc::rgb_to_hsv({1.F, 0.2F, 0.1F});
    channel_scalar[kChSubsurfaceScale] = 0.05F / kSubsurfaceScaleRange;
    if (!headless)
        raise_viewport_window(window);
    return 0;
}

int Viewport::run() {
    if (const int failed = setup(); failed != 0)
        return failed;
    while (running) {
        const auto frame_start = std::chrono::steady_clock::now();
        agent_frame();
        replay_frame();
        handle_events();
        contrib_frame();
        if (rec_log)
            record_frame();
        // The tube converges on its target on the frame's clock, not the
        // pointer's: a held pen reports nothing and still has clay owed to it.
        advance_tube();
        advance_grab();
        flush_stamp_preview();
        poll_uv_unwrap();
        poll_engine_export();
        watch_theme();
        watch_world_graph();
        watch_render_preferences();
        // The RTX tracer starts building its pipeline as the session opens,
        // not when Path Traced is first chosen: from its cache that is a
        // moment, and after a driver or tracer change the compile is under
        // way while the user is still modelling. Headless sessions (agents,
        // tests) leave the GPU alone.
        release_lost_stroke();
        autosave_tick();
        if (!gpu_prewarmed && gpu_tracing && !headless) {
            gpu_prewarmed = true;
            if (!gpu_live_tracer) {
                gpu_live_tracer = std::make_unique<formwright_gpu::GpuTracer>();
                gpu_live_tracer->prewarm();
            }
        }
        kGpuTiming = lookdev_open;
        sync_paint_shading();
        if (sculpt_isolate && !sculpt_on)
            end_sculpt_isolate();
        // FORMWRIGHT_BENCH=<file>: times a fixed script of frames on this
        // machine's own GPU and exits -- 300 to settle, 300 still, 300
        // orbiting -- in the shading FORMWRIGHT_BENCH_SHADE names (0 wireframe
        // .. 4 path traced; the current one when unset), with the GPU's own
        // time for the scene, the UI and the scene's stages, and what the GPU
        // was running at meanwhile: clock, temperature, power and why it was
        // held back. Vsync stays on, as in use, since that is when a laptop
        // GPU clocks itself down; FORMWRIGHT_BENCH_NOVSYNC turns it off, so a
        // frame's time is its full-speed cost.
        if (const char *bench = SDL_getenv("FORMWRIGHT_BENCH")) {
            constexpr int kSettle = 300, kStill = 600, kEnd = 900;
            static int bench_frame = 0;
            static std::vector<double> bench_ms;
            // Per frame: scene, UI, the scene's six stage spans, the UI's
            // six, then the CPU's time in the scene and the UI.
            static std::vector<std::array<double, 17>> bench_gpu;
            kGpuTiming = true;
            bench_gpu.push_back(
                {scene_timer.ms(), ui_timer.ms(), scene_marks.span(0),
                 scene_marks.span(1), scene_marks.span(2), scene_marks.span(3),
                 scene_marks.span(4), scene_marks.span(5), ui_marks.span(0),
                 ui_marks.span(1), ui_marks.span(2), ui_marks.span(3),
                 ui_marks.span(4), ui_marks.span(5), scene_cpu_ms, ui_cpu_ms,
                 other_cpu_ms});
            static auto bench_last = std::chrono::steady_clock::now();
            const auto bench_now = std::chrono::steady_clock::now();
            bench_ms.push_back(std::chrono::duration<double, std::milli>(
                                   bench_now - bench_last)
                                   .count());
            // Every 30th frame. The library call is kept out of the frame
            // times by restarting the clock after it.
            static std::vector<dcc::viewport_stats::GpuHealth> bench_health;
            if (bench_frame % 30 == 0)
                bench_health.push_back(dcc::viewport_stats::gpu_health());
            bench_last = std::chrono::steady_clock::now();
            // Path traced: the view is nudged as the still frames begin, and
            // timed from there to the live tracer's first sample and to all
            // its viewport samples -- what a stop after moving the view costs
            // -- and how many samples a frame it takes while orbiting.
            static const auto bench_start = std::chrono::steady_clock::now();
            static auto trace_start = bench_start;
            static double trace_first_ms = -1.0, trace_done_ms = -1.0;
            static std::uint64_t orbit_samples = 0;
            if (shade == Shade::path) {
                if (bench_frame == kSettle) {
                    yaw += 0.001F;
                    trace_start = bench_now;
                } else if (bench_frame > kSettle) {
                    const auto samples = live_samples;
                    const double at =
                        std::chrono::duration<double, std::milli>(bench_now -
                                                                  trace_start)
                            .count();
                    if (samples > 0 && trace_first_ms < 0.0)
                        trace_first_ms = at;
                    if (samples >= viewport_samples && trace_done_ms < 0.0)
                        trace_done_ms = at;
                    if (bench_frame >= kStill)
                        orbit_samples += samples;
                }
            }
            if (bench_frame == 0) {
                show_import_notes = false;
                if (SDL_getenv("FORMWRIGHT_BENCH_NOVSYNC") != nullptr)
                    SDL_GL_SetSwapInterval(0);
                if (SDL_getenv("FORMWRIGHT_NO_CULL") != nullptr)
                    cull_back_faces = false;
                // FORMWRIGHT_BENCH_RENDER=<pass>: the F12 view open on that
                // pass (0 combined .. 3 depth, 4 the compositor's result),
                // to see a render in the shot.
                // FORMWRIGHT_BENCH_BACKGROUND: the world shown behind the
                // scene, for a shot of a world graph.
                if (SDL_getenv("FORMWRIGHT_BENCH_BACKGROUND") != nullptr)
                    world_background = true;
                if (const char *pass = SDL_getenv("FORMWRIGHT_BENCH_RENDER")) {
                    const int n =
                        std::clamp(std::atoi(pass), 0, dcc::kTracePassCount);
                    render_composite = n == dcc::kTracePassCount;
                    render_pass = static_cast<dcc::TracePass>(
                        std::min(n, dcc::kTracePassCount - 1));
                    open_render_view();
                }
                // FORMWRIGHT_BENCH_LOOKDEV=<n>: Lookdev open on element n, to
                // see an element's look in the shot.
                if (const char *element =
                        SDL_getenv("FORMWRIGHT_BENCH_LOOKDEV")) {
                    lookdev_element = std::clamp(
                        std::atoi(element), 0,
                        static_cast<int>(LookdevElement::count) - 1);
                    toggle_lookdev();
                }
                // FORMWRIGHT_BENCH_MEMORY: the outliner's memory breakdown (M)
                // up, to see it in the shot.
                if (SDL_getenv("FORMWRIGHT_BENCH_MEMORY") != nullptr) {
                    outliner_open = true;
                    show_memory = true;
                }
                if (const char *pick = SDL_getenv("FORMWRIGHT_BENCH_SHADE"))
                    shade = static_cast<Shade>(
                        std::clamp(std::atoi(pick), 0, kShadeCount - 1));
                // FORMWRIGHT_BENCH_CAMERA: the still frames through the scene
                // camera (Numpad 0), as a render would frame them.
                if (SDL_getenv("FORMWRIGHT_BENCH_CAMERA") != nullptr) {
                    if (models_dirty)
                        rebuild_models();
                    cursor = resolved_render_camera();
                    toggle_camera_view();
                }
            }
            // FORMWRIGHT_BENCH_WORLD_EDITOR=<n>: the World editor opened on
            // frame n (0 at the start).
            // Read once: SDL_getenv's buffer is shared, and the next call
            // would overwrite `bench`.
            static const int editor_at = [] {
                const char *at = SDL_getenv("FORMWRIGHT_BENCH_WORLD_EDITOR");
                return at != nullptr ? std::atoi(at) : -1;
            }();
            if (bench_frame == editor_at)
                toggle_node_editor();
            // FORMWRIGHT_BENCH_SHOT=<file.png>: the last still frame, for a look
            // at what was timed.
            if (bench_frame == kStill - 1)
                if (const char *shot = SDL_getenv("FORMWRIGHT_BENCH_SHOT"))
                    frame_shot = shot;
            if (bench_frame >= kStill)
                yaw += 0.01F;
            // Path traced on the GPU: the settle holds on its last frame
            // until the GPU tracer has started (up to three minutes), so
            // the timed frames are the GPU's and not the CPU preview's. The
            // trace times are then counted from when it started.
            static double gpu_ready_ms = -1.0;
            if (bench_frame == kSettle - 1 && shade == Shade::path &&
                gpu_tracing && gpu_ready_ms < 0.0) {
                const double waited =
                    std::chrono::duration<double, std::milli>(bench_now -
                                                              bench_start)
                        .count();
                if (gpu_live_tracer && gpu_live_tracer->initialized()) {
                    gpu_ready_ms = waited;
                } else if (waited < 180000.0) {
                    --bench_frame;
                }
            }
            if (++bench_frame == kEnd) {
                std::ofstream out(bench);
                const auto summary = [&](const char *name, std::size_t from,
                                         std::size_t to) {
                    std::vector<double> part(
                        bench_ms.begin() + static_cast<std::ptrdiff_t>(from),
                        bench_ms.begin() + static_cast<std::ptrdiff_t>(to));
                    std::sort(part.begin(), part.end());
                    double sum = 0.0;
                    int slow = 0;
                    for (const double ms : part) {
                        sum += ms;
                        slow += ms > 20.0 ? 1 : 0;
                    }
                    out << name << " median " << part[part.size() / 2]
                        << " mean " << sum / static_cast<double>(part.size())
                        << " p90 " << part[part.size() * 9 / 10]
                        << " over20ms " << slow << "/" << part.size();
                    std::array<double, 17> gpu{};
                    for (std::size_t f = from; f < to; ++f)
                        for (std::size_t k = 0; k < gpu.size(); ++k)
                            gpu[k] += bench_gpu[f][k] /
                                      static_cast<double>(to - from);
                    out << "  gpu scene " << gpu[0] << " ui " << gpu[1]
                        << " | prep " << gpu[2] << " meshes " << gpu[3]
                        << " outline " << gpu[4] << " sculpt " << gpu[5]
                        << " grid " << gpu[6] << " overlays " << gpu[7]
                        << " | ui glass " << gpu[8] << " build " << gpu[9]
                        << " batch " << gpu[10] << " atlas " << gpu[11]
                        << " lookdev " << gpu[12] << " tail " << gpu[13]
                        << " | cpu scene " << gpu[14] << " ui " << gpu[15]
                        << " other " << gpu[16] << "\n";
                };
                summary("still", kSettle, kStill);
                summary("orbit", kStill, kEnd);
                // Over the timed frames only; the settle is the GPU waking up.
                std::vector<dcc::viewport_stats::GpuHealth> timed(
                    bench_health.begin() + kSettle / 30, bench_health.end());
                if (!timed.empty() && timed.front().valid) {
                    std::vector<unsigned> clocks;
                    unsigned hottest = 0;
                    double power = 0.0;
                    std::uint64_t reasons = 0;
                    for (const auto &h : timed) {
                        clocks.push_back(h.clock_mhz);
                        hottest = std::max(hottest, h.temperature_c);
                        power += h.power_w / static_cast<double>(timed.size());
                        reasons |= h.reasons;
                    }
                    std::sort(clocks.begin(), clocks.end());
                    out << "gpu clock median " << clocks[clocks.size() / 2]
                        << " min " << clocks.front() << " of "
                        << timed.front().max_clock_mhz << " MHz, temp max "
                        << hottest << " C, power mean " << power
                        << " W, held back by: "
                        << dcc::viewport_stats::describe_clock_reasons(
                               reasons);
                } else {
                    out << "gpu clock unknown (no NVML)";
                }
                out << " | power " << dcc::viewport_stats::power_source()
                    << " | vsync "
                    << (SDL_getenv("FORMWRIGHT_BENCH_NOVSYNC") ? "off" : "on")
                    << "\n";
                std::uint64_t indices = 0;
                for (const auto &draw : scene.draws)
                    indices += draw.index_count;
                out << "triangles " << indices / 3 << "\n";
                if (shade == Shade::path)
                    out << "gpu tracer ready " << gpu_ready_ms
                        << " ms | trace first sample " << trace_first_ms
                        << " ms, " << viewport_samples << " samples "
                        << trace_done_ms << " ms, orbit samples/frame "
                        << static_cast<double>(orbit_samples) /
                               static_cast<double>(kEnd - kStill)
                        << ", "
                        << (gpu_live_tracer && gpu_live_tracer->initialized()
                                ? (gpu_live_tracer->hardware() ? "RTX"
                                                               : "OpenGL")
                                : "CPU")
                        << (gpu_error.empty() ? "" : " (" + gpu_error + ")")
                        << "\n";
                for (const double ms : bench_ms)
                    out << ms << "\n";
                out.close();
                std::_Exit(0);
            }
        }
        FrameLocals locals;
        // A locked view draws this frame from its pose; the working camera
        // (a replayed stroke's) comes back once the frame is drawn.
        std::optional<ViewPose> working_view;
        if (view_lock) {
            working_view = view_pose();
            set_view_pose(*view_lock);
        }
        other_cpu_ms = std::chrono::duration<double, std::milli>(
                           std::chrono::steady_clock::now() - frame_start)
                           .count();
        scene_reused =
            scene_may_reuse() && scene_was_clean == clean_frame();
        scene_was_clean = clean_frame();
        scene_input = false;
        scene_timer.begin();
        const auto cpu_start = std::chrono::steady_clock::now();
        if (scene_reused)
            reuse_scene(locals);
        else
            render_scene(locals);
        scene_timer.end();
        const auto cpu_scene_end = std::chrono::steady_clock::now();
        render_ui(locals);
        if (working_view)
            set_view_pose(*working_view);
        scene_cpu_ms = std::chrono::duration<double, std::milli>(
                           cpu_scene_end - cpu_start)
                           .count();
        ui_cpu_ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - cpu_scene_end)
                        .count() -
                    swap_cpu_ms;
        scene_cpu_peak = std::max(scene_cpu_peak, scene_cpu_ms);
        ui_cpu_peak = std::max(ui_cpu_peak, ui_cpu_ms);
        other_cpu_peak = std::max(other_cpu_peak, other_cpu_ms);
        // render_ui copied this frame's scene into glass_tex[0].
        scene_age = scene_reused ? scene_age + 1 : 0;
        scene_cached = true;
        // Idle: nothing came in and nothing moves by itself -- no job, no
        // render, no recording, no message still showing. The wait ends at
        // the next event, so input is answered at once; the 100 ms cap keeps
        // anything this list misses moving, if slowly. The bench never waits.
        static const bool benching = SDL_getenv("FORMWRIGHT_BENCH") != nullptr;
        const auto now = formwright_sdl::ticks();
        const bool quiet = !frame_event && !scene_busy && !render_view_open &&
                           !view_shift_moving() && agent_queue.empty() &&
                           !rec_log && now >= paint_note_until &&
                           now >= journal_note_until && now >= splash_until;
        frame_event = false;
        quiet_frames = quiet ? quiet_frames + 1 : 0;
        if (quiet_frames > 30 && !benching)
            SDL_WaitEventTimeout(nullptr, 100);
    }
    formwright_sdl::stop_text_input();
    // A recording ends with the session, compressed.
    // A clean exit: the work was saved or deliberately left, so the
    // recovery copy has nothing more to offer. One still being written is
    // let finish first, or it would land after the removal.
    settle_recovery_job(true);
    if (!headless) {
        std::error_code ignored;
        std::filesystem::remove(recovery_path(), ignored);
    }
    if (rec_log)
        toggle_recording();
    replay.reset();
    // The GL teardown below runs with the driver serial (gl_hold_serial),
    // as paint-session frees do: a variant that switched it serial for those
    // frees but not here crashed in DrvReleaseContext on most quits. No swap
    // follows, so it stays serial to the end.
    gl_hold_serial(1);
    // Cancel and join any render before the GL context it draws into goes.
    path_render.reset();
    if (render_view_texture != 0)
        glDeleteTextures(1, &render_view_texture);
    live_trace.reset();
    if (live_trace_texture != 0)
        glDeleteTextures(1, &live_trace_texture);
    // A pipeline still compiling in the background (the start Formwright gives
    // it on opening) cannot be cancelled, and destroying its tracer waits
    // for it: closing soon after opening froze for as long as the driver's
    // compile. Such a tracer is left for the process's end to reclaim.
    for (auto *tracer : {&gpu_live_tracer, &gpu_render_tracer})
        if (*tracer && (*tracer)->building())
            static_cast<void>(tracer->release());
    gpu_live_tracer.reset();
    gpu_render_tracer.reset();
    gpu_resolve.reset();
    ui_fonts_release();
    glDeleteTextures(1, &icon_atlas);
    if (splash_texture != 0)
        glDeleteTextures(1, &splash_texture);
    for (int i = 0; i < 4; ++i) {
        if (glass_tex[i] != 0)
            glDeleteTextures(1, &glass_tex[i]);
        if (glass_fbo[i] != 0)
            glDeleteFramebuffers(1, &glass_fbo[i]);
    }
    glDeleteVertexArrays(1, &blur_vao);
    if (!textures.empty())
        glDeleteTextures(static_cast<GLsizei>(textures.size()),
                         textures.data());
    destroy_paint_session(paint);
    if (paint_depth_tex != 0)
        glDeleteTextures(1, &paint_depth_tex);
    if (paint_depth_rbo != 0)
        glDeleteRenderbuffers(1, &paint_depth_rbo);
    if (paint_depth_fbo != 0)
        glDeleteFramebuffers(1, &paint_depth_fbo);
    if (shadow_tex != 0)
        glDeleteTextures(1, &shadow_tex);
    if (shadow_fbo != 0)
        glDeleteFramebuffers(1, &shadow_fbo);
    glDeleteTextures(1, &environment.map);
    if (world_env.map != 0)
        glDeleteTextures(1, &world_env.map);
    glDeleteTextures(1, &environment.brdf_lut);
    constants.release();
    viewport_image.detach_gpu();
    release_atlas_geometry();
    glDeleteProgram(atlas_pipe);
    glDeleteProgram(atlas_point_pipe);
    glDeleteProgram(overlay_point_pipe);
    glDeleteProgram(atlas_line_pipe);
    // Its programs and pooled textures belong to this context.
    material_gpu.reset();
    glDeleteProgram(layer_pipe);
    glDeleteProgram(mask_combine_pipe);
    glDeleteProgram(anchor_pipe);
    glDeleteProgram(filter_blur_pipe);
    glDeleteProgram(filter_spatial_pipe);
    glDeleteProgram(paint_uv_pipe);
    glDeleteProgram(paint_fill_pipe);
    glDeleteProgram(freeze_raster_pipe);
    glDeleteProgram(freeze_finish_pipe);
    if (paint_alpha_tex != 0)
        glDeleteTextures(1, &paint_alpha_tex);
    if (paint_stencil_tex != 0)
        glDeleteTextures(1, &paint_stencil_tex);
    if (paint_uv_tex != 0)
        glDeleteTextures(1, &paint_uv_tex);
    if (paint_uv_rbo != 0)
        glDeleteRenderbuffers(1, &paint_uv_rbo);
    if (paint_uv_fbo != 0)
        glDeleteFramebuffers(1, &paint_uv_fbo);
    if (browser_atlas != 0)
        glDeleteTextures(1, &browser_atlas);
    if (brush_preview_atlas != 0)
        glDeleteTextures(1, &brush_preview_atlas);
    glDeleteProgram(seed_pipe);
    glDeleteProgram(triplanar_pipe);
    glDeleteProgram(paint_dab_pipe);
    glDeleteProgram(paint_coverage_pipe);
    glDeleteProgram(reduce_pipe);
    glDeleteProgram(paint_depth_pipe);
    glDeleteProgram(stencil_overlay_pipe);
    glDeleteTextures(2, brush_thumb_tex.data());
    glDeleteProgram(shadow_pipe);
    glDeleteProgram(blur_pipe);
    glDeleteProgram(ui_pipe);
    glDeleteProgram(grid_pipe);
    glDeleteProgram(grid_backdrop_pipe);
    glDeleteProgram(grid_cached_pipe);
    if (grid_cache_tex != 0)
        glDeleteTextures(1, &grid_cache_tex);
    if (grid_cache_fbo != 0)
        glDeleteFramebuffers(1, &grid_cache_fbo);
    glDeleteProgram(pipeline);
    release_world_sky();
    if (world_sky.vao != 0)
        glDeleteVertexArrays(1, &world_sky.vao);
    if (world_sky.fbo != 0) {
        glDeleteFramebuffers(1, &world_sky.fbo);
        glDeleteTextures(1, &world_sky.tex);
    }
    if (world_sky.show != 0)
        glDeleteProgram(world_sky.show);
    glDeleteBuffers(1, &ui_vbo);
    glDeleteVertexArrays(1, &ui_vao);
    glDeleteVertexArrays(1, &glass_vao);
    glDeleteBuffers(1, &grid_vbo);
    glDeleteVertexArrays(1, &grid_vao);
    glDeleteBuffers(1, &ebo);
    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    // The backend outlives the SDL context as a local shared object. Mark its
    // GL names invalid before destroying the context so its destructor cannot
    // issue GL calls against a dead Windows context during stack unwinding.
    if (tile_backend)
        tile_backend->abandon_context();
    SDL_GL_DeleteContext(context);
#if defined(_WIN32)
    if (gpu_adapter != nullptr)
        gpu_adapter->Release();
#endif
    SDL_DestroyWindow(window);
    SDL_Quit();
    // Handed back after teardown, so the next session starts on a clean
    // context.
    if (reload_request)
        *reload_request = pending_open_path;
    return 0;
}

// Re-derives every display transform and label from the transactional scene.
// Called after a local commit, an undo/redo, and every adopted record.
void Viewport::rehash_preview(bool geometry_unchanged) {
    if (!geometry_unchanged)
        preview_geometry_hash = dcc::preview_geometry_hash(scene);
    preview_dependency_hash =
        dcc::preview_scene_hash(scene, preview_geometry_hash);
}

void Viewport::sync_from_scene(bool geometry_unchanged) {
    ++outliner_revision;
    const bool paint_was_available =
        paint.active() &&
        dcc::paint_target_available(paint.object, scene.objects.size(),
                                    object_deleted);
    rehash_preview(geometry_unchanged);
    hashed_geometry_revision = geometry_revision;
    evaluation_render_hash = render_dependency_hash();
    evaluation_revision =
        evaluation.publish(bridge.history().scene(), evaluation_render_hash);
    // Every bound object is compared against the transactional scene, not
    // only the ones a graph delta names: a local edit writes the display
    // transform before it commits, so display and snapshot can disagree about
    // an object no snapshot-to-snapshot delta mentions -- which is how an undo
    // of a local move once left the object where it had been dragged. What
    // the comparison buys is that only a real change of pose rebuilds model
    // matrices and the cached shadow map, so a rename costs neither, and an
    // object under an uncommitted modal drag is left alone rather than
    // snapped back by a record adopted from another process.
    const auto evaluated = evaluation.snapshot();
    const auto &tx_objects = evaluated->scene.objects();
    const auto bound = std::min({scene.objects.size(), bridge.ids().size(),
                                 object_deleted.size(), object_xform.size()});

    bool pose_changed = false;
    for (std::size_t i = 0; i < bound; ++i) {
        const auto id = bridge.ids()[i];
        if (!id || xf_moving(static_cast<int>(i)))
            continue;
        const auto found = tx_objects.find(id);
        const char deleted = found == tx_objects.end() ? 1 : 0;
        if (object_deleted[i] != deleted) {
            object_deleted[i] = deleted;
            pose_changed = true;
        }
        if (deleted)
            continue;
        if (!found->second.name.empty())
            scene.objects[i].name = found->second.name;
        if (object_xform[i] != found->second.transform) {
            object_xform[i] = found->second.transform;
            pose_changed = true;
        }
    }
    if (paint.active() &&
        !dcc::paint_target_available(paint.object, scene.objects.size(),
                                     object_deleted)) {
        // Keep the textures and layers: a scene undo can restore the object
        // and the user can resume the same session.  What must stop
        // immediately is a half-open stroke and texture substitution onto a
        // target that no longer exists transactionally.
        pending_dabs.clear();
        if (paint_history.stroke_open()) {
            try {
                paint_history.cancel_stroke(paint_tiles);
            } catch (const std::exception &) {
                paint_history.clear(paint_tiles);
            }
        }
        publish_painted_material();
        paint.brush_on = false;
        picker_open = false;
        if (paint_was_available)
            say("Paint suspended: its object was deleted (Ctrl+Z restores "
                "it)");
    }
    // Only a moved, added or removed object can stale a model matrix, and only
    // a stale matrix can stale the shadow map.
    if (pose_changed)
        models_dirty = true;
    publish_render_evaluation();
}

Rgb Viewport::channel_default(const dcc::PreviewDraw &draw,
                              std::size_t channel) {
    switch (channel) {
    case kChBase:
        return {draw.base_color.x, draw.base_color.y, draw.base_color.z};
    case kChRoughness:
        return {draw.roughness, draw.roughness, draw.roughness};
    case kChMetallic:
        return {draw.metallic, draw.metallic, draw.metallic};
    case kChNormal:
        return {0.5F, 0.5F, 1.F}; // flat tangent-space normal
    case kChEmissionStrength: {
        const float v = std::clamp(
            draw.bsdf.emission_strength / kEmissionStrengthRange, 0.F, 1.F);
        return {v, v, v};
    }
    // The material's radius splits into a colour (each component over the
    // largest) and that largest as the scale, which multiply back to it.
    case kChSubsurfaceRadius: {
        const auto r = draw.subsurface_radius;
        const float top = std::max({r.x, r.y, r.z});
        if (!(top > 0.F))
            return {1.F, 0.2F, 0.1F};
        return {r.x / top, r.y / top, r.z / top};
    }
    case kChSubsurfaceScale: {
        const auto r = draw.subsurface_radius;
        const float v = std::clamp(
            std::max({r.x, r.y, r.z}) / kSubsurfaceScaleRange, 0.F, 1.F);
        return {v, v, v};
    }
    default:
        return {0.F, 0.F, 0.F}; // height and emissive start at zero
    }
}

void Viewport::rebuild_channels() {
    draw_channels.assign(scene.draws.size(), ChannelSet{});
    for (std::size_t di = 0; di < scene.draws.size(); ++di) {
        const auto &draw = scene.draws[di];
        for (std::size_t c = 0; c < kChannelCount; ++c) {
            const auto value = channel_default(draw, c);
            draw_channels[di][c] = constants.get(pack_rgba(
                to_byte(value.r), to_byte(value.g), to_byte(value.b), 255));
        }
        // Every channel the file supplied, not just base colour. A slot left
        // at -1 keeps the deduplicated constant above, so an unmapped channel
        // still costs one shared 1x1 texture.
        for (std::size_t c = 0;
             c < kChannelCount && c < dcc::kPreviewChannelCount; ++c) {
            const auto slot = draw.textures[c];
            if (slot >= 0 && static_cast<std::size_t>(slot) < textures.size())
                draw_channels[di][c] =
                    textures[static_cast<std::size_t>(slot)];
        }
    }
}

void Viewport::refresh_preview_textures() {
    // Each texture hashed once: the scene's hash says whether anything
    // changed, and each texture's says which. Only those go to the card
    // again -- a refreshed Game-Ready Copy used to resend every map in the
    // scene for its own few (1.4 s on a 68-map scene, now 0.1 s). Hashing
    // reads every texel, most of a gigabyte there, so the textures are
    // hashed side by side.
    std::vector<std::uint64_t> hashes(scene.textures.size());
    dcc::detail::parallel_for(
        hashes.size(), 1, [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i)
                hashes[i] = dcc::preview_texture_hash(scene.textures[i]);
        });
    const auto hash = dcc::combine_texture_hashes(hashes);
    if (hash == texture_dependency_hash) {
        texture_hashes = std::move(hashes);
        return;
    }
    const auto count = scene.textures.size();
    for (std::size_t i = count; i < textures.size(); ++i)
        if (textures[i] != 0)
            glDeleteTextures(1, &textures[i]);
    textures.resize(count, 0);
    for (std::size_t i = 0; i < count; ++i) {
        if (textures[i] != 0 && i < texture_hashes.size() &&
            texture_hashes[i] == hashes[i])
            continue;
        if (textures[i] != 0)
            glDeleteTextures(1, &textures[i]);
        textures[i] = upload_texture(scene.textures[i]);
    }
    texture_hashes = std::move(hashes);
    rebuild_channels();
    texture_dependency_hash = hash;
}

void Viewport::load_panel_widths() {
    std::ifstream in(settings_path("panel_widths.txt"));
    float outliner{}, shelf{};
    if (in >> outliner >> shelf && std::isfinite(outliner) &&
        std::isfinite(shelf)) {
        outliner_width = std::clamp(outliner, 240.F, 640.F);
        workspace_shelf_width = std::clamp(shelf, 160.F, 420.F);
    }
}

void Viewport::save_panel_widths() const {
    // Isolated hidden verification must not change the user's preferences.
    if (headless)
        return;
    const auto path = settings_path("panel_widths.txt");
    if (path.empty())
        return;
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    std::ofstream(path) << outliner_width << ' ' << workspace_shelf_width
                        << '\n';
}

void Viewport::load_atlas_layout() {
    std::ifstream in(settings_path("atlas_layout.txt"));
    int floating{};
    float x{}, y{}, side{};
    if (in >> floating >> x >> y >> side && std::isfinite(x) &&
        std::isfinite(y) && std::isfinite(side)) {
        atlas_floating = floating != 0;
        atlas_float_x = x;
        atlas_float_y = y;
        // Drawing clamps both to the window, so a layout saved on a larger
        // screen still comes back on this one.
        atlas_user_side = side > 0.F ? std::max(side, 96.F) : 0.F;
    }
}

void Viewport::save_atlas_layout() const {
    // Isolated hidden verification must not change the user's preferences.
    if (headless)
        return;
    const auto path = settings_path("atlas_layout.txt");
    if (path.empty())
        return;
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    std::ofstream(path) << (atlas_floating ? 1 : 0) << ' ' << atlas_float_x
                        << ' ' << atlas_float_y << ' ' << atlas_user_side
                        << '\n';
}

void Viewport::toggle_flat_ui() {
    kFlatUi = !kFlatUi;
    save_flat_ui(kFlatUi);
    say(kFlatUi ? "Flat interface" : "Liquid glass interface");
}

void Viewport::say(std::string message) {
    agent_log.push_back(message);
    if (agent_log.size() > 20)
        agent_log.pop_front();
    paint_note = std::move(message);
    paint_note_until = formwright_sdl::ticks() + 2600;
}

void Viewport::say_error(std::string message) {
    std::cerr << message << '\n';
    agent_log.push_back("error: " + message);
    if (agent_log.size() > 20)
        agent_log.pop_front();
    paint_note = std::move(message);
    paint_note_until = formwright_sdl::ticks() + 15000;
}

float Viewport::flash_amount() {
    const auto now = formwright_sdl::ticks();
    if (now >= flash_until)
        return 0.F;
    const float remaining = static_cast<float>(flash_until - now);
    const float phase = std::fmod(remaining, kFlashPeriodMs) / kFlashPeriodMs;
    // Raised cosine, so each pulse eases in and out instead of snapping.
    const float pulse = 0.5F - 0.5F * std::cos(phase * 6.2831853F);
    // Fade the effect out across its final period so it never stops mid-pulse.
    const float envelope = std::min(1.F, remaining / kFlashPeriodMs);
    return pulse * envelope * kFlashPeak;
}

dcc::Vec3 Viewport::orbit_offset() {
    return dcc::Vec3{distance * std::cos(pitch) * std::sin(yaw),
                     distance * std::sin(pitch),
                     distance * std::cos(pitch) * std::cos(yaw)};
}

void Viewport::camera_basis(dcc::Vec3 &right, dcc::Vec3 &up) {
    const auto f = normalize(scale(orbit_offset(), -1.F));
    const dcc::Vec3 world_up =
        std::fabs(f.y) > 0.999F ? dcc::Vec3{0, 0, 1} : dcc::Vec3{0, 1, 0};
    right = normalize(cross(f, world_up));
    up = cross(right, f);
}

// The UI and everything it measures -- layout, the pointer, picking -- run
// in logical pixels; the display's scaling turns them into physical ones.
void Viewport::drawable_size(int &w, int &h) {
    framebuffer_size(w, h);
    w = std::max(
        1, static_cast<int>(std::lround(static_cast<float>(w) / ui_scale)));
    h = std::max(
        1, static_cast<int>(std::lround(static_cast<float>(h) / ui_scale)));
}

// A display's full scaling makes this dense a UI too large (250% on a 4K
// panel), so only a third of the step past 1x is taken by default: 1.5x
// there, 1.33x at 200%. The zoom multiplies that; FORMWRIGHT_UI_SCALE, when
// set, is the scale outright.
void Viewport::apply_ui_scale() {
    const float base =
        ui_scale_forced ? display_scale : 1.F + (display_scale - 1.F) / 3.F;
    ui_scale =
        std::clamp(base * (ui_scale_forced ? 1.F : ui_zoom), 0.75F, 4.F);
    ui_fonts_set_scale(ui_scale);
}

void Viewport::zoom_ui(int step) {
    ui_zoom = step == 0 ? 1.F
                        : std::clamp(ui_zoom * (step > 0 ? 1.1F : 1.F / 1.1F),
                                     0.5F, 3.F);
    apply_ui_scale();
    save_ui_zoom(ui_zoom);
    say("UI zoom " +
        std::to_string(static_cast<int>(std::lround(ui_zoom * 100.F))) +
        "%   Ctrl+= Ctrl+- Ctrl+0");
}

// Physical pixels: what GL viewports and render targets are sized in.
void Viewport::framebuffer_size(int &w, int &h) {
    formwright_sdl::drawable_size(window, &w, &h);
    if (w < 1)
        w = 1;
    if (h < 1)
        h = 1;
}

// The UI shader's "screen": the framebuffer in logical units, exactly, so
// a logical coordinate lands on the physical pixel it names.
std::array<float, 2> Viewport::ui_screen() {
    int w{}, h{};
    framebuffer_size(w, h);
    return {static_cast<float>(w) / ui_scale,
            static_cast<float>(h) / ui_scale};
}

void Viewport::scale_mouse(int x, int y, int &mx, int &my) {
    int ww{}, wh{}, dw{}, dh{};
    SDL_GetWindowSize(window, &ww, &wh);
    drawable_size(dw, dh);
    mx = ww > 0 ? x * dw / ww : x;
    my = wh > 0 ? y * dh / wh : y;
}

void Viewport::rebuild_models() {
    const auto n = scene.objects.size();
    object_model.assign(n, Mat4{});
    // Parents are not guaranteed to precede children, so resolve each chain
    // root-down with memoisation.
    std::vector<char> done(n, 0);
    auto resolve = [&](auto &self, std::size_t i) -> const Mat4 & {
        if (done[i])
            return object_model[i];
        done[i] = 1;
        const auto parent = scene.objects[i].parent;
        const bool has_parent =
            parent >= 0 && static_cast<std::size_t>(parent) != i;
        // The overwhelming majority of an imported scene is untransformed, so
        // skip building a local matrix that is known to be the identity.
        if (is_identity(object_xform[i])) {
            object_model[i] =
                has_parent ? self(self, static_cast<std::size_t>(parent))
                           : Mat4{};
            return object_model[i];
        }
        const auto local =
            local_matrix(object_xform[i], object_frames[i].center);
        object_model[i] =
            has_parent
                ? mat4_multiply(self(self, static_cast<std::size_t>(parent)),
                                local)
                : local;
        return object_model[i];
    };
    for (std::size_t i = 0; i < n; ++i)
        resolve(resolve, i);
    // What collection instances show follows the same matrices.
    object_instances.clear();
    if (std::ranges::any_of(scene.objects, [](const auto &object) {
            return object.instance_of >= 0;
        })) {
        std::vector<std::array<float, 16>> models(n);
        std::vector<std::uint8_t> skip(n, 0);
        for (std::size_t i = 0; i < n; ++i) {
            models[i] = object_model[i].m;
            skip[i] =
                (i < object_deleted.size() && object_deleted[i] != 0) ||
                (scene.objects[i].instance_of >= 0 &&
                 dcc::preview_object_hidden(scene.objects, static_cast<int>(i),
                                            false, object_deleted));
        }
        object_instances = dcc::outliner_instances(scene, models, skip);
    }
    models_dirty = false;
    ++transform_revision;
}

void Viewport::publish_render_evaluation() {
    if (models_dirty)
        rebuild_models();
    auto next = std::make_shared<RenderEvaluation>();
    next->revision = evaluation_revision;
    next->render_hash = evaluation_render_hash;
    next->object_models = object_model;
    next->object_deleted = object_deleted;
    next->draws = scene.draws;
    next->channels = draw_channels;
    next->ambient = scene.ambient;
    next->exposure = exposure;
    next->env_exposure = env_exposure;
    next->shadows_on = shadows_on;
    next->shade_mode = static_cast<std::uint8_t>(shade);
    next->target = target;
    next->yaw = yaw;
    next->pitch = pitch;
    next->distance = distance;
    next->ortho = ortho;
    const bool render_visibility =
        shade == Shade::render || shade == Shade::path;
    next->lights = viewport_lights(scene, render_visibility, object_model,
                                   object_deleted);
    render_evaluation = std::move(next);
}

float Viewport::ortho_frame_half() const {
    if (camera_ortho_half > 0.F)
        return camera_ortho_half;
    return distance * std::tan(std::max(view_half, 0.01F));
}

// Screen point to world ray, derived from the same basis and the same
// half-angle kProject builds its matrix from. Anything else and the surface
// the pointer is over is not the surface the ray reaches.
void Viewport::pointer_ray(int mx, int my, dcc::Vec3 &origin,
                           dcc::Vec3 &direction) {
    int w{}, h{};
    drawable_size(w, h);
    const auto offset = orbit_offset();
    const auto camera = add(target, offset);
    const auto forward = normalize(scale(offset, -1.F));
    dcc::Vec3 right{}, up{};
    camera_basis(right, up);
    const float aspect = static_cast<float>(w) / static_cast<float>(h);
    // Undo the off-axis shift: the ray is for the unshifted frame.
    const float ndc_x = 2.F * static_cast<float>(mx) / static_cast<float>(w) -
                        1.F - view_shift[0];
    const float ndc_y = 1.F -
                        2.F * static_cast<float>(my) / static_cast<float>(h) -
                        view_shift[1];
    const float half = std::tan(std::max(view_half, 0.01F));
    const float frame = ortho_frame_half();
    if (ortho) {
        origin = add(camera, add(scale(right, ndc_x * aspect * frame),
                                 scale(up, ndc_y * frame)));
        direction = forward;
    } else {
        origin = camera;
        direction =
            normalize(add(forward, add(scale(right, ndc_x * aspect * half),
                                       scale(up, ndc_y * half))));
    }
}

// World point to window pixels, the exact inverse of pointer_ray above, so a
// pick radius can be stated in pixels and mean the same thing at any zoom or
// model scale. False when the point is behind a perspective camera.
bool Viewport::project_to_screen(dcc::Vec3 point, float &sx, float &sy) {
    int w{}, h{};
    drawable_size(w, h);
    if (w <= 0 || h <= 0)
        return false;
    const auto offset = orbit_offset();
    const auto camera = add(target, offset);
    const auto forward = normalize(scale(offset, -1.F));
    dcc::Vec3 right{}, up{};
    camera_basis(right, up);
    const float aspect = static_cast<float>(w) / static_cast<float>(h);
    const float half = std::tan(std::max(view_half, 0.01F));
    const float frame = ortho_frame_half();
    const auto rel = sub(point, camera);
    float ndc_x = 0.F, ndc_y = 0.F;
    if (ortho) {
        ndc_x = dot(rel, right) / (aspect * frame);
        ndc_y = dot(rel, up) / frame;
    } else {
        const float depth = dot(rel, forward);
        if (!(depth > 1e-5F))
            return false;
        ndc_x = dot(rel, right) / (depth * aspect * half);
        ndc_y = dot(rel, up) / (depth * half);
    }
    ndc_x += view_shift[0];
    ndc_y += view_shift[1];
    sx = (ndc_x + 1.F) * 0.5F * static_cast<float>(w);
    sy = (1.F - ndc_y) * 0.5F * static_cast<float>(h);
    return true;
}

// World units per pixel at a point, for the camera as it stands.
float Viewport::world_per_pixel_at(dcc::Vec3 p) {
    int w{}, h{};
    drawable_size(w, h);
    const auto eye_now = add(target, orbit_offset());
    const auto forward = normalize(scale(orbit_offset(), -1.F));
    const float half = std::tan(std::max(view_half, 0.01F));
    const float span =
        ortho ? ortho_frame_half()
              : std::max(dot(sub(p, eye_now), forward), 1e-3F) * half;
    return 2.F * span / std::max(static_cast<float>(h), 1.F);
}

} // namespace formwright_viewport

// Opening replaces the session by re-entering run_viewport rather than
// swapping the scene in place: scene-derived state is spread across models,
// textures and the outliner, and rebuilding by restart cannot leave one of
// them stale.
struct ViewportOptions {
    std::filesystem::path journal, agent_dir;
    bool headless = false;
};

int run_viewport(const std::filesystem::path &preview,
                 const ViewportOptions &options,
                 std::filesystem::path *reload_request) {
    // On the heap: the session is large, and it was the whole of this frame.
    auto viewport = std::make_unique<formwright_viewport::Viewport>();
    viewport->preview = preview;
    viewport->journal = options.journal;
    viewport->headless = options.headless;
    viewport->agent_dir = options.agent_dir;
    viewport->reload_request = reload_request;
    return viewport->run();
}

// --warm-rtx: builds the RTX tracer's pipeline into its cache and exits, so
// the install pays the driver's compile (minutes after a driver or tracer
// change, seconds otherwise) instead of the first path-traced view. Writes
// one line to rtx_pipeline.log beside the cache, since a GUI build has no
// console: "ready <seconds>", "unavailable: <why>" or "failed: <why>".
int warm_rtx_cache() {
    const auto cache = formwright_viewport::settings_path("rtx_pipeline.cache");
    const auto report = [&](const std::string &line) {
        std::error_code ignored;
        std::filesystem::create_directories(cache.parent_path(), ignored);
        std::ofstream(formwright_viewport::settings_path("rtx_pipeline.log"))
            << line << '\n';
        std::cout << line << '\n';
    };
    SDL_SetMainReady();
    if (!formwright_sdl::init_video()) {
        report(std::string("failed: ") + SDL_GetError());
        return 1;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,
                        SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_Window *window = formwright_sdl::create_window(
        "Formwright", 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    SDL_GLContext context =
        window != nullptr ? SDL_GL_CreateContext(window) : nullptr;
    int code = 1;
    if (context == nullptr) {
        report(std::string("failed: ") + SDL_GetError());
    } else {
        glewExperimental = GL_TRUE;
        if (glewInit() != GLEW_OK) {
            report("failed: GLEW initialization failed");
        } else {
            formwright_gpu::GpuTracer::set_pipeline_cache(cache);
            formwright_gpu::GpuTracer tracer;
            std::string error;
            if (tracer.init(error, true, false) && tracer.hardware()) {
                char line[64];
                std::snprintf(line, sizeof line, "ready %.1f",
                              tracer.startup_seconds());
                report(line);
                code = 0;
            } else {
                report("unavailable: " +
                       (error.empty() ? tracer.hardware_note() : error));
                code = 0; // nothing to warm is not a failure
            }
        }
        SDL_GL_DeleteContext(context);
    }
    if (window != nullptr)
        SDL_DestroyWindow(window);
    SDL_Quit();
    return code;
}

// Usage: formwright_viewport [SCENE.andmesh] [--journal PATH] [--headless]
//                          [--agent DIR]
//        formwright_viewport --warm-rtx
int viewport_entry(const std::vector<std::filesystem::path> &arguments) {
    if (arguments.size() == 1 && arguments[0] == "--warm-rtx")
        return warm_rtx_cache();
    formwright_crash::install();
    formwright_crash::watch_for_stalls();
    std::filesystem::path preview;
    ViewportOptions options;
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        if (arguments[i] == "--journal" || arguments[i] == "--agent") {
            if (i + 1 < arguments.size())
                (arguments[i] == "--journal" ? options.journal
                                             : options.agent_dir) =
                    arguments[++i];
            else
                std::cerr << arguments[i].string() << " needs a path\n";
        } else if (arguments[i] == "--headless") {
            options.headless = true;
        } else if (preview.empty()) {
            preview = arguments[i];
        }
    }
    for (;;) {
        std::filesystem::path reload;
        try {
            const int code = run_viewport(preview, options, &reload);
            if (reload.empty())
                return code;
            preview = reload;
        } catch (const dcc::BlendImportCancelled &) {
            // Asked for: no message, just the empty session.
            if (preview.empty())
                return 1;
            preview.clear();
        } catch (const std::exception &error) {
            std::cerr << error.what() << '\n';
            // Headless, nobody could dismiss it.
            if (!options.headless)
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Formwright",
                                         error.what(), nullptr);
            // A bad file must not kill a session that already had a good one
            // open.
            if (preview.empty())
                return 1;
            preview.clear();
        }
    }
}

template <class Char>
std::vector<std::filesystem::path> viewport_arguments(int argc, Char **argv) {
    std::vector<std::filesystem::path> arguments;
    for (int i = 1; i < argc; ++i)
        arguments.emplace_back(argv[i]);
    return arguments;
}

#if defined(_WIN32) && defined(FORMWRIGHT_WINDOWS_GUI)
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    return viewport_entry(viewport_arguments(__argc, __wargv));
}
#elif defined(_WIN32)
int wmain(int argc, wchar_t **argv) {
    return viewport_entry(viewport_arguments(argc, argv));
}
#else
int main(int argc, char **argv) {
    return viewport_entry(viewport_arguments(argc, argv));
}
#endif

namespace formwright_viewport {

void Viewport::ensure_saved_stamps() {
    if (saved_stamps_loaded)
        return;
    saved_stamps_loaded = true;
    const auto directory = settings_path("stamps");
    if (directory.empty())
        return;
    std::error_code ec;
    std::vector<SavedStamp> found;
    for (std::filesystem::recursive_directory_iterator it(directory, ec), end;
         !ec && it != end && found.size() < kStampLibraryLimit;
         it.increment(ec)) {
        if (it->path().extension() != ".gvs" || !it->is_regular_file(ec))
            continue;
        SavedStamp stamp;
        stamp.name = it->path().stem().string();
        stamp.path = it->path();
        stamp.credit = dcc::read_stamp_credit(stamp.path);
        const auto relative =
            std::filesystem::relative(it->path().parent_path(), directory, ec);
        if (!ec && relative != ".")
            stamp.folder = relative.generic_string();
        ec.clear();
        found.push_back(std::move(stamp));
    }
    std::sort(found.begin(), found.end(), [](const auto &a, const auto &b) {
        return a.folder != b.folder ? a.folder < b.folder : a.name < b.name;
    });
    saved_stamps = std::move(found);
}

void Viewport::note_stamp_credit(const dcc::ShapeStamp &stamp) {
    if (!stamp.source)
        return;
    for (const auto &saved : saved_stamps)
        if (saved.source == stamp.source) {
            if (std::find(project_credits.begin(), project_credits.end(),
                          saved.credit) == project_credits.end())
                project_credits.push_back(saved.credit);
            return;
        }
}

void Viewport::cycle_stamp_licence(std::size_t index) {
    if (index >= saved_stamps.size())
        return;
    auto &stamp = saved_stamps[index];
    const auto *at = std::find_if(
        std::begin(dcc::kStampLicences), std::end(dcc::kStampLicences),
        [&](const char *l) { return stamp.credit.licence == l; });
    const auto next = at == std::end(dcc::kStampLicences) ||
                              at + 1 == std::end(dcc::kStampLicences)
                          ? std::begin(dcc::kStampLicences)
                          : at + 1;
    const auto was = stamp.credit;
    stamp.credit.licence = *next;
    // The project's record of it follows.
    for (auto &used : project_credits)
        if (used == was)
            used = stamp.credit;
    if (!stamp.path.empty())
        dcc::write_stamp_credit(stamp.path, stamp.credit);
    say(stamp.name + ": " + stamp.credit.licence +
        (stamp.credit.needs_attribution() && stamp.credit.licence != "Unknown"
             ? "  (credit needed when used)"
             : ""));
}

void Viewport::rescan_saved_stamps() {
    const auto chosen =
        saved_stamp_index >= 0 && static_cast<std::size_t>(saved_stamp_index) <
                                      saved_stamps.size()
            ? saved_stamps[static_cast<std::size_t>(saved_stamp_index)].path
            : std::filesystem::path{};
    // Stamps already decoded are kept, so rescanning reads nothing new.
    std::map<std::filesystem::path, std::shared_ptr<const dcc::VoxelStamp>>
        decoded;
    for (const auto &stamp : saved_stamps)
        if (stamp.source && !stamp.path.empty())
            decoded[stamp.path] = stamp.source;
    saved_stamps_loaded = false;
    saved_stamps.clear();
    ensure_saved_stamps();
    saved_stamp_index = -1;
    for (std::size_t i = 0; i < saved_stamps.size(); ++i) {
        if (const auto it = decoded.find(saved_stamps[i].path);
            it != decoded.end())
            saved_stamps[i].source = it->second;
        if (!chosen.empty() && saved_stamps[i].path == chosen)
            saved_stamp_index = static_cast<int>(i);
    }
}

std::shared_ptr<const dcc::VoxelStamp>
Viewport::saved_stamp_source(std::size_t index) {
    if (index >= saved_stamps.size())
        return nullptr;
    auto &stamp = saved_stamps[index];
    if (!stamp.source && !stamp.unreadable) {
        try {
            stamp.source = dcc::read_voxel_stamp_file(stamp.path);
        } catch (const std::exception &error) {
            // One damaged library entry must not prevent sculpting.
            stamp.unreadable = true;
            say("Stamp " + stamp.name + " is unreadable: " + error.what());
        }
    }
    return stamp.source;
}

void Viewport::save_sculpt_stamp() {
    ensure_saved_stamps();
    if (!sculpt || surface_mode || sculpt->stamp_open() ||
        sculpt->stroke_open()) {
        say("Apply or cancel the live stamp before capturing the voxel "
            "sculpt");
        return;
    }
    if (saved_stamps.size() >= kStampLibraryLimit) {
        say("Stamp library is full (" + std::to_string(kStampLibraryLimit) +
            " shapes)");
        return;
    }
    try {
        dcc::StampCredit own;
        own.licence = "Own work";
        add_saved_stamp("Stamp", dcc::capture_voxel_stamp(sculpt->volume()),
                        "Captured ", own);
    } catch (const std::exception &e) {
        say(std::string("Cannot capture stamp: ") + e.what());
    }
}

// Into the library, numbered after `base` ("Stamp 3", "horn 2"), saved as a
// .gvs file beside the others, and chosen for the next stamp.
void Viewport::add_saved_stamp(const std::string &base,
                               std::shared_ptr<const dcc::VoxelStamp> source,
                               const std::string &verb,
                               dcc::StampCredit credit) {
    ensure_saved_stamps();
    if (saved_stamps.size() >= kStampLibraryLimit) {
        say("Stamp library is full (" + std::to_string(kStampLibraryLimit) +
            " shapes)");
        return;
    }
    {
        const auto directory = settings_path("stamps");
        std::error_code ec;
        int number = 1;
        std::string name;
        std::filesystem::path path;
        // A file's own name first, then numbered; a captured sculpt is
        // always numbered.
        bool plain = base != "Stamp";
        do {
            name = plain ? base : base + " " + std::to_string(number++);
            plain = false;
            path = directory / (name + ".gvs");
        } while (std::filesystem::exists(path, ec) ||
                 std::any_of(saved_stamps.begin(), saved_stamps.end(),
                             [&](const auto &s) { return s.name == name; }));
        bool saved = false;
        if (!directory.empty()) {
            std::filesystem::create_directories(directory, ec);
            const auto bytes = source->volume.encode();
            const auto temporary = path.string() + ".tmp";
            std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char *>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
            out.close();
            if (out) {
                std::filesystem::rename(temporary, path, ec);
                saved = !ec;
            }
        }
        if (credit.title.empty())
            credit.title = name;
        if (saved)
            dcc::write_stamp_credit(path, credit);
        const bool unknown = credit.licence == "Unknown";
        saved_stamps.push_back({name, "",
                                saved ? path : std::filesystem::path{},
                                std::move(source), false, credit});
        saved_stamp_index = static_cast<int>(saved_stamps.size()) - 1;
        stamp_browser_stale = true;
        say(verb + name +
            (saved ? "" : " for this session (could not save library file)") +
            (unknown ? "  (licence unknown: set it in the Stamp library)"
                     : "  (" + credit.licence + ")"));
    }
}

// A kitbash part: a mesh from a glTF, OBJ or .blend file, voxelized into the
// stamp library and chosen, with the Stamp tool, so the next drag places it.
void Viewport::import_stamp_file(const std::filesystem::path &path) {
    if (sculpt && (sculpt->stamp_open() || sculpt->stroke_open())) {
        say("Apply or cancel the live stamp before importing a part");
        return;
    }
    try {
        auto source = dcc::import_voxel_stamp(path);
        std::string base = path.stem().string();
        if (base.empty() || base == "Stamp")
            base = "Part";
        add_saved_stamp(base, std::move(source), "Imported ",
                        dcc::detect_stamp_credit(path));
        sculpt_tool = SculptTool::stamp;
    } catch (const std::exception &e) {
        say("Cannot import " + path.filename().string() +
            " as a stamp: " + e.what());
    }
}

void Viewport::import_stamp_dialog() {
    if (auto chosen = ask_for_scene_file(); !chosen.empty())
        import_stamp_file(chosen);
}

void Viewport::ensure_brush_materials() {
    if (brush_materials_loaded)
        return;
    brush_materials_loaded = true;
    brush_materials = dcc::default_brush_materials();
    brush_material_patterns.assign(brush_materials.size(), 0);
    brush_material_pattern_images.assign(brush_materials.size(), nullptr);
    // The procedural library. Each entry's flat values are its average
    // colour, roughness and metallic (the swatch, and what a stamp's clay
    // takes); picking it in voxel Paint paints the pattern itself.
    const auto library = material_library();
    for (std::size_t li = 0; li < library.size(); ++li) {
        const auto &path = library[li];
        try {
            std::ifstream file(path, std::ios::binary);
            std::ostringstream text;
            text << file.rdbuf();
            const auto graph = dcc::material_graph_from_json(text.str());
            auto pattern = std::make_shared<const dcc::PaintPattern>(
                dcc::PaintPattern::from_graph(graph, 64));
            const auto average = pattern->average();
            dcc::BrushMaterial m;
            m.name = "Library: " +
                     (graph.name.empty() ? path.stem().string() : graph.name);
            m.base_color = average.color;
            m.roughness = average.roughness;
            m.metallic = average.metallic;
            auto info = dcc::procedural_material_info(path.stem().string());
            m.category = std::move(info.category);
            m.uses = std::move(info.uses);
            m.tags = std::move(info.tags);
            m.tags.emplace_back("patterned");
            brush_materials.push_back(std::move(m));
            brush_material_patterns.push_back(static_cast<int>(li) + 1);
            brush_material_pattern_images.push_back(std::move(pattern));
        } catch (const std::exception &) {
            // An unreadable library file just isn't offered.
        }
    }
    // Smart materials, for the library's own folder.
    smart_entries.clear();
    for (const auto &path : smart_material_library()) {
        try {
            std::ifstream file(path, std::ios::binary);
            std::ostringstream text;
            text << file.rdbuf();
            const auto smart = dcc::smart_material_from_json(text.str());
            SmartEntry entry{path, smart.name, {}};
            if (entry.name.empty())
                entry.name = path.stem().string();
            for (const auto &layer : smart.layers)
                entry.layers.push_back(layer.name);
            smart_entries.push_back(std::move(entry));
        } catch (const std::exception &) {
            // An unreadable smart material just isn't offered.
        }
    }
    // Imported texture sets, numbered after the graphs for voxel Paint.
    const auto sets = texture_set_library();
    for (std::size_t k = 0; k < sets.size(); ++k) {
        try {
            auto set = dcc::load_texture_set(sets[k]);
            auto pattern = std::make_shared<const dcc::PaintPattern>(
                dcc::PaintPattern::from_images(set.name, set.images));
            const auto average = pattern->average();
            dcc::BrushMaterial m;
            m.name = set.name;
            m.base_color = average.color;
            m.roughness = average.roughness;
            m.metallic = average.metallic;
            m.category = std::move(set.category);
            m.uses = std::move(set.uses);
            m.tags = std::move(set.tags);
            m.tags.emplace_back("patterned");
            brush_materials.push_back(std::move(m));
            brush_material_patterns.push_back(
                static_cast<int>(library.size() + k) + 1);
            brush_material_pattern_images.push_back(std::move(pattern));
        } catch (const std::exception &) {
            // A damaged copy just isn't offered.
        }
    }
    std::ifstream in(brush_materials_path(), std::ios::binary);
    if (!in)
        return;
    std::ostringstream text;
    text << in.rdbuf();
    for (auto &m : dcc::brush_materials_from_text(text.str())) {
        brush_materials.push_back(std::move(m));
        brush_material_patterns.push_back(0);
        brush_material_pattern_images.push_back(nullptr);
    }
}

void Viewport::ensure_brush_preview_atlas() {
    ensure_brush_materials();
    // The brush materials' spheres, then the smart materials' swatches.
    const std::size_t total = brush_materials.size() + smart_entries.size();
    if (brush_preview_atlas != 0 &&
        brush_preview_revision == brush_materials_revision &&
        brush_preview_count == total)
        return;
    brush_preview_revision = brush_materials_revision;
    brush_preview_count = total;
    constexpr int kPx = kBrushPreviewPixels;
    const auto rows = std::max<std::size_t>(
        1, (brush_preview_count + kBrushPreviewColumns - 1) /
               kBrushPreviewColumns);
    const int width = static_cast<int>(kBrushPreviewColumns) * kPx;
    const int height = static_cast<int>(rows) * kPx;
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(width) *
                                       static_cast<std::size_t>(height) * 4,
                                   0);
    for (std::size_t i = 0; i < brush_preview_count; ++i) {
        if (i >= brush_materials.size()) {
            // A smart material's swatch, from the browser's disk cache.
            const auto &entry = smart_entries[i - brush_materials.size()];
            std::string ignored;
            std::vector<std::uint8_t> swatch;
            try {
                swatch =
                    material_thumbnail_rgba(entry.path, true, kPx, ignored);
            } catch (const std::exception &) {
                continue;
            }
            if (swatch.size() != static_cast<std::size_t>(kPx * kPx * 4))
                continue;
            const auto ox =
                static_cast<std::size_t>(i % kBrushPreviewColumns) *
                static_cast<std::size_t>(kPx);
            const auto oy =
                static_cast<std::size_t>(i / kBrushPreviewColumns) *
                static_cast<std::size_t>(kPx);
            // Its rows bottom first; the atlas's top first.
            for (int y = 0; y < kPx; ++y)
                std::copy_n(&swatch[static_cast<std::size_t>(kPx - 1 - y) *
                                    static_cast<std::size_t>(kPx) * 4],
                            static_cast<std::size_t>(kPx) * 4,
                            &rgba[((oy + static_cast<std::size_t>(y)) *
                                       static_cast<std::size_t>(width) +
                                   ox) *
                                  4]);
            continue;
        }
        // A patterned material's sphere shows its pattern and relief, about
        // two tiles across, as voxel Paint lays it.
        dcc::BrushPreviewSurface patterned;
        if (i < brush_material_pattern_images.size() &&
            brush_material_pattern_images[i])
            patterned =
                [pattern = brush_material_pattern_images[i],
                 &m = brush_materials[i]](const std::array<float, 3> &point) {
                    const dcc::Vec3 p{point[0], point[1], point[2]};
                    constexpr float kTile = 1.F;
                    const auto byte = [](float v) {
                        return static_cast<std::uint8_t>(
                            std::lround(std::clamp(v, 0.F, 1.F) * 255.F));
                    };
                    // Outputs the pattern lacks keep the material's own.
                    dcc::VoxelPbr base;
                    for (std::size_t c = 0; c < 3; ++c)
                        base.color[c] = byte(m.base_color[c]);
                    base.roughness = byte(m.roughness);
                    base.metallic = byte(m.metallic);
                    const dcc::VoxelPbr texel =
                        pattern->material(p, p, kTile, base);
                    dcc::BrushPreviewTexel out;
                    for (std::size_t c = 0; c < 3; ++c)
                        out.base_color[c] = float(texel.color[c]) / 255.F;
                    out.roughness = float(texel.roughness) / 255.F;
                    out.metallic = float(texel.metallic) / 255.F;
                    out.height = pattern->has_height()
                                     ? pattern->height(p, p, kTile)
                                     : 0.5F;
                    return out;
                };
        const auto sphere =
            dcc::brush_material_preview(brush_materials[i], kPx, patterned);
        const auto ox = static_cast<std::size_t>(i % kBrushPreviewColumns) *
                        static_cast<std::size_t>(kPx);
        const auto oy = static_cast<std::size_t>(i / kBrushPreviewColumns) *
                        static_cast<std::size_t>(kPx);
        for (int y = 0; y < kPx; ++y)
            for (int x = 0; x < kPx; ++x) {
                const auto &c = sphere[static_cast<std::size_t>(y * kPx + x)];
                auto *out = &rgba[((oy + static_cast<std::size_t>(y)) *
                                       static_cast<std::size_t>(width) +
                                   ox + static_cast<std::size_t>(x)) *
                                  4];
                for (std::size_t k = 0; k < 4; ++k)
                    out[k] = static_cast<std::uint8_t>(
                        std::lround(std::clamp(c[k], 0.F, 1.F) * 255.F));
            }
    }
    if (brush_preview_atlas == 0)
        glGenTextures(1, &brush_preview_atlas);
    // On unit 0, never whichever unit a pass left active: a texture bound
    // there would stand in for that unit's own.
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, brush_preview_atlas);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, rgba.data());
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                    GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

void Viewport::apply_brush_material(std::size_t index) {
    ensure_brush_materials();
    if (index >= brush_materials.size())
        return;
    const auto &m = brush_materials[index];
    const auto hsv = [](const std::array<float, 3> &c) {
        return dcc::rgb_to_hsv({c[0], c[1], c[2]});
    };
    channel_hsv[kChBase] = hsv(m.base_color);
    channel_scalar[kChRoughness] = m.roughness;
    channel_scalar[kChMetallic] = m.metallic;
    channel_hsv[kChEmissive] = hsv(m.emission);
    channel_scalar[kChEmissionStrength] =
        m.emission_strength / kEmissionStrengthRange;
    channel_scalar[kChSubsurface] = m.subsurface;
    channel_hsv[kChSubsurfaceRadius] = hsv(m.subsurface_radius);
    channel_scalar[kChSubsurfaceScale] =
        m.subsurface_scale / kSubsurfaceScaleRange;
    // A material is the whole surface look: every channel it sets is
    // armed, so painting gold over lava puts the glow out. Normal and height
    // are the shape's, and stay as they were.
    for (const auto c :
         {kChBase, kChRoughness, kChMetallic, kChEmissive, kChEmissionStrength,
          kChSubsurface, kChSubsurfaceRadius, kChSubsurfaceScale})
        channel_armed[c] = true;
    brush_material_index = static_cast<int>(index);
    note_recent_material(m.name);
    // A library material is its pattern: colour, roughness and metallic per
    // texel and its height as relief. A flat material clears it.
    voxel_pattern = index < brush_material_patterns.size()
                        ? brush_material_patterns[index]
                        : 0;
    if (sculpt_on && !surface_mode)
        voxel_paint_clay = true;
    sync_clay_material();
    if (sculpt && stamp_live && !stamp_outline_only(*stamp_live)) {
        try {
            sculpt->stamp_preview(*stamp_live, &sculpt_brush);
        } catch (const std::exception &e) {
            sculpt->stamp_cancel();
            stamp_live.reset();
            say(std::string("Stamp: ") + e.what());
            return;
        }
    }
    say("Material: " + m.name);
}

void Viewport::save_brush_material() {
    ensure_brush_materials();
    dcc::BrushMaterial m;
    int number = 1;
    for (const auto &existing : brush_materials)
        if (existing.custom)
            ++number;
    m.name = "My material " + std::to_string(number);
    m.custom = true;
    m.category = dcc::kYourMaterials;
    const auto rgb = [](const dcc::ColorHsv &c) {
        const auto v = dcc::hsv_to_rgb(c);
        return std::array<float, 3>{v.r, v.g, v.b};
    };
    m.base_color = rgb(channel_hsv[kChBase]);
    m.roughness = channel_scalar[kChRoughness];
    m.metallic = channel_scalar[kChMetallic];
    m.emission = rgb(channel_hsv[kChEmissive]);
    m.emission_strength =
        channel_scalar[kChEmissionStrength] * kEmissionStrengthRange;
    m.subsurface = channel_scalar[kChSubsurface];
    m.subsurface_radius = rgb(channel_hsv[kChSubsurfaceRadius]);
    m.subsurface_scale =
        channel_scalar[kChSubsurfaceScale] * kSubsurfaceScaleRange;
    brush_materials.push_back(m);
    brush_material_patterns.resize(brush_materials.size(), 0);
    brush_material_pattern_images.resize(brush_materials.size());
    ++brush_materials_revision;
    brush_material_index = static_cast<int>(brush_materials.size()) - 1;
    std::vector<dcc::BrushMaterial> mine;
    for (const auto &existing : brush_materials)
        if (existing.custom)
            mine.push_back(existing);
    const auto path = brush_materials_path();
    std::error_code ec;
    if (!path.empty())
        std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << dcc::brush_materials_to_text(mine);
    say(out ? "Saved as " + m.name
            : "Saved as " + m.name + " for this session (could not write " +
                  path.string() + ")");
}

void Viewport::ensure_brush_presets() {
    if (brush_presets_loaded)
        return;
    brush_presets_loaded = true;
    brush_presets = dcc::default_brush_presets();
    std::ifstream in(brush_presets_path(), std::ios::binary);
    if (!in)
        return;
    std::ostringstream text;
    text << in.rdbuf();
    for (auto &p : dcc::brush_presets_from_text(text.str()))
        brush_presets.push_back(std::move(p));
}

void Viewport::apply_brush_preset(std::size_t index) {
    ensure_brush_presets();
    if (index >= brush_presets.size())
        return;
    const auto &p = brush_presets[index];
    brush_hardness = p.hardness;
    brush_opacity = p.opacity;
    brush_spacing = p.spacing;
    paint_scatter = p.scatter;
    paint_size_jitter = p.size_jitter;
    paint_random_turn = p.random_turn;
    paint_dynamics = p.dynamics;
    brush_preset_index = static_cast<int>(index);
    say("Brush: " + p.name);
}

void Viewport::save_brush_preset() {
    ensure_brush_presets();
    dcc::BrushPreset p;
    int number = 1;
    for (const auto &existing : brush_presets)
        if (existing.custom)
            ++number;
    p.name = "My brush " + std::to_string(number);
    p.custom = true;
    p.hardness = brush_hardness;
    p.opacity = brush_opacity;
    p.spacing = brush_spacing;
    p.scatter = paint_scatter;
    p.size_jitter = paint_size_jitter;
    p.random_turn = paint_random_turn;
    p.dynamics = paint_dynamics;
    brush_presets.push_back(p);
    brush_preset_index = static_cast<int>(brush_presets.size()) - 1;
    std::vector<dcc::BrushPreset> mine;
    for (const auto &existing : brush_presets)
        if (existing.custom)
            mine.push_back(existing);
    const auto path = brush_presets_path();
    std::error_code ec;
    if (!path.empty())
        std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << dcc::brush_presets_to_text(mine);
    say(out ? "Saved brush as " + p.name
            : "Saved brush as " + p.name +
                  " for this session (could not write " + path.string() + ")");
}

std::vector<Viewport::WorkspaceControl> Viewport::brush_material_controls() {
    ensure_brush_materials();
    std::vector<WorkspaceControl> out;
    WorkspaceControl pick;
    const bool known = brush_material_index >= 0 &&
                       static_cast<std::size_t>(brush_material_index) <
                           brush_materials.size();
    pick.label =
        "Material: " +
        (known
             ? brush_materials[static_cast<std::size_t>(brush_material_index)]
                   .name
             : std::string("custom"));
    if (known) {
        const auto &c =
            brush_materials[static_cast<std::size_t>(brush_material_index)]
                .base_color;
        pick.has_swatch = true;
        pick.swatch = {c[0], c[1], c[2]};
    }
    pick.menu_chevron = true;
    pick.active = material_library_open;
    pick.hint = "The material library: browse by category, search uses and "
                "tags, hover for a material's channels; a click sets and arms "
                "colour, roughness, metallic, emission and subsurface";
    pick.press = [this] { open_material_library(!material_library_open); };
    out.push_back(std::move(pick));
    WorkspaceControl save;
    save.label = "Save as new material";
    save.hint = "Keep the brush's current values as a material of your own";
    save.press = [this] { save_brush_material(); };
    out.push_back(std::move(save));
    return out;
}

} // namespace formwright_viewport
