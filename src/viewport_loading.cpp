// Opening a file: the window comes up first and shows how the load is going,
// the file is read on a worker thread, and what the import could not carry
// over is listed afterwards in a panel instead of on a console nobody sees.
#include "crash_log.hpp"
#include "dcc/surface_relief.hpp"
#include "viewport_app.hpp"

#include "dcc/blend_io.hpp"
#include "dcc/paint_binding.hpp"
#include "dcc/scene_load.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <iostream>
#include <optional>
#include <sstream>
#include <string_view>
#include <thread>

namespace formwright_viewport {

void Viewport::LoadState::set_stage(std::string text, double from, double to) {
    const std::lock_guard lock(mutex);
    stage = std::move(text);
    done = total = 0;
    set_fraction(from, to);
}

void Viewport::LoadState::set_fraction(double from, double to) {
    if (from != fraction || to != next)
        step_started = formwright_sdl::ticks();
    fraction = from;
    next = to;
}

namespace {

// Where each part of opening a file sits on the one bar, by rough share of
// the time it takes.
constexpr double kBlendRead = 0.10, kBlendObjects = 0.85, kBindEnd = 0.98;
constexpr double kProjectRead = 0.55;

} // namespace

// Runs on the loading thread. Touches only the scene members setup() fills
// in; the main thread draws the loading screen meanwhile and reads `state`.
void Viewport::load_scene_for_setup(LoadState &state) {
    dcc::GltfImportReport import_report;
    bool saved_preview = false; // the project stored its scene
    auto preview_extension = preview.extension().string();
    std::transform(preview_extension.begin(), preview_extension.end(),
                   preview_extension.begin(), [](unsigned char c) {
                       return static_cast<char>(std::tolower(c));
                   });
    if (!preview.empty() && preview_extension == ".andcc") {
        state.set_stage("Reading the project", 0.0, kProjectRead);
        // A recovery copy newer than the project is what the last session
        // left when it did not end cleanly: open that
        // (Viewport::recovery_path).
        auto source = preview;
        {
            const auto recovery =
                preview.parent_path() /
                (preview.stem().string() + ".recovery.andcc");
            std::error_code e1, e2;
            const bool have = std::filesystem::exists(recovery, e1);
            if (have && (!std::filesystem::exists(preview, e2) ||
                         std::filesystem::last_write_time(recovery, e1) >
                             std::filesystem::last_write_time(preview, e2))) {
                source = recovery;
                opened_recovery = true;
            }
        }
        auto loaded = dcc::load_project(source);
        opened_from_backup = loaded.recovered_from_backup;
        opened_project = std::move(loaded.project);
        if (const auto it =
                opened_project->extensions.find("paint.recent_colors");
            it != opened_project->extensions.end())
            load_recent_colors(it->second);
        load_voxel_records(*opened_project);
        if (const auto it = opened_project->extensions.find("stamp.credits");
            it != opened_project->extensions.end())
            project_credits = dcc::parse_stamp_credits(std::string_view(
                reinterpret_cast<const char *>(it->second.data()),
                it->second.size()));
        // Moved, not copied: the project keeps no second copy of the scene
        // (geometry and every texture, often gigabytes). Saving rebuilds it
        // from `scene`, and nothing else reads it.
        saved_preview = opened_project->preview_scene.has_value();
        if (saved_preview) {
            scene = std::move(*opened_project->preview_scene);
            opened_project->preview_scene.reset();
            // Meshes' voxel paint (saved by write_project), when it still
            // lines up with the vertices.
            scene.vertex_materials.clear();
            if (const auto stored = opened_project->volumes.find(
                    std::string(kVertexPaintBlob));
                stored != opened_project->volumes.end()) {
                // 20 bytes a vertex; 16 before surface detail, which reads
                // as none.
                const auto &bytes = stored->second;
                const auto count = scene.vertices.size();
                constexpr auto kNow = sizeof(dcc::PreviewVertexMaterial);
                constexpr std::size_t kFirst = 16;
                if (bytes.size() == count * kNow) {
                    scene.vertex_materials.resize(count);
                    std::memcpy(scene.vertex_materials.data(), bytes.data(),
                                bytes.size());
                } else if (bytes.size() == count * kFirst) {
                    scene.vertex_materials.resize(count);
                    for (std::size_t i = 0; i < count; ++i)
                        std::memcpy(scene.vertex_materials[i].data(),
                                    bytes.data() + i * kFirst, kFirst);
                }
            }
            // Custom relief layers the vertices name (write_snapshot). A
            // layer that cannot be read leaves its vertices unrelieved.
            scene.reliefs.clear();
            if (const auto names =
                    opened_project->extensions.find("scene.relief_objects");
                names != opened_project->extensions.end()) {
                std::istringstream lines(
                    std::string(names->second.begin(), names->second.end()));
                std::string name;
                while (std::getline(lines, name) &&
                       scene.reliefs.size() < dcc::kMaxPreviewReliefs) {
                    dcc::PreviewRelief relief{name, nullptr};
                    if (const auto blob = opened_project->volumes.find(
                            "scene_relief/" +
                            std::to_string(scene.reliefs.size() + 1));
                        blob != opened_project->volumes.end()) {
                        try {
                            relief.field =
                                std::make_shared<const dcc::SurfaceRelief>(
                                    dcc::SurfaceRelief::decode(blob->second));
                        } catch (const std::exception &) {
                            relief.field.reset();
                        }
                    }
                    scene.reliefs.push_back(std::move(relief));
                }
            }
            dcc::compact_preview_reliefs(scene);
        } else {
            scene = dcc::load_scene_file(preview, &import_report);
        }
    } else if (dcc::is_blend_path(preview)) {
        // Read directly so the Impasto paint stacks come too: they become the
        // open project's paint, shown now and editable in Paint mode.
        dcc::BlendImportReport blend_report;
        dcc::BlendImportOptions options;
        options.cancel = &state.cancel;
        options.progress = [&state](const dcc::BlendImportProgress &at) {
            const std::lock_guard lock(state.mutex);
            state.stage = at.stage;
            state.done = at.done;
            state.total = at.total;
            const auto span = [](double f) {
                return kBlendRead + (kBlendObjects - kBlendRead) * f;
            };
            if (at.fraction < 0.0)
                state.set_fraction(0.0, kBlendRead);
            else
                state.set_fraction(span(at.fraction), span(at.next));
        };
        scene = dcc::import_blend(preview, options, &blend_report);
        dcc::frame_preview_scene(scene);
        import_notes = std::move(blend_report.warnings);
        if (!blend_report.painted.empty()) {
            opened_project = dcc::Project{};
            opened_project->painted = std::move(blend_report.painted);
        }
    } else {
        if (!preview.empty())
            state.set_stage("Reading the scene", 0.0, kBindEnd);
        scene = preview.empty()
                    ? dcc::make_cube_preview()
                    : dcc::load_scene_file(preview, &import_report);
    }
    // Older saves retained replaced mesh buffers after edits. No live undo
    // references exist during loading, so discard only unreferenced storage.
    state.set_stage("Removing unused preview geometry");
    dcc::compact_preview_geometry(scene);
    std::size_t light_nodes = 0, camera_nodes = 0;
    for (const auto &object : scene.objects) {
        if (object.type == dcc::PreviewObjectType::light)
            ++light_nodes;
        if (object.type == dcc::PreviewObjectType::camera)
            ++camera_nodes;
    }
    while (light_nodes++ < scene.lights.size())
        scene.objects.push_back({"Light", 0, 0, -1,
                                 dcc::PreviewNodeKind::object,
                                 dcc::PreviewObjectType::light, false, false});
    while (scene.cameras.size() < camera_nodes)
        scene.cameras.push_back({});
    while (camera_nodes++ < scene.cameras.size())
        scene.objects.push_back(
            {"Camera", 0, 0, -1, dcc::PreviewNodeKind::object,
             dcc::PreviewObjectType::camera, false, false});
    // Saved paint onto the textures Material mode samples: seconds for a
    // stack of 4K Impasto layers, so here behind the loading screen rather
    // than in setup, where it froze the window.
    // A project saved with its textures already bound skips this: they are
    // exactly what binding would produce, and it composited every stack again.
    const bool already_bound =
        opened_project && opened_project->painted_bound && saved_preview;
    if (opened_project && !opened_project->painted.empty() && !already_bound) {
        const double from =
            dcc::is_blend_path(preview) ? kBlendObjects : kProjectRead;
        state.set_stage("Binding paint layers", from, from);
        static_cast<void>(dcc::apply_painted_materials(
            scene, opened_project->painted,
            [&](std::size_t done, std::size_t total) {
                const auto at = [&](std::size_t k) {
                    return from + (kBindEnd - from) * static_cast<double>(k) /
                                      static_cast<double>(
                                          std::max<std::size_t>(total, 1));
                };
                const std::lock_guard lock(state.mutex);
                state.stage = "Binding paint layers   (" +
                              std::to_string(std::min(done + 1, total)) +
                              " of " + std::to_string(total) + ")";
                state.set_fraction(at(done), at(std::min(done + 1, total)));
            }));
    }
    // Whatever path got here, the textures now show every saved stack.
    painted_textures_bound = true;
    state.set_stage("Preparing the scene", kBindEnd, 1.0);
    seam_path = preview.empty()
                    ? std::filesystem::path("formwright_default.seams.andcc")
                    : std::filesystem::path(preview.string() + ".seams.andcc");
    seam_source =
        dcc::content_address(
            {reinterpret_cast<const std::uint8_t *>(scene.vertices.data()),
             scene.vertices.size() * sizeof(dcc::PreviewVertex)}) +
        dcc::content_address(
            {reinterpret_cast<const std::uint8_t *>(scene.indices.data()),
             scene.indices.size() * sizeof(std::uint32_t)});
    if (std::filesystem::exists(seam_path)) {
        try {
            const auto marks = dcc::load_project(seam_path);
            if (marks.project.seam_source == seam_source)
                scene.seams = marks.project.seams;
            else
                std::cerr << "Seam marks belong to different source geometry; "
                             "keeping imported marks\n";
        } catch (const std::exception &error) {
            std::cerr << "Cannot restore seam marks: " << error.what() << '\n';
        }
    }
    for (const auto &warning : import_report.warnings)
        std::cout << "  import: " << warning << '\n';
    import_notes.insert(import_notes.end(), import_report.warnings.begin(),
                        import_report.warnings.end());
    std::cout << "Loaded " << scene.vertices.size() << " vertices, "
              << scene.indices.size() / 3 << " triangles, "
              << scene.textures.size() << " textures, " << scene.lights.size()
              << " lights, " << scene.objects.size() << " objects\n";
    for (const auto &object : scene.objects)
        std::cout << "  " << object.name << " draws " << object.first_draw
                  << "+" << object.draw_count << '\n';
    std::cout << std::flush;
}

bool Viewport::load_with_progress() {
    LoadState state;
    state.started = formwright_sdl::ticks();
    state.set_stage(preview.empty() ? std::string("Starting")
                                    : std::string("Opening"),
                    0.0, kBlendRead);
    std::thread worker([this, &state] {
        try {
            load_scene_for_setup(state);
        } catch (...) {
            state.error = std::current_exception();
        }
        state.finished = true;
    });
    bool quit = false;
    // A short load (the default cube, a small file) never shows the screen.
    constexpr std::uint64_t kShowAfterMs = 150;
    while (!state.finished) {
        SDL_Event event{};
        while (SDL_PollEvent(&event)) {
            formwright_crash::input_seen();
            if (event.type == SDL_QUIT) {
                quit = true;
                state.cancel = true;
            } else if (event.type == SDL_KEYDOWN &&
                       formwright_sdl::key_sym(event) == SDLK_ESCAPE) {
                state.cancel = true;
            }
        }
        if (formwright_sdl::ticks() - state.started >= kShowAfterMs)
            draw_loading_screen(state,
                                "Opening " + preview.filename().string());
        else
            SDL_Delay(10);
    }
    worker.join();
    if (state.error) {
        // The window goes before the error reaches viewport_entry, which opens
        // an empty session in a fresh one. The font atlas is a static, and
        // its texture dies with this context: kept, the fresh session drew
        // no text.
        ui_fonts_release();
        SDL_GL_DeleteContext(context);
        SDL_DestroyWindow(window);
        SDL_Quit();
        context = nullptr;
        window = nullptr;
        if (quit)
            return false;
        std::rethrow_exception(state.error);
    }
    load_seconds =
        static_cast<double>(formwright_sdl::ticks() - state.started) / 1000.0;
    state.set_stage("Preparing the viewport", 1.0, 1.0);
    draw_loading_screen(state, "Opening " + preview.filename().string());
    show_import_notes = !import_notes.empty();
    return true;
}

void Viewport::draw_loading_screen(LoadState &state,
                                   const std::string &title) {
    watch_theme();
    std::string stage;
    std::size_t done{}, total{};
    double fraction{}, next{};
    std::uint64_t step_started{};
    {
        const std::lock_guard lock(state.mutex);
        stage = state.stage;
        done = state.done;
        total = state.total;
        fraction = state.fraction;
        next = state.next;
        step_started = state.step_started;
    }
    int width{}, height{};
    drawable_size(width, height);
    int fb_w{}, fb_h{};
    framebuffer_size(fb_w, fb_h);
    glViewport(0, 0, fb_w, fb_h);
    glClearColor(kCanvas.r, kCanvas.g, kCanvas.b, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    std::string line = stage;
    if (total > 0 && line.find('(') == std::string::npos)
        line += "   (" + std::to_string(done) + " of " +
                std::to_string(total) + " objects)";
    const auto now = formwright_sdl::ticks();
    LoadingBar bar;
    if (fraction >= 0.0) {
        // Steps take from milliseconds to seconds and no estimate knows which,
        // so a step creeps toward its end while it runs, closing in on it but
        // never reaching it, and the bar eases toward that. It never moves
        // back.
        const double in_step =
            static_cast<double>(now - step_started) / 1000.0;
        const double aim = fraction + std::max(next - fraction, 0.0) * 0.9 *
                                          (1.0 - std::exp(-in_step / 1.5));
        const double dt =
            state.shown_at == 0
                ? 0.0
                : static_cast<double>(now - state.shown_at) / 1000.0;
        state.shown_at = now;
        const auto eased = static_cast<float>(
            state.shown + (aim - state.shown) * (1.0 - std::exp(-dt / 0.15)));
        state.shown = std::clamp(std::max(state.shown, eased), 0.F, 1.F);
        bar.to = state.shown;
    } else {
        // No count yet: a block sweeping the bar says the load is alive.
        const float t = static_cast<float>(now % 1400) / 1400.F;
        bar.from = std::max(0.F, 1.22F * t - 0.22F);
        bar.to = std::min(1.F, 1.22F * t);
    }
    const std::string elapsed = std::to_string((now - state.started) / 1000) +
                                " s" +
                                (!state.cancellable ? ""
                                 : state.cancel     ? "   cancelling..."
                                                    : "   Esc cancels");
    draw_loading_card(title, line, bar, elapsed, width, height);
    make_frame_opaque();
    SDL_GL_SwapWindow(window);
}

// The card itself, over whatever is on screen: the loading screen draws it
// on a cleared frame, the F11 preview over the running viewport.
void Viewport::draw_loading_card(const std::string &title,
                                 const std::string &line, LoadingBar bar,
                                 const std::string &elapsed, int width,
                                 int height, float region_width) {
    const auto &look = theme.loading;
    const float w =
        region_width > 0.F ? region_width : static_cast<float>(width);
    const float h = static_cast<float>(height);
    const float card_w = std::min(look.card_width, std::max(1.F, w - 48.F));
    const float card_h = look.card_height;
    const float x = (w - card_w) * 0.5F;
    const float y = std::max(16.F, (h - card_h) * 0.5F - 24.F);
    draw_glass_card(x, y, card_w, card_h, width, height);
    std::vector<UiVertex> ui;
    const float pad = 28.F;
    if (look.logo) {
        ui_icon(ui, x + pad, y + 26.F, 30.F, kBrandLogo, kFg);
        ui_text(ui, x + pad + 42.F, y + 30.F, "Formwright", kFg.r, kFg.g, kFg.b,
                0.92F, 1.F);
    }
    const float text_y = y + (look.logo ? 82.F : 34.F);
    ui_text(ui, x + pad, text_y,
            clip_text(title, card_w - pad * 2.F, look.title_size), kFg.r,
            kFg.g, kFg.b, 1.F, look.title_size);
    ui_text(ui, x + pad, text_y + 30.F,
            clip_text(line, card_w - pad * 2.F, look.text_size),
            kFgSecondary.r, kFgSecondary.g, kFgSecondary.b, 0.72F,
            look.text_size);
    // The bar is a groove: a dark track with a lit lower lip, and a fill
    // with a sheen along its top.
    const float bar_y = text_y + 66.F, bar_w = card_w - pad * 2.F;
    ui_round_rect(ui, x + pad, bar_y, bar_w, 6.F, 3.F, 0.F, 0.F, 0.F, 0.32F);
    ui_rect(ui, x + pad + 3.F, bar_y + 6.F, bar_w - 6.F, 1.F, 1.F, 1.F, 1.F,
            0.07F);
    const float from = bar_w * std::clamp(bar.from, 0.F, 1.F);
    const float to = bar_w * std::clamp(bar.to, 0.F, 1.F);
    if (to - from >= 1.F) {
        ui_round_rect(ui, x + pad + from, bar_y, to - from, 6.F, 3.F,
                      look.bar.r, look.bar.g, look.bar.b, 1.F);
        if (to - from > 6.F)
            ui_rect(ui, x + pad + from + 3.F, bar_y + 1.F, to - from - 6.F,
                    1.5F, 1.F, 1.F, 1.F, 0.35F);
    }
    ui_text(ui, x + pad, bar_y + 18.F, elapsed, kFgSecondary.r, kFgSecondary.g,
            kFgSecondary.b, 0.5F, 0.8F);
    // The public edition's credit, centred under the card on the backdrop.
    if (look.logo) {
        constexpr std::string_view credit =
            "Brought to you by FML: Formwright Material Labs";
        const float credit_w = text_width(credit, 0.8F);
        if (credit_w < w - 32.F && y + card_h + 40.F < h)
            ui_text(ui, x + (card_w - credit_w) * 0.5F, y + card_h + 18.F,
                    std::string(credit), kFgSecondary.r, kFgSecondary.g,
                    kFgSecondary.b, 0.5F, 0.8F);
    }
    draw_ui_batch(ui, width, height);
}

void Viewport::draw_splash(int width, int height) {
    const float w = static_cast<float>(width), h = static_cast<float>(height);
    const float card_w = std::min(440.F, std::max(1.F, w - 48.F));
    const float card_h = 280.F;
    const float x = (w - card_w) * 0.5F;
    const float y = std::max(16.F, (h - card_h) * 0.5F - 24.F);
    draw_glass_card(x, y, card_w, card_h, width, height);
    std::vector<UiVertex> ui;
    const float logo = 104.F;
    ui_icon(ui, x + (card_w - logo) * 0.5F, y + 34.F, logo, kBrandLogo, kFg);
    const char *name = "Formwright";
    const float name_scale = 1.9F;
    ui_text(ui, x + (card_w - text_width(name, name_scale)) * 0.5F, y + 154.F,
            name, kFg.r, kFg.g, kFg.b, 0.95F, name_scale);
    constexpr std::string_view credit =
        "Brought to you by FML: Formwright Material Labs";
    ui_text(ui, x + (card_w - text_width(credit, 0.8F)) * 0.5F, y + 214.F,
            std::string(credit), kFgSecondary.r, kFgSecondary.g,
            kFgSecondary.b, 0.6F, 0.8F);
    draw_ui_batch(ui, width, height);
}

void Viewport::draw_glass_card(float x, float y, float w, float h, int width,
                               int height) {
    int fb_w{}, fb_h{};
    framebuffer_size(fb_w, fb_h);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glUseProgram(glass_card_pipe);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D,
                  splash_texture != 0 ? splash_texture : ui_fonts_texture());
    glUniform1i(glGetUniformLocation(glass_card_pipe, "backdrop"), 0);
    glUniform2f(glGetUniformLocation(glass_card_pipe, "backdrop_size"),
                static_cast<float>(std::max(splash_width, 1)),
                static_cast<float>(std::max(splash_height, 1)));
    glUniform2f(glGetUniformLocation(glass_card_pipe, "screen"),
                static_cast<float>(width), static_cast<float>(height));
    glUniform2f(glGetUniformLocation(glass_card_pipe, "framebuffer"),
                static_cast<float>(fb_w), static_cast<float>(fb_h));
    const auto uniform = [&](const char *name) {
        return glGetUniformLocation(glass_card_pipe, name);
    };
    const auto &look = theme.loading;
    glUniform4f(uniform("card"), x, y, w, h);
    glUniform1f(uniform("radius"), look.radius);
    glUniform1f(uniform("time"),
                static_cast<float>(formwright_sdl::ticks() % 600000) / 1000.F);
    glUniform3f(uniform("backdrop_colour"), look.backdrop.r, look.backdrop.g,
                look.backdrop.b);
    glUniform3f(uniform("card_colour"), look.card.r, look.card.g, look.card.b);
    for (const auto &[name, value] :
         {std::pair{"backdrop_image", look.backdrop_image},
          {"backdrop_blur", look.backdrop_blur},
          {"glow", look.glow},
          {"glass", look.glass},
          {"glass_blur", look.glass_blur},
          {"glass_tint", look.glass_tint},
          {"refraction", look.refraction},
          {"bevel", look.bevel},
          {"rim", look.rim},
          {"shadow", look.shadow},
          {"shadow_offset", look.shadow_offset},
          {"sheen", look.sheen}})
        glUniform1f(uniform(name), value);
    glBindVertexArray(glass_vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

void Viewport::run_blocking(const std::string &title,
                            const std::function<void(LoadState &)> &work,
                            bool cancellable) {
    LoadState state;
    state.cancellable = cancellable;
    state.started = formwright_sdl::ticks();
    std::thread worker([&] {
        try {
            work(state);
        } catch (...) {
            state.error = std::current_exception();
        }
        state.finished = true;
    });
    // Events are drained so the window stays responsive; nothing they ask for
    // happens until the work is done. A close is remembered.
    constexpr std::uint64_t kShowAfterMs = 250;
    while (!state.finished) {
        SDL_Event event{};
        while (SDL_PollEvent(&event)) {
            formwright_crash::input_seen();
            if (event.type == SDL_QUIT) {
                if (cancellable)
                    state.cancel = true;
                request_exit();
            } else if (cancellable && event.type == SDL_KEYDOWN &&
                       formwright_sdl::key_sym(event) == SDLK_ESCAPE) {
                state.cancel = true;
            }
        }
        if (formwright_sdl::ticks() - state.started >= kShowAfterMs)
            draw_loading_screen(state, title);
        else
            SDL_Delay(5);
    }
    worker.join();
    if (state.error)
        std::rethrow_exception(state.error);
}

// The UI pipeline over `ui`, for screens drawn before the scene exists.
void Viewport::draw_ui_batch(const std::vector<UiVertex> &ui, int width,
                             int height, GLuint image) {
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(ui_pipe);
    (void)width;
    (void)height;
    const auto screen = ui_screen();
    int fb_w{}, fb_h{};
    framebuffer_size(fb_w, fb_h);
    glUniform2f(glGetUniformLocation(ui_pipe, "screen"), screen[0], screen[1]);
    glUniform2f(glGetUniformLocation(ui_pipe, "framebuffer"),
                static_cast<float>(fb_w), static_cast<float>(fb_h));
    glUniform1i(glGetUniformLocation(ui_pipe, "ui_atlas"), 0);
    glUniform1i(glGetUniformLocation(ui_pipe, "icon_atlas"), 1);
    glUniform1i(glGetUniformLocation(ui_pipe, "blur_map"), 2);
    glUniform1i(glGetUniformLocation(ui_pipe, "splash_map"), 3);
    glUniform1f(glGetUniformLocation(ui_pipe, "panel_dim"), kPanelDim);
    bind_ui_glass();
    glUniform1f(glGetUniformLocation(ui_pipe, "panel_opacity"), kPanelOpacity);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, ui_fonts_texture());
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, icon_atlas);
    // No glass yet; every sampler still gets a real texture.
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D,
                  splash_texture != 0 ? splash_texture : ui_fonts_texture());
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, image != 0            ? image
                                 : splash_texture != 0 ? splash_texture
                                                       : ui_fonts_texture());
    glBindVertexArray(ui_vao);
    glBindBuffer(GL_ARRAY_BUFFER, ui_vbo);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(ui.size() * sizeof(UiVertex)),
                 ui.data(), GL_DYNAMIC_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(ui.size()));
    glBindVertexArray(0);
    glActiveTexture(GL_TEXTURE0);
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
}

Viewport::NotesLayout Viewport::import_notes_layout() const {
    int width{}, height{};
    const_cast<Viewport *>(this)->drawable_size(width, height);
    NotesLayout box;
    box.w = std::min(900.F, static_cast<float>(width) - 64.F);
    box.rows = std::clamp(
        static_cast<int>((static_cast<float>(height) - 260.F) / 22.F), 3, 24);
    box.h = 134.F + static_cast<float>(box.rows) * 22.F;
    box.x = (static_cast<float>(width) - box.w) * 0.5F;
    box.y = (static_cast<float>(height) - box.h) * 0.5F;
    return box;
}

void Viewport::draw_import_notes(std::vector<UiVertex> &ui) {
    if (!show_import_notes)
        return;
    int width{}, height{};
    drawable_size(width, height);
    const auto box = import_notes_layout();
    ui_rect(ui, 0.F, 0.F, static_cast<float>(width),
            static_cast<float>(height), 0.F, 0.F, 0.F, 0.55F);
    ui_round_rect(ui, box.x, box.y, box.w, box.h, 12.F, kElevated.r,
                  kElevated.g, kElevated.b, 0.97F, 2.F);
    const float pad = 26.F;
    char seconds[32];
    std::snprintf(seconds, sizeof seconds, "%.1f s", load_seconds);
    ui_text(
        ui, box.x + pad, box.y + pad - 4.F,
        clip_text("Opened " + preview.filename().string() + " in " + seconds,
                  box.w - pad * 2.F, 1.15F),
        kFg.r, kFg.g, kFg.b, 1.F, 1.15F);
    ui_text(ui, box.x + pad, box.y + pad + 26.F,
            std::to_string(import_notes.size()) +
                (import_notes.size() == 1 ? " thing" : " things") +
                " did not come across exactly:",
            kFgSecondary.r, kFgSecondary.g, kFgSecondary.b, 1.F, 0.9F);
    const int count = static_cast<int>(import_notes.size());
    import_notes_scroll =
        std::clamp(import_notes_scroll, 0, std::max(0, count - box.rows));
    for (int i = 0; i < box.rows && import_notes_scroll + i < count; ++i)
        ui_text(ui, box.x + pad,
                box.y + pad + 58.F + static_cast<float>(i) * 22.F,
                clip_text(import_notes[static_cast<std::size_t>(
                              import_notes_scroll + i)],
                          box.w - pad * 2.F, 0.85F),
                kFg.r, kFg.g, kFg.b, 0.9F, 0.85F);
    std::string hint = "Esc or Enter closes";
    if (count > box.rows)
        hint +=
            "     j k or wheel scrolls   (" +
            std::to_string(import_notes_scroll + 1) + "-" +
            std::to_string(std::min(count, import_notes_scroll + box.rows)) +
            " of " + std::to_string(count) + ")";
    ui_text(ui, box.x + pad, box.y + box.h - pad - 8.F, hint, kMuted.r,
            kMuted.g, kMuted.b, 1.F, 0.8F);
}

bool Viewport::import_notes_event(const SDL_Event &event) {
    if (!show_import_notes)
        return false;
    const int page = import_notes_layout().rows;
    if (event.type == SDL_KEYDOWN) {
        const auto key = formwright_sdl::key_sym(event);
        if (key == SDLK_ESCAPE || key == SDLK_RETURN || key == SDLK_KP_ENTER ||
            key == SDLK_SPACE)
            show_import_notes = false;
        else if (key == SDLK_j || key == SDLK_DOWN)
            ++import_notes_scroll;
        else if (key == SDLK_k || key == SDLK_UP)
            --import_notes_scroll;
        else if (key == SDLK_PAGEDOWN)
            import_notes_scroll += page;
        else if (key == SDLK_PAGEUP)
            import_notes_scroll -= page;
        return true;
    }
    if (event.type == SDL_MOUSEWHEEL) {
        import_notes_scroll -= formwright_sdl::wheel_y(event) > 0 ? 3 : -3;
        return true;
    }
    if (event.type == SDL_MOUSEBUTTONDOWN) {
        show_import_notes = false;
        return true;
    }
    return event.type == SDL_TEXTINPUT || event.type == SDL_KEYUP ||
           event.type == SDL_MOUSEBUTTONUP;
}

// --- the live theme ------------------------------------------------------

// The defaults, written fresh at every start as references; theme.json and
// glass_card.frag are the user's and are only ever read.
void Viewport::start_theme() {
    const auto folder = theme_folder();
    if (folder.empty())
        return;
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    std::ofstream(folder / "theme.default.json") << theme_to_json(Theme{});
    std::ofstream(folder / "glass_card.default.frag")
        << glass_card_fragment_default();
    theme_watch = FileWatch(folder / "theme.json");
    shader_watch = FileWatch(folder / "glass_card.frag");
    watch_theme();
}

void Viewport::watch_theme() {
    // The palette globals follow the theme every frame; a slider moved in
    // Lookdev shows at once.
    apply_theme(theme);
    const auto now = formwright_sdl::ticks();
    if (theme_checked != 0 && now - theme_checked < 400)
        return;
    theme_checked = now;
    const auto read = [](const std::filesystem::path &path) {
        std::ifstream in(path, std::ios::binary);
        std::ostringstream text;
        text << in.rdbuf();
        return in ? std::optional<std::string>(text.str()) : std::nullopt;
    };
    if (theme_watch.changed()) {
        const auto text = read(theme_watch.path());
        if (!text) {
            theme = Theme{};
            say("Theme: defaults (no theme.json)");
        } else {
            try {
                std::string notes;
                theme = theme_from_json(*text, Theme{}, notes);
                theme_error.clear();
                say("Theme reloaded" + (notes.empty() ? "" : "   " + notes));
            } catch (const std::exception &error) {
                theme_error = std::string("theme.json: ") + error.what();
                say_error(theme_error);
            }
        }
    }
    if (shader_watch.changed()) {
        const auto text = read(shader_watch.path());
        try {
            const GLuint program = glass_card_program(
                text ? text->c_str() : glass_card_fragment_default());
            glDeleteProgram(glass_card_pipe);
            glass_card_pipe = program;
            shader_error.clear();
            say(text ? "glass_card.frag reloaded"
                     : "glass_card.frag gone: the built-in shader again");
        } catch (const std::exception &error) {
            // The last program that compiled stays.
            std::string message = error.what();
            message = message.substr(0, message.find_first_of("\r\n"));
            shader_error = "glass_card.frag: " + message;
            say_error(shader_error);
        }
    }
}

void Viewport::bind_ui_glass() {
    const auto u = [&](const char *name) {
        return glGetUniformLocation(ui_pipe, name);
    };
    const auto screen = ui_screen();
    glUniform2f(u("screen_size"), screen[0], screen[1]);
    int mx{}, my{}, px{}, py{};
    formwright_sdl::mouse_state(&mx, &my);
    scale_mouse(mx, my, px, py);
    glUniform2f(u("pointer"), static_cast<float>(px), static_cast<float>(py));
    const auto &g = kGlass;
    glUniform4f(u("glass_a"), g.frost, g.refraction, g.thickness,
                g.dispersion);
    glUniform4f(u("glass_b"), g.adapt, g.glint, g.glint_size, g.rim);
    glUniform4f(u("glass_c"), g.bevel, g.shadow, g.shadow_size, 0.F);
    glUniform1i(u("scene_map"), 4);
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D,
                  glass_tex[0] != 0 ? glass_tex[0] : ui_fonts_texture());
    glActiveTexture(GL_TEXTURE0);
}

} // namespace formwright_viewport
