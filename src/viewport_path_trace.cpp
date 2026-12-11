// Path tracing in the viewport (dcc/path_trace.hpp), two ways:
//
// - Path Traced shading (Z, 5) traces the live view the way Cycles' viewport
//   does: a worker accumulates samples at reduced resolution, any camera
//   change restarts the image, and scene edits are recaptured once they
//   settle. Grid, gizmos and outlines still draw over it.
// - F12 opens a render view that traces the current view at full resolution
//   into a window-filling image that can be saved.
//
// Everything a worker reads is copied from the viewport first -- the display
// scene, object matrices, visibility, a live sculpt, and a live paint
// session's targets read back from the GPU -- so editing can go on behind
// it. Dropping a job cancels its worker and joins it.
#include "crash_log.hpp"
#include "dcc/render_output.hpp"
#include "dcc/surface_relief.hpp"
#include "viewport_app.hpp"

#include "dcc/project.hpp"
#include "dcc/realtime_render.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>
#include <utility>

namespace formwright_viewport {

namespace {

// Sharper than the viewport's 256x128 probe: a path tracer sees the sun
// disc directly in every glossy reflection.
constexpr std::uint32_t kRenderEnvWidth = 1024;
constexpr std::uint32_t kRenderEnvHeight = 512;
// The steps the viewport sample limit moves through.
constexpr std::array<std::uint32_t, 12> kSampleSteps{
    1, 2, 4, 8, 10, 16, 32, 64, 128, 256, 512, 1024};
// Scene edits are recaptured at most this often, and never mid-stroke.
constexpr std::uint32_t kLiveCaptureMs = 250;
constexpr double kPublishSeconds = 0.25;
// GPU passes an F12 render runs per frame, and how often (ms) a GPU film is
// read back and handed over for display while it refines.
// The F12 render keeps each frame's GPU work near this many milliseconds so
// the window stays responsive, and reads back at most this often.
constexpr double kGpuRenderFrameMs = 30.0;
constexpr std::uint32_t kGpuRenderPublishMs = 500;
constexpr std::uint32_t kGpuLivePublishMs = 100;
// The live view's share of a frame for extra hardware passes (60 Hz is 16).
constexpr double kGpuLiveFrameMs = 10.0;
// How long the camera must be still before the live trace returns to full
// resolution, in ms.
constexpr std::uint64_t kLiveSettleMs = 150;
constexpr auto kLivePublishInterval = std::chrono::milliseconds(100);
constexpr float kBarH = 30.F;
constexpr float kRenderHeaderH = 48.F;

// The clay a live sculpt is drawn with; see render_scene.
constexpr dcc::Vec3 kSculptClay{dcc::kSculptClayAlbedo, dcc::kSculptClayAlbedo,
                                dcc::kSculptClayAlbedo};
constexpr float kSculptRoughness = 0.62F;

std::array<float, 16> to_array(const Mat4 &m) { return m.m; }

dcc::Vec3 canvas_color() { return {kCanvas.r, kCanvas.g, kCanvas.b}; }

class Hasher {
  public:
    void add(std::uint64_t v) {
        value_ ^= v + 0x9E3779B97F4A7C15ULL + (value_ << 6U) + (value_ >> 2U);
    }
    void add(float v) {
        std::uint32_t bits{};
        std::memcpy(&bits, &v, sizeof bits);
        add(static_cast<std::uint64_t>(bits));
    }
    void add(dcc::Vec3 v) {
        add(v.x);
        add(v.y);
        add(v.z);
    }
    [[nodiscard]] std::uint64_t get() const { return value_; }

  private:
    std::uint64_t value_{0xCBF29CE484222325ULL};
};

} // namespace

// Everything a trace reads, copied from the viewport at one moment.
struct TraceCapture {
    dcc::PreviewScene scene;
    // The world's equirect (null for none) and ambient term.
    std::shared_ptr<const std::vector<float>> env;
    // The world as camera rays see it, when a world graph's Light Path
    // makes it differ from `env`; null otherwise.
    std::shared_ptr<const std::vector<float>> background;
    std::uint32_t env_width{kRenderEnvWidth}, env_height{kRenderEnvHeight};
    dcc::Vec3 ambient{};
    std::vector<std::array<float, 16>> models;
    std::vector<std::uint8_t> hidden;
    std::vector<dcc::PreviewTexture> paint_maps;
    std::vector<dcc::TraceDrawMaps> overrides;

    [[nodiscard]] std::shared_ptr<const dcc::TraceScene> build() const {
        dcc::TraceSceneInput input;
        input.scene = &scene;
        input.object_models = models;
        input.object_hidden = hidden;
        input.overrides = overrides;
        if (env)
            input.environment = {env_width, env_height, *env};
        if (env && background)
            input.background = {env_width, env_height, *background};
        input.ambient = ambient;
        return dcc::build_trace_scene(input);
    }
};

namespace {

// The live sculpt is drawn in place of its object, with identity model and
// flat clay, so a trace takes it the same way.
// Its voxel paint goes with it, as it goes with a committed sculpt.
// With `model` (the object's), the vertices go in its own space under that
// matrix, as a commit places them, so surface detail laid in that space
// sits where it will stay.
// Its custom relief goes too, as a layer of the captured scene's own.
// `grid` is the frame the paint is keyed in; the mesh is in the world.
void append_live_sculpt(const dcc::Mesh &mesh, TraceCapture &capture,
                        const dcc::SparseVoxelMaterial *paint = nullptr,
                        float voxel = 1.F, const Mat4 &model = Mat4{},
                        const dcc::SurfaceRelief *relief = nullptr,
                        const dcc::SymmetryFrame &grid = {}) {
    if (mesh.indices.empty())
        return;
    auto &scene = capture.scene;
    const auto base = static_cast<std::uint32_t>(scene.vertices.size());
    const Mat4 into = inverse_affine(model);
    const auto normals = normal_matrix_of(into);
    for (const auto &v : mesh.vertices) {
        const auto &n = v.normal;
        const dcc::Vec3 local_n{
            normals[0] * n.x + normals[3] * n.y + normals[6] * n.z,
            normals[1] * n.x + normals[4] * n.y + normals[7] * n.z,
            normals[2] * n.x + normals[5] * n.y + normals[8] * n.z};
        scene.vertices.push_back(
            {mat4_point(into, v.position), normalize(local_n), 0.F, 0.F});
    }
    if (paint != nullptr && !paint->empty()) {
        scene.vertex_materials.resize(base, dcc::PreviewVertexMaterial{});
        for (const auto &v : mesh.vertices)
            scene.vertex_materials.push_back(vertex_paint(
                paint->painted_blend(grid.local_point(v.position), voxel)));
    }
    if (relief != nullptr && !relief->empty() &&
        scene.reliefs.size() < dcc::kMaxPreviewReliefs) {
        scene.reliefs.push_back(
            {"Sculpt", std::make_shared<const dcc::SurfaceRelief>(*relief)});
        const auto layer = static_cast<std::uint8_t>(scene.reliefs.size());
        scene.vertex_materials.resize(scene.vertices.size(),
                                      dcc::PreviewVertexMaterial{});
        for (std::size_t i = base; i < scene.vertices.size(); ++i)
            scene.vertex_materials[i][dcc::kVertexReliefByte] = layer;
    }
    dcc::fit_vertex_materials(scene);
    dcc::PreviewDraw draw;
    draw.first_index = static_cast<std::uint32_t>(scene.indices.size());
    draw.index_count = static_cast<std::uint32_t>(mesh.indices.size());
    draw.base_color = kSculptClay;
    draw.roughness = kSculptRoughness;
    for (const auto i : mesh.indices)
        scene.indices.push_back(base + i);
    dcc::PreviewObject object;
    object.name = "Sculpt";
    object.first_draw = static_cast<std::uint32_t>(scene.draws.size());
    object.draw_count = 1;
    scene.draws.push_back(draw);
    scene.objects.push_back(object);
    capture.models.push_back(to_array(model));
    capture.hidden.push_back(0);
}

dcc::PreviewTexture read_back(GLuint texture, int resolution) {
    dcc::PreviewTexture out;
    out.width = static_cast<std::uint32_t>(resolution);
    out.height = static_cast<std::uint32_t>(resolution);
    out.rgba.resize(static_cast<std::size_t>(out.width) * out.height * 4);
    glBindTexture(GL_TEXTURE_2D, texture);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                  out.rgba.data());
    return out;
}

void upload_rgba(GLuint &texture, std::uint32_t width, std::uint32_t height,
                 const std::vector<std::uint8_t> &pixels) {
    if (width == 0 || height == 0 ||
        pixels.size() < std::size_t{width} * height * 4)
        return;
    if (texture == 0) {
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    formwright_crash::step("trace image upload");
    glBindTexture(GL_TEXTURE_2D, texture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(width),
                 static_cast<GLsizei>(height), 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 pixels.data());
}

} // namespace

// --- F12 render view ------------------------------------------------------

struct RenderSaveRequest {
    std::filesystem::path path;
    dcc::RenderFormat format{};
    bool transparent{};
    std::uint64_t ticket{};
    dcc::TraceDisplay display;
    dcc::TracePass pass{};
    std::shared_ptr<const dcc::composite::Graph> graph;
    std::string viewer;
    bool file_outputs{};
    std::string processed_name = "Composite";
    bool processed_data{};
};

struct PathRenderJob {
    std::shared_ptr<const TraceCapture> capture;
    dcc::TraceCamera camera;
    dcc::TraceSettings settings;
    std::uint32_t sample_limit = dcc::kDefaultRenderSamples;
    dcc::Vec3 background{};
    // The film carries Blender's passes, for a compositor to read.
    bool passes{}, cryptomatte{};
    std::atomic<bool> cancel{false};
    // No more samples, but the image stays and is still recomposited: a
    // closed render kept for Ctrl+F12.
    std::atomic<bool> halt{false};

    // Output, and the display settings it is resolved with, under the mutex.
    std::mutex mutex;
    std::condition_variable wake;
    dcc::TraceDisplay display;
    dcc::TracePass pass{};
    // Shown instead of the pass while set; a run that throws says why here
    // and shows the pass.
    std::shared_ptr<const dcc::composite::Graph> composite;
    std::string composite_error, viewer;
    std::uint64_t display_generation{};
    std::uint64_t published_generation{};
    std::vector<std::uint8_t> pixels;
    std::uint32_t samples{};
    std::uint32_t active_pixels{};
    double seconds{};
    std::uint64_t revision{};
    std::string error;
    bool finished{};
    // The compositor editor's node previews: every node of `thumb_graph`,
    // its first output, shrunk, laid out in one RGBA8 atlas of `thumb_cols`
    // cells, one per name.
    std::shared_ptr<const dcc::composite::Graph> thumb_graph;
    // Which output a node's preview shows, by node name; its first if absent.
    std::map<std::string, std::size_t> thumb_outputs;
    std::vector<std::uint8_t> thumb_pixels;
    std::vector<std::string> thumb_names;
    std::uint32_t thumb_w{}, thumb_h{}, thumb_cols = 1, thumb_rows = 1;
    std::uint64_t thumb_revision{};
    std::optional<RenderSaveRequest> save_request;
    std::uint64_t save_ticket{}, saved_ticket{};
    std::string saved_message, saved_path;
    bool save_failed{};

    // GPU mode: the worker only builds the scene and resolves films; the
    // viewport traces on its GL context and posts what it reads back.
    bool gpu{};
    std::shared_ptr<const dcc::TraceScene> built;
    std::uint64_t built_revision{};
    std::shared_ptr<const dcc::TraceFilm> posted_film;
    double posted_seconds{};
    bool posted_done{};

    std::thread worker;

    PathRenderJob() = default;
    PathRenderJob(const PathRenderJob &) = delete;
    PathRenderJob &operator=(const PathRenderJob &) = delete;
    ~PathRenderJob() {
        cancel.store(true);
        wake.notify_all();
        if (worker.joinable())
            worker.join();
    }

    void set_display(const dcc::TraceDisplay &value) {
        {
            const std::lock_guard lock(mutex);
            display = value;
            ++display_generation;
        }
        wake.notify_all();
    }
    void set_pass(dcc::TracePass value,
                  std::shared_ptr<const dcc::composite::Graph> graph,
                  std::string output = {}) {
        {
            const std::lock_guard lock(mutex);
            pass = value;
            composite = std::move(graph);
            viewer = std::move(output);
            ++display_generation;
        }
        wake.notify_all();
    }

    void set_thumbs(std::shared_ptr<const dcc::composite::Graph> graph,
                    std::map<std::string, std::size_t> outputs) {
        {
            const std::lock_guard lock(mutex);
            if (thumb_graph == graph && thumb_outputs == outputs)
                return;
            thumb_graph = std::move(graph);
            thumb_outputs = std::move(outputs);
            ++display_generation;
        }
        wake.notify_all();
    }

    void post_film(std::shared_ptr<const dcc::TraceFilm> film, double elapsed,
                   bool done) {
        {
            const std::lock_guard lock(mutex);
            posted_film = std::move(film);
            posted_seconds = elapsed;
            posted_done = done;
        }
        wake.notify_all();
    }

    void run();
    void run_gpu();
    void publish(const dcc::TraceFilm &film, double elapsed, bool done);
    void save(const dcc::TraceFilm &film, const dcc::TraceDisplay &shown,
              dcc::TracePass showing,
              const std::shared_ptr<const dcc::composite::Graph> &graph,
              const RenderSaveRequest &request);
    void finish_save(const dcc::TraceFilm &film);
    // Waits until cancelled or the display changes; true for a change.
    bool wait_for_display(std::uint64_t &seen);
    void fail(std::string message);
};

void PathRenderJob::publish(const dcc::TraceFilm &film, double elapsed,
                            bool done) {
    dcc::TraceDisplay shown;
    dcc::TracePass showing{};
    std::shared_ptr<const dcc::composite::Graph> graph, thumbs;
    std::map<std::string, std::size_t> thumb_choice;
    std::uint64_t generation{};
    std::string output;
    std::optional<RenderSaveRequest> request;
    {
        const std::lock_guard lock(mutex);
        shown = display;
        showing = pass;
        graph = composite;
        thumbs = thumb_graph;
        thumb_choice = thumb_outputs;
        output = viewer;
        generation = display_generation;
        request = std::exchange(save_request, std::nullopt);
    }
    if (request)
        save(film, request->display, request->pass, request->graph, *request);
    std::vector<std::uint8_t> resolved;
    std::string failed;
    std::optional<dcc::composite::Inputs> inputs;
    const auto read_inputs = [&]() -> const dcc::composite::Inputs & {
        if (!inputs)
            inputs = dcc::composite::inputs_from(
                dcc::trace_film_passes(film, shown));
        return *inputs;
    };
    if (graph) {
        try {
            const auto image =
                dcc::composite::run(*graph, read_inputs(), output);
            resolved =
                dcc::encode_trace_display(image.rgba, background, shown);
        } catch (const std::exception &e) {
            failed = e.what();
        }
    }
    // Node previews: the whole graph once, at thumbnail size.
    std::vector<std::uint8_t> atlas;
    std::vector<std::string> names;
    std::uint32_t cell_w{}, cell_h{}, cols = 1, rows = 1;
    if (thumbs) {
        try {
            const auto shrunk = dcc::composite::shrink(read_inputs(), 192);
            const auto all = dcc::composite::run_all(*thumbs, shrunk);
            names = dcc::composite::node_names(*thumbs);
            cell_w = shrunk.combined.width;
            cell_h = shrunk.combined.height;
            cols = std::max<std::uint32_t>(
                1, static_cast<std::uint32_t>(std::ceil(
                       std::sqrt(static_cast<double>(names.size())))));
            rows = std::max<std::uint32_t>(
                1,
                static_cast<std::uint32_t>((names.size() + cols - 1) / cols));
            atlas.assign(static_cast<std::size_t>(cell_w) * cols * cell_h *
                             rows * 4,
                         0);
            for (std::size_t n = 0; n < names.size() && n < all.size(); ++n) {
                const auto chosen = thumb_choice.find(names[n]);
                const std::size_t k = chosen != thumb_choice.end() &&
                                              chosen->second < all[n].size()
                                          ? chosen->second
                                          : 0;
                if (all[n].empty() ||
                    all[n][k].rgba.size() !=
                        static_cast<std::size_t>(cell_w) * cell_h * 4) {
                    names[n].clear(); // nothing to show for it
                    continue;
                }
                const auto px = dcc::encode_trace_display(all[n][k].rgba,
                                                          background, shown);
                const auto cx = static_cast<std::size_t>(n % cols) * cell_w;
                const auto cy = static_cast<std::size_t>(n / cols) * cell_h;
                for (std::uint32_t y = 0; y < cell_h; ++y)
                    std::copy_n(px.begin() + static_cast<std::ptrdiff_t>(
                                                 static_cast<std::size_t>(y) *
                                                 cell_w * 4),
                                static_cast<std::size_t>(cell_w) * 4,
                                atlas.begin() +
                                    static_cast<std::ptrdiff_t>(
                                        ((cy + y) * cell_w * cols + cx) * 4));
            }
        } catch (const std::exception &) {
            names.clear(); // the main line already says what is wrong
            atlas.clear();
        }
    }
    if (resolved.empty())
        resolved =
            showing == dcc::TracePass::combined
                ? dcc::resolve_trace_film(film, background, shown)
                : dcc::show_trace_pass(dcc::trace_film_passes(film, shown),
                                       showing, background, shown);
    const std::lock_guard lock(mutex);
    if (generation != display_generation)
        return;
    pixels = std::move(resolved);
    if (thumbs || !thumb_names.empty()) {
        thumb_pixels = std::move(atlas);
        thumb_names = std::move(names);
        thumb_w = cell_w;
        thumb_h = cell_h;
        thumb_cols = cols;
        thumb_rows = rows;
        ++thumb_revision;
    }
    published_generation = generation;
    composite_error = std::move(failed);
    samples = film.samples;
    active_pixels = film.sampling.active_pixels;
    seconds = elapsed;
    finished = done;
    ++revision;
}

void PathRenderJob::save(
    const dcc::TraceFilm &film, const dcc::TraceDisplay &shown,
    dcc::TracePass showing,
    const std::shared_ptr<const dcc::composite::Graph> &graph,
    const RenderSaveRequest &request) {
    std::string message;
    bool failed = false;
    try {
        if (dcc::render_format_is_multilayer(request.format) &&
            film.aovs.empty())
            throw std::runtime_error(
                "Render again to capture multilayer passes");
        const auto images = dcc::trace_film_passes(film, shown);
        if (request.file_outputs) {
            if (!graph)
                throw std::runtime_error("No compositor loaded");
            const auto paths = dcc::composite::write_outputs(
                *graph, dcc::composite::inputs_from(images), shown);
            message = "Wrote " + std::to_string(paths.size()) +
                      " compositor outputs";
        } else {
            const auto image =
                graph
                    ? dcc::composite::run(*graph,
                                          dcc::composite::inputs_from(images),
                                          request.viewer)
                    : dcc::composite::Image{};
            dcc::save_render_frame(
                request.path, images, showing, image.rgba, shown,
                request.format, request.transparent, background,
                request.viewer.empty() ? request.processed_name : "Viewer",
                request.processed_data);
            message =
                "Saved render at " + std::to_string(film.samples) + " samples";
        }
    } catch (const std::exception &e) {
        message = std::string("Render save failed: ") + e.what();
        failed = true;
    }
    const std::lock_guard lock(mutex);
    saved_ticket = request.ticket;
    saved_message = std::move(message);
    saved_path = request.path.string();
    save_failed = failed;
    ++revision;
}

void PathRenderJob::finish_save(const dcc::TraceFilm &film) {
    std::optional<RenderSaveRequest> request;
    {
        const std::lock_guard lock(mutex);
        request = std::exchange(save_request, std::nullopt);
    }
    if (request && film.samples > 0)
        save(film, request->display, request->pass, request->graph, *request);
}

void PathRenderJob::fail(std::string message) {
    const std::lock_guard lock(mutex);
    error = std::move(message);
    finished = true;
    ++revision;
}

bool PathRenderJob::wait_for_display(std::uint64_t &seen) {
    std::unique_lock lock(mutex);
    wake.wait(lock,
              [&] { return cancel.load() || display_generation != seen; });
    if (cancel.load())
        return false;
    seen = display_generation;
    return true;
}

void PathRenderJob::run_gpu() {
    try {
        auto traced = capture->build();
        const std::lock_guard lock(mutex);
        built = std::move(traced);
        ++built_revision;
    } catch (const std::exception &e) {
        fail(e.what());
        return;
    }
    std::shared_ptr<const dcc::TraceFilm> film;
    double elapsed = 0.0;
    bool done = false;
    std::uint64_t seen = display_generation;
    for (;;) {
        std::shared_ptr<const dcc::TraceFilm> incoming;
        {
            std::unique_lock lock(mutex);
            wake.wait(lock, [&] {
                return cancel.load() || posted_film ||
                       display_generation != seen;
            });
            if (cancel.load()) {
                lock.unlock();
                if (film)
                    finish_save(*film);
                return;
            }
            incoming = std::move(posted_film);
            seen = display_generation;
            if (incoming) {
                elapsed = posted_seconds;
                done = posted_done;
            }
        }
        if (incoming)
            film = std::move(incoming);
        if (film)
            publish(*film, elapsed, done);
    }
}

void PathRenderJob::run() {
    if (gpu) {
        run_gpu();
        return;
    }
    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    const auto elapsed = [&] {
        return std::chrono::duration<double>(Clock::now() - started).count();
    };
    try {
        const auto traced = capture->build();
        auto film =
            dcc::make_trace_film(settings.width, settings.height, passes);
        if (cryptomatte)
            dcc::enable_trace_crypto(film, *traced);
        double published = -kPublishSeconds;
        std::uint64_t seen = 0;
        while (!cancel.load() && !halt.load() &&
               dcc::render_sample_pending(film.samples, sample_limit) &&
               !dcc::trace_sampling_done(film)) {
            if (!dcc::trace_sample_pass(*traced, camera, settings, film,
                                        &cancel)) {
                finish_save(film);
                return;
            }
            const double now = elapsed();
            const bool restyled = [&] {
                const std::lock_guard lock(mutex);
                return std::exchange(seen, display_generation) !=
                       display_generation;
            }();
            if (film.samples <= 2 || restyled ||
                now - published >= kPublishSeconds) {
                publish(film, now, false);
                published = now;
            }
        }
        const double total = elapsed();
        if (cancel.load()) {
            finish_save(film);
            return;
        }
        publish(film, total, true);
        // A finished render is still re-shown when its display changes.
        while (wait_for_display(seen))
            publish(film, total, true);
        finish_save(film);
    } catch (const std::exception &e) {
        fail(e.what());
    }
}

// --- Path Traced shading --------------------------------------------------

struct LiveTraceJob {
    // Posted by the viewport, under the mutex.
    std::mutex mutex;
    std::condition_variable wake;
    std::shared_ptr<const TraceCapture> pending;
    dcc::TraceCamera camera;
    dcc::TraceSettings settings;
    std::uint64_t view_generation{};
    dcc::TraceDisplay display;
    std::uint64_t display_generation{};
    std::uint32_t sample_limit{10};
    bool stop{};
    // Set with every post so a pass in flight gives up and starts over.
    std::atomic<bool> interrupt{false};

    // Published by the worker, under the mutex.
    std::vector<std::uint8_t> pixels;
    std::uint32_t width{}, height{}, samples{};
    std::uint64_t revision{};
    std::string error;

    // GPU mode, as for PathRenderJob: built scenes go out, films come in.
    bool gpu{};
    std::shared_ptr<const dcc::TraceScene> built;
    std::uint64_t built_revision{};
    std::shared_ptr<const dcc::TraceFilm> posted_film;

    std::thread worker;

    LiveTraceJob() = default;
    LiveTraceJob(const LiveTraceJob &) = delete;
    LiveTraceJob &operator=(const LiveTraceJob &) = delete;
    ~LiveTraceJob() {
        {
            const std::lock_guard lock(mutex);
            stop = true;
        }
        interrupt.store(true);
        wake.notify_all();
        if (worker.joinable())
            worker.join();
    }

    void post_scene(std::shared_ptr<const TraceCapture> capture) {
        {
            const std::lock_guard lock(mutex);
            pending = std::move(capture);
        }
        interrupt.store(true);
        wake.notify_all();
    }

    void post_view(const dcc::TraceCamera &c, const dcc::TraceSettings &s) {
        {
            const std::lock_guard lock(mutex);
            camera = c;
            settings = s;
            ++view_generation;
        }
        interrupt.store(true);
        wake.notify_all();
    }

    // Raising the limit resumes the same film; lowering it stops it.
    void post_sample_limit(std::uint32_t limit) {
        {
            const std::lock_guard lock(mutex);
            sample_limit = std::max(limit, 1U);
        }
        wake.notify_all();
    }

    // A new display re-resolves the same film; nothing restarts.
    void post_display(const dcc::TraceDisplay &value) {
        {
            const std::lock_guard lock(mutex);
            display = value;
            ++display_generation;
        }
        wake.notify_all();
    }

    void post_film(std::shared_ptr<const dcc::TraceFilm> film) {
        {
            const std::lock_guard lock(mutex);
            posted_film = std::move(film);
        }
        wake.notify_all();
    }

    void run();

  private:
    void run_gpu();
    void publish_film(const dcc::TraceFilm &film,
                      const dcc::TraceDisplay &shown);
    struct State {
        std::shared_ptr<const dcc::TraceScene> traced;
        dcc::TraceFilm film;
        dcc::TraceCamera camera;
        dcc::TraceSettings settings;
        dcc::TraceDisplay display;
        std::uint32_t sample_limit{1};
        std::uint64_t seen_generation{};
        std::uint64_t seen_display{};
        bool redisplay{};
        std::chrono::steady_clock::time_point published{};
    };
    std::shared_ptr<const TraceCapture> take_work(State &state);
    void publish(const State &state);
    void fail(std::string message);
};

// Waits for something to do, then adopts whatever was posted. A new view or
// a new scene starts a fresh film.
std::shared_ptr<const TraceCapture> LiveTraceJob::take_work(State &state) {
    std::unique_lock lock(mutex);
    wake.wait(lock, [&] {
        return stop || pending || view_generation != state.seen_generation ||
               display_generation != state.seen_display ||
               (state.traced && state.film.samples < sample_limit &&
                !dcc::trace_sampling_done(state.film));
    });
    if (stop)
        return nullptr;
    state.sample_limit = sample_limit;
    state.redisplay = display_generation != state.seen_display;
    state.seen_display = display_generation;
    state.display = display;
    auto capture = std::move(pending);
    if (capture || view_generation != state.seen_generation) {
        state.seen_generation = view_generation;
        state.camera = camera;
        state.settings = settings;
        state.film = dcc::make_trace_film(settings.width, settings.height);
    }
    interrupt.store(false);
    return capture;
}

void LiveTraceJob::publish(const State &state) {
    publish_film(state.film, state.display);
}

void LiveTraceJob::publish_film(const dcc::TraceFilm &film,
                                const dcc::TraceDisplay &shown) {
    auto resolved = dcc::resolve_trace_film(film, canvas_color(), shown);
    const std::lock_guard lock(mutex);
    pixels = std::move(resolved);
    width = film.width;
    height = film.height;
    samples = film.samples;
    error.clear();
    ++revision;
}

void LiveTraceJob::run_gpu() {
    std::shared_ptr<const dcc::TraceFilm> film;
    std::uint64_t seen_display = 0;
    for (;;) {
        std::shared_ptr<const TraceCapture> capture;
        std::shared_ptr<const dcc::TraceFilm> incoming;
        dcc::TraceDisplay shown;
        bool redisplay = false;
        {
            std::unique_lock lock(mutex);
            wake.wait(lock, [&] {
                return stop || pending || posted_film ||
                       display_generation != seen_display;
            });
            if (stop)
                return;
            capture = std::move(pending);
            incoming = std::move(posted_film);
            redisplay = display_generation != seen_display;
            seen_display = display_generation;
            shown = display;
        }
        if (capture) {
            try {
                auto traced = capture->build();
                const std::lock_guard lock(mutex);
                built = std::move(traced);
                ++built_revision;
            } catch (const std::exception &e) {
                fail(e.what());
            }
        }
        const bool fresh = incoming != nullptr;
        if (fresh)
            film = std::move(incoming);
        if (film && (fresh || redisplay))
            publish_film(*film, shown);
    }
}

void LiveTraceJob::fail(std::string message) {
    const std::lock_guard lock(mutex);
    error = std::move(message);
    ++revision;
}

void LiveTraceJob::run() {
    if (gpu) {
        run_gpu();
        return;
    }
    State state;
    for (;;) {
        auto capture = take_work(state);
        {
            const std::lock_guard lock(mutex);
            if (stop)
                return;
        }
        if (capture) {
            try {
                state.traced = capture->build();
            } catch (const std::exception &e) {
                state.traced.reset();
                fail(e.what());
            }
        }
        if (!state.traced || state.film.width == 0)
            continue;
        try {
            if (state.film.samples >= state.sample_limit ||
                dcc::trace_sampling_done(state.film)) {
                if (state.redisplay)
                    publish(state);
                continue;
            }
            if (!dcc::trace_sample_pass(*state.traced, state.camera,
                                        state.settings, state.film,
                                        &interrupt))
                continue;
            // Early samples show at once; later ones are batched so the
            // denoiser is not run for every pass.
            const auto now = std::chrono::steady_clock::now();
            if (state.film.samples <= 8 || state.redisplay ||
                now - state.published >= kLivePublishInterval) {
                publish(state);
                state.published = now;
            }
        } catch (const std::exception &e) {
            state.traced.reset();
            fail(e.what());
        }
    }
}

// --- Viewport side ----------------------------------------------------------

namespace {

// OpenImageDenoise is offered only where it can be opened.
dcc::TraceDenoiser next_denoiser(dcc::TraceDenoiser current, int direction) {
    const int count = dcc::trace_oidn_available() ? 3 : 2;
    const int now = std::min(static_cast<int>(current), count - 1);
    return static_cast<dcc::TraceDenoiser>((now + direction + count) % count);
}

std::string denoiser_label(dcc::TraceDenoiser denoiser) {
    std::string label = dcc::trace_denoiser_name(denoiser);
    if (denoiser == dcc::TraceDenoiser::oidn && !dcc::trace_oidn_available())
        label += " (unavailable: edge-aware)";
    return label;
}

} // namespace

namespace {

std::uint32_t step_samples(std::uint32_t current, int direction) {
    const auto at =
        std::lower_bound(kSampleSteps.begin(), kSampleSteps.end(), current);
    auto index = static_cast<int>(at - kSampleSteps.begin());
    index = std::clamp(index + direction, 0,
                       static_cast<int>(kSampleSteps.size()) - 1);
    return kSampleSteps[static_cast<std::size_t>(index)];
}

} // namespace

dcc::TraceDisplay Viewport::trace_display(bool viewport) const {
    dcc::TraceDisplay display;
    display.tone_map = trace_tone_map;
    display.exposure = trace_exposure;
    display.denoiser = viewport ? viewport_denoiser : render_denoiser;
    display.denoise_strength = denoise_strength;
    display.color_processor = render_color_processor;
    return display;
}

namespace {
// Blender's common output sizes; 0x0 is the window's own.
constexpr std::array<std::array<int, 2>, 8> kRenderSizes{{{0, 0},
                                                          {1280, 720},
                                                          {1920, 1080},
                                                          {2560, 1440},
                                                          {3840, 2160},
                                                          {1080, 1080},
                                                          {1080, 1350},
                                                          {1080, 1920}}};
constexpr std::array<int, 7> kRenderPercents{25, 50, 75, 100, 150, 200, 400};
} // namespace

std::string Viewport::render_setting_label(int row) const {
    if (row >= 18)
        return render_output_setting_label(row);
    char value[32];
    switch (row) {
    case 0:
        return std::string("Tone map:  ") +
               dcc::trace_tone_map_name(trace_tone_map);
    case 1:
        std::snprintf(value, sizeof value, "%+.1f EV", trace_exposure);
        return std::string("Exposure:  ") + value;
    case 2:
        return std::string("Viewport denoise:  ") +
               denoiser_label(viewport_denoiser);
    case 3:
        return std::string("Render denoise:  ") +
               denoiser_label(render_denoiser);
    case 4:
        std::snprintf(value, sizeof value, "%.2f", denoise_strength);
        return std::string("Denoise strength:  ") + value;
    case 5:
        return "Viewport samples:  " + std::to_string(viewport_samples);
    case 6: {
        int w = 1, h = 1;
        formwright_sdl::drawable_size(window, &w, &h);
        w = std::max(w, 1);
        h = std::max(h, 1);
        const int d = live_divisor(w, h);
        const auto extent =
            dcc::viewport_trace_extent(w, h, viewport_resolution, d);
        const std::string size =
            std::to_string(extent[0]) + "x" + std::to_string(extent[1]);
        return std::string("Viewport resolution:  ") +
               (viewport_resolution == 5   ? "1080p"
                : viewport_resolution == 0 ? "Auto"
                                           : "1/" + std::to_string(d)) +
               "  (" + size + ")";
    }
    case 7: {
        static constexpr std::array<const char *, 6> kWorlds{
            "Auto",         "Sky and sun", "HDRI",
            "Scene colour", "Off",         "World graph"};
        std::string label = std::string("World:  ") +
                            kWorlds[static_cast<std::size_t>(world_source)];
        if (resolved_world() != world_source)
            label += std::string("  (") +
                     kWorlds[static_cast<std::size_t>(resolved_world())] + ")";
        if (!world_graph_error.empty())
            label += "  -- world graph error, see the message";
        return label;
    }
    case 8:
        return "HDRI:  " + (world_hdri.empty()
                                ? std::string("none  (Enter loads, h clears)")
                                : world_hdri.filename().string());
    case 9:
        std::snprintf(value, sizeof value, "%.2f", world_strength);
        return std::string("World strength:  ") + value;
    case 10:
        std::snprintf(value, sizeof value, "%.0f deg", world_rotation);
        return std::string("World rotation:  ") + value;
    case 11:
        return std::string("Background:  ") +
               (world_background ? "World" : "Canvas");
    case 12:
        std::snprintf(value, sizeof value, "%.2fx", subsurface_scale);
        return std::string("Subsurface scale:  ") + value;
    case 13: {
        const int camera = resolved_render_camera();
        const std::string name =
            camera >= 0 ? scene.objects[static_cast<std::size_t>(camera)].name
                        : std::string("View");
        return "Render camera:  " +
               (render_camera == -2 ? "Auto  (" + name + ")" : name);
    }
    case 14: {
        const auto [w, h] =
            kRenderSizes[static_cast<std::size_t>(render_size)];
        return w == 0 ? std::string("Resolution:  Window")
                      : "Resolution:  " + std::to_string(w) + "x" +
                            std::to_string(h);
    }
    case 15: {
        const auto [w, h] = render_output_size();
        return "Resolution %:  " + std::to_string(render_percent) + "%  (" +
               std::to_string(w) + "x" + std::to_string(h) + ")";
    }
    case 17:
        return "Render samples:  " + std::to_string(render_samples);
    default: {
        std::string device = gpu_tracing ? "GPU" : "CPU";
        // Which GPU tracer, once one has been made: ray-tracing hardware,
        // or the OpenGL walk and why.
        const auto *tracer =
            gpu_live_tracer ? gpu_live_tracer.get() : gpu_render_tracer.get();
        if (gpu_tracing && tracer)
            device +=
                tracer->hardware()
                    ? "  (RTX: " + tracer->hardware_note() + ")"
                    : "  (OpenGL; no RTX: " + tracer->hardware_note() + ")";
        return "Device:  " + device +
               (gpu_error.empty() ? "" : "  (GPU failed: " + gpu_error + ")");
    }
    }
}

std::vector<int> Viewport::scene_camera_objects() const {
    std::vector<int> out;
    for (std::size_t i = 0; i < scene.objects.size(); ++i)
        if (scene.objects[i].type == dcc::PreviewObjectType::camera &&
            (i >= object_deleted.size() || object_deleted[i] == 0))
            out.push_back(static_cast<int>(i));
    return out;
}

int Viewport::resolved_render_camera() const {
    const auto cameras = scene_camera_objects();
    const auto has = [&](int object) {
        return std::find(cameras.begin(), cameras.end(), object) !=
               cameras.end();
    };
    if (render_camera >= 0)
        return has(render_camera) ? render_camera : -1;
    if (render_camera == -1)
        return -1;
    if (camera_view_object >= 0 && has(camera_view_object))
        return camera_view_object;
    return cameras.empty() ? -1 : cameras.front();
}

std::array<int, 2> Viewport::render_output_size() const {
    auto [w, h] = kRenderSizes[static_cast<std::size_t>(render_size)];
    if (w == 0)
        formwright_sdl::drawable_size(window, &w, &h);
    const auto apply = [&](int v) {
        return std::max(1, v * render_percent / 100);
    };
    return {apply(w), apply(h)};
}

dcc::TraceCamera Viewport::render_trace_camera() {
    const int object = resolved_render_camera();
    const int slot =
        object >= 0
            ? dcc::preview_component_index(scene.objects, object,
                                           dcc::PreviewObjectType::camera)
            : -1;
    if (slot < 0 || static_cast<std::size_t>(slot) >= scene.cameras.size())
        return trace_camera();
    if (models_dirty)
        rebuild_models();
    const auto *model = static_cast<std::size_t>(object) < object_model.size()
                            ? &object_model[static_cast<std::size_t>(object)].m
                            : nullptr;
    const auto &shot = scene.cameras[static_cast<std::size_t>(slot)];
    auto camera =
        dcc::trace_camera_from_preview(shot, model, scene.unit_scale);
    apply_lens(camera, shot);
    return camera;
}

// h moves a setting back, l and Enter forward. Every change reaches the
// running traces as a display change, so nothing restarts.
void Viewport::adjust_render_setting(int row, int direction) {
    if (row >= 18) {
        adjust_render_output_setting(row, direction);
        return;
    }
    constexpr int kToneMaps = 3;
    switch (row) {
    case 0: {
        const int next =
            (static_cast<int>(trace_tone_map) + direction + kToneMaps) %
            kToneMaps;
        trace_tone_map = static_cast<dcc::TraceToneMap>(next);
        break;
    }
    case 1:
        trace_exposure = std::clamp(
            trace_exposure + 0.5F * static_cast<float>(direction), -6.F, 6.F);
        break;
    case 2:
        viewport_denoiser = next_denoiser(viewport_denoiser, direction);
        break;
    case 3:
        render_denoiser = next_denoiser(render_denoiser, direction);
        break;
    case 4:
        denoise_strength = std::clamp(
            denoise_strength + 0.25F * static_cast<float>(direction), 0.25F,
            4.F);
        break;
    case 5:
        viewport_samples = step_samples(viewport_samples, direction);
        if (live_trace)
            live_trace->post_sample_limit(viewport_samples);
        break;
    case 6: // Auto, 1/1 .. 1/4, 1080p
        viewport_resolution = (viewport_resolution + direction + 6) % 6;
        break;
    case 7: // the live key includes the world, so the scene is recaptured
        world_source = static_cast<WorldSource>(
            (static_cast<int>(world_source) + direction + 5) % 5);
        ++world_revision;
        break;
    case 8:
        if (direction < 0) {
            world_image.reset();
            world_hdri.clear();
            ++world_revision;
        } else if (const auto chosen = ask_for_environment_file();
                   !chosen.empty() && load_world_hdri(chosen)) {
            world_source = WorldSource::hdri;
        }
        break;
    case 9:
        world_strength = std::clamp(
            world_strength * (direction > 0 ? 1.25F : 0.8F), 0.01F, 100.F);
        ++world_revision;
        break;
    case 10:
        world_rotation = std::fmod(
            world_rotation + 15.F * static_cast<float>(direction) + 360.F,
            360.F);
        ++world_revision;
        break;
    case 11:
        world_background = !world_background;
        break;
    case 12:
        subsurface_scale = std::clamp(
            subsurface_scale * (direction > 0 ? 1.25F : 0.8F), 0.01F, 100.F);
        break;
    case 13: {
        // Auto, the view, then each camera in the scene.
        const auto cameras = scene_camera_objects();
        std::vector<int> choices{-2, -1};
        choices.insert(choices.end(), cameras.begin(), cameras.end());
        auto at = std::find(choices.begin(), choices.end(), render_camera);
        const auto index =
            at == choices.end() ? 0 : static_cast<int>(at - choices.begin());
        const auto count = static_cast<int>(choices.size());
        render_camera = choices[static_cast<std::size_t>(
            (index + direction + count) % count)];
        break;
    }
    case 14: {
        const auto count = static_cast<int>(kRenderSizes.size());
        render_size = (render_size + direction + count) % count;
        break;
    }
    case 15: {
        const auto at = std::find(kRenderPercents.begin(),
                                  kRenderPercents.end(), render_percent);
        const auto count = static_cast<int>(kRenderPercents.size());
        const int index = at == kRenderPercents.end()
                              ? 3
                              : static_cast<int>(at - kRenderPercents.begin());
        render_percent = kRenderPercents[static_cast<std::size_t>(
            std::clamp(index + direction, 0, count - 1))];
        break;
    }
    case 17:
        render_samples = dcc::step_render_samples(render_samples, direction);
        break;
    default:
        // Asking for the GPU again retries it, even after it failed.
        gpu_tracing = !gpu_tracing;
        gpu_error.clear();
        live_trace.reset();
        break;
    }
    if (row == 0 || row == 1 || row == 2 || row == 4 || row == 5 || row == 6 ||
        row == 16) {
        const auto error = persist_viewport_preferences();
        if (!error.empty())
            say_error("Viewport settings: " + error);
    }
    publish_trace_display();
}

// Auto keeps the traced image near 720p: half size up to 1440p windows, a
// third at 4K, where a 1080p trace costs over twice as much per sample.
int Viewport::live_divisor(int width, int height) const {
    if (viewport_resolution == 5)
        return 1;
    if (viewport_resolution > 0)
        return viewport_resolution;
    // Ray-tracing hardware traces a 4K pass in a few milliseconds: the live
    // view runs at the panel's own resolution there.
    if (gpu_tracing && gpu_live_tracer && gpu_live_tracer->hardware())
        return 1;
    constexpr double kTarget = 1280.0 * 720.0;
    const double pixels =
        static_cast<double>(std::max(width, 1)) * std::max(height, 1);
    return std::clamp(
        static_cast<int>(std::ceil(std::sqrt(pixels / kTarget) - 0.05)), 2, 4);
}

void Viewport::open_render_settings() {
    console_open = true;
    console_kind = 5;
    console_page = 0;
    console_sel = 0;
    console_note.clear();
}

// True while the live GPU film is resolved on the GPU; builds the resolve
// on first use.
bool Viewport::gpu_resolves_live() {
    if (!live_trace || !live_trace->gpu ||
        viewport_denoiser == dcc::TraceDenoiser::oidn || gpu_resolve_failed ||
        render_color_processor)
        return false;
    if (!gpu_resolve) {
        auto made = std::make_unique<formwright_gpu::GpuResolve>();
        std::string error;
        if (!made->init(error)) {
            gpu_resolve_failed = true;
            std::cerr << error << '\n';
            return false;
        }
        gpu_resolve = std::move(made);
    }
    return true;
}

void Viewport::publish_trace_display() {
    gpu_live_resolve_dirty = true;
    if (live_trace) {
        live_trace->post_sample_limit(viewport_samples);
        live_trace->post_display(trace_display(true));
    }
    if (path_render)
        path_render->set_display(trace_display(false));
}

std::shared_ptr<TraceCapture> Viewport::capture_trace_inputs() {
    if (models_dirty)
        rebuild_models();
    auto capture = std::make_shared<TraceCapture>();
    capture->scene = scene;
    // A world graph carries detail -- stars, a moon's face, cloud edges --
    // the plain sky does not, so it gets four times the texels.
    if (resolved_world() == WorldSource::graph) {
        capture->env_width = kRenderEnvWidth * 2;
        capture->env_height = kRenderEnvHeight * 2;
    }
    capture->env = world_equirect(capture->env_width, capture->env_height);
    if (resolved_world() == WorldSource::graph && world_graph &&
        dcc::world::reads_camera_ray(*world_graph))
        capture->background = world_equirect(
            capture->env_width, capture->env_height, /*camera=*/true);
    capture->ambient = world_ambient();
    capture->models.reserve(scene.objects.size());
    for (const auto &m : object_model)
        capture->models.push_back(to_array(m));
    capture->models.resize(scene.objects.size(), to_array(Mat4{}));
    capture->hidden.assign(object_deleted.begin(), object_deleted.end());
    capture->hidden.resize(scene.objects.size(), 0);
    if (sculpt_on && sculpt_isolate)
        std::ranges::fill(capture->hidden, std::uint8_t{1});
    if (sculpt_on) {
        if (sculpt_object >= 0 &&
            static_cast<std::size_t>(sculpt_object) < capture->hidden.size())
            capture->hidden[static_cast<std::size_t>(sculpt_object)] = 1;
        if (surface_mode && surface)
            append_live_sculpt(surface->mesh(), *capture);
        else if (sculpt)
            append_live_sculpt(
                sculpt->mesh(), *capture, &sculpt->material(),
                sculpt->volume().voxel_size(),
                static_cast<std::size_t>(sculpt_object) < object_model.size()
                    ? object_model[static_cast<std::size_t>(sculpt_object)]
                    : Mat4{},
                &sculpt->relief(), sculpt->frame());
    }
    capture_paint_maps(*capture);
    return capture;
}

void Viewport::capture_paint_maps(TraceCapture &capture) {
    const bool painted =
        paint.active() &&
        dcc::paint_target_available(paint.object, scene.objects.size(),
                                    object_deleted);
    if (!painted)
        return;
    // A subchannel goes in only where a layer paints it; until then the
    // material's own strength and radius hold.
    const auto sub = paint_subchannels_painted();
    const auto used = [&](std::size_t c) {
        return c < kCoreChannelCount || sub[c - kCoreChannelCount];
    };
    capture.paint_maps.reserve(kChannelCount);
    for (std::size_t c = 0; c < kChannelCount; ++c)
        capture.paint_maps.push_back(
            used(c) ? read_back(paint.tex[c], paint.resolution)
                    : dcc::PreviewTexture{});
    const auto &object = scene.objects[static_cast<std::size_t>(paint.object)];
    for (auto d = object.first_draw; d < object.first_draw + object.draw_count;
         ++d) {
        dcc::TraceDrawMaps maps{d, {}};
        static_assert(dcc::kTraceChannelCount == kChannelCount);
        for (std::size_t c = 0; c < kChannelCount; ++c)
            if (used(c))
                maps.maps[c] = &capture.paint_maps[c];
        capture.overrides.push_back(maps);
    }
}

// The camera render_scene projects with, as a trace camera.
dcc::TraceCamera Viewport::trace_camera() const {
    const dcc::Vec3 offset{distance * std::cos(pitch) * std::sin(yaw),
                           distance * std::sin(pitch),
                           distance * std::cos(pitch) * std::cos(yaw)};
    const float length = std::sqrt(offset.x * offset.x + offset.y * offset.y +
                                   offset.z * offset.z);
    dcc::TraceCamera camera;
    camera.position = {target.x + offset.x, target.y + offset.y,
                       target.z + offset.z};
    camera.forward = {-offset.x, -offset.y, -offset.z};
    camera.up = length > 0.F && std::abs(offset.y / length) > 0.999F
                    ? dcc::Vec3{0.F, 0.F, 1.F}
                    : dcc::Vec3{0.F, 1.F, 0.F};
    camera.vertical_fov = 2.F * std::max(view_half, 0.01F);
    camera.orthographic = ortho;
    camera.orthographic_half_height =
        camera_ortho_half > 0.F
            ? camera_ortho_half
            : distance * std::tan(std::max(view_half, 0.01F));
    // Through a camera, its lens: Blender's rendered view focuses as the
    // camera does there and nowhere else.
    const int slot = dcc::preview_component_index(
        scene.objects, camera_view_object, dcc::PreviewObjectType::camera);
    if (slot >= 0 && static_cast<std::size_t>(slot) < scene.cameras.size()) {
        apply_lens(camera, scene.cameras[static_cast<std::size_t>(slot)]);
    }
    return camera;
}

void Viewport::apply_lens(dcc::TraceCamera &camera,
                          const dcc::PreviewCamera &shot) const {
    if (!shot.dof)
        return;
    camera.fstop = shot.fstop;
    camera.focus_distance = shot.focus_distance;
    camera.unit_meters = scene.unit_scale;
    camera.blades = shot.aperture_blades >= 3 ? shot.aperture_blades : 0;
    camera.blade_rotation = shot.aperture_rotation;
    camera.aperture_ratio = shot.aperture_ratio;
    const auto focus = static_cast<std::size_t>(shot.focus_object);
    if (shot.focus_object < 0 || focus >= scene.objects.size() ||
        (focus < object_deleted.size() && object_deleted[focus] != 0))
        return;
    // Where the object is now: its origin as imported, or the centre of the
    // geometry it was made with, moved by its current matrix (the same rule
    // as dcc::preview_object_origin, from the cached frames).
    const auto &object = scene.objects[focus];
    dcc::Vec3 at{object.rest[12], object.rest[13], object.rest[14]};
    static constexpr std::array<float, 16> kIdentity{1, 0, 0, 0, 0, 1, 0, 0,
                                                     0, 0, 1, 0, 0, 0, 0, 1};
    if (object.rest == kIdentity && focus < object_frames.size() &&
        object_frames[focus].has_bounds)
        at = object_frames[focus].center;
    if (focus < object_model.size()) {
        const auto &m = object_model[focus].m;
        at = {m[0] * at.x + m[4] * at.y + m[8] * at.z + m[12],
              m[1] * at.x + m[5] * at.y + m[9] * at.z + m[13],
              m[2] * at.x + m[6] * at.y + m[10] * at.z + m[14]};
    }
    dcc::focus_trace_camera(camera, at);
}

// What a live trace depends on, beyond the camera. Visibility is hashed
// directly: hiding an object moves no revision.
std::uint64_t Viewport::live_scene_key() const {
    Hasher h;
    h.add(evaluation_revision);
    h.add(geometry_revision);
    h.add(transform_revision);
    h.add(fixture_revision);
    h.add(static_cast<std::uint64_t>(sculpt_on));
    h.add(static_cast<std::uint64_t>(surface_mode));
    if (sculpt_on && surface_mode && surface)
        h.add(surface->revision());
    else if (sculpt_on && sculpt) {
        h.add(sculpt->revision());
        // Voxel paint and relief change the image without the shape.
        h.add(sculpt->material_revision());
        h.add(sculpt->relief_revision());
    }
    h.add(live_paint_epoch);
    h.add(world_revision);
    h.add(static_cast<std::uint64_t>(resolved_world()));
    h.add(dcc::preview_visibility_hash(scene, object_deleted));
    h.add(static_cast<std::uint64_t>(sculpt_on && sculpt_isolate));
    return h.get();
}

bool Viewport::editing_in_progress() const {
    return stroke_active || sculpt_stroke || stamp_dragging || trail.active ||
           xf != Xf::none || pose_xf != PoseXf::none;
}

void Viewport::sync_live_trace(int width, int height) {
    // The F12 view takes every core while it is up.
    if (shade != Shade::path || render_view_open) {
        live_trace.reset();
        live_trace_shown = false;
        return;
    }
    const bool want_gpu = ensure_gpu_tracer(gpu_live_tracer);
    if (live_trace && live_trace->gpu != want_gpu)
        live_trace.reset();
    if (!live_trace) {
        auto job = std::make_shared<LiveTraceJob>();
        job->gpu = want_gpu;
        gpu_live_built = 0;
        gpu_live_dirty = true;
        auto *raw = job.get();
        job->worker = std::thread([raw] { raw->run(); });
        job->post_display(trace_display(true));
        job->post_sample_limit(viewport_samples);
        live_trace = std::move(job);
        live_trace_revision = 0;
        live_trace_shown = false;
        live_scene_posted = 0;
        live_view_posted = 0;
    }
    // A finished paint stroke changes the maps without moving any revision.
    if (live_stroke_was_active && !stroke_active)
        ++live_paint_epoch;
    live_stroke_was_active = stroke_active;
    const auto now = formwright_sdl::ticks();
    const auto scene_key = live_scene_key();
    if (scene_key != live_scene_posted && !editing_in_progress() &&
        now - live_capture_ticks >= kLiveCaptureMs) {
        live_trace->post_scene(capture_trace_inputs());
        live_scene_posted = scene_key;
        live_capture_ticks = now;
    }
    const auto camera = trace_camera();
    {
        Hasher moved;
        moved.add(camera.position);
        moved.add(camera.forward);
        moved.add(camera.up);
        moved.add(camera.vertical_fov);
        moved.add(camera.orthographic_half_height);
        moved.add(static_cast<std::uint64_t>(camera.orthographic));
        if (moved.get() != live_camera_seen) {
            // The first view is a start, not a move.
            if (live_camera_seen != 0)
                live_camera_moved_ticks = now;
            live_camera_seen = moved.get();
        }
    }
    live_navigating = live_camera_moved_ticks != 0 &&
                      now - live_camera_moved_ticks < kLiveSettleMs;
    dcc::TraceSettings settings;
    dcc::copy_trace_controls(settings, render_preferences.light_paths);
    const auto extent = dcc::viewport_trace_extent(
        width, height, viewport_resolution, live_divisor(width, height),
        live_navigating);
    settings.width = extent[0];
    settings.height = extent[1];
    settings.env_exposure = env_exposure;
    settings.show_environment = world_background;
    settings.subsurface_scale = subsurface_scale;
    Hasher view;
    view.add(world_revision);
    view.add(static_cast<std::uint64_t>(resolved_world()));
    view.add(camera.position);
    view.add(camera.forward);
    view.add(camera.up);
    view.add(camera.vertical_fov);
    view.add(camera.orthographic_half_height);
    view.add(static_cast<std::uint64_t>(camera.orthographic));
    view.add(camera.fstop);
    view.add(camera.focus_distance);
    view.add(static_cast<std::uint64_t>(camera.blades));
    view.add(camera.blade_rotation);
    view.add(camera.aperture_ratio);
    view.add(static_cast<std::uint64_t>(settings.width) << 32U |
             settings.height);
    view.add(settings.env_exposure);
    view.add(static_cast<std::uint64_t>(settings.show_environment));
    view.add(settings.subsurface_scale);
    view.add(static_cast<std::uint64_t>(settings.adaptive_sampling));
    view.add(static_cast<std::uint64_t>(settings.light_tree) << 1U |
             static_cast<std::uint64_t>(settings.emission_sampling));
    view.add(settings.noise_threshold);
    view.add(static_cast<std::uint64_t>(settings.adaptive_min_samples));
    for (const auto &limit : dcc::kTraceLimits)
        view.add(static_cast<std::uint64_t>(settings.*limit.member));
    if (live_trace->gpu) {
        if (view.get() != live_view_posted) {
            settings.camera_background =
                camera_world_sky(camera, settings.width, settings.height);
            gpu_live_camera = camera;
            gpu_live_settings = settings;
            gpu_live_dirty = true;
            live_view_posted = view.get();
        }
        advance_gpu_live(width, height);
        if (!live_trace)
            return;
        if (gpu_resolves_live()) {
            if (gpu_live_resolve_dirty && gpu_live_tracer &&
                gpu_live_tracer->samples() > 0) {
                gpu_live_texture =
                    gpu_resolve->resolve(*gpu_live_tracer, trace_display(true),
                                         canvas_color(), width, height);
                gpu_live_resolve_dirty = false;
                live_trace_on_gpu = true;
                live_trace_shown = true;
            }
            live_samples = gpu_live_tracer ? gpu_live_tracer->samples() : 0;
            const std::lock_guard lock(live_trace->mutex);
            live_trace_error = live_trace->error;
            return;
        }
    } else if (view.get() != live_view_posted) {
        settings.camera_background =
            camera_world_sky(camera, settings.width, settings.height);
        live_trace->post_view(camera, settings);
        live_view_posted = view.get();
    }
    const std::lock_guard lock(live_trace->mutex);
    live_samples = live_trace->samples;
    live_trace_error = live_trace->error;
    if (live_trace->revision == live_trace_revision ||
        live_trace->pixels.empty())
        return;
    live_trace_revision = live_trace->revision;
    upload_rgba(live_trace_texture, live_trace->width, live_trace->height,
                live_trace->pixels);
    live_trace_on_gpu = false;
    live_trace_shown = true;
}

bool Viewport::ensure_gpu_tracer(
    std::unique_ptr<formwright_gpu::GpuTracer> &tracer) {
    if (!gpu_tracing)
        return false;
    if (tracer && tracer->initialized())
        return true;
    // Once a session: the CPU preview gives way to the GPU, and how long
    // the hardware tracer took to start, which is minutes the first time
    // after a driver or shader change and seconds after that.
    static bool gpu_ready_said = false;
    const auto say_ready = [&] {
        if (gpu_ready_said)
            return;
        gpu_ready_said = true;
        const double seconds = tracer->startup_seconds();
        if (!tracer->hardware()) {
            say("GPU renderer ready (OpenGL)");
            return;
        }
        char text[96];
        std::snprintf(text, sizeof text,
                      "GPU renderer ready (RTX), started in %.1f s", seconds);
        say(text);
    };
    const bool starting = !tracer;
    if (!tracer)
        tracer = std::make_unique<formwright_gpu::GpuTracer>();
    std::string error;
    if (!tracer->init(error, true, true)) {
        if (tracer->initializing()) {
            if (starting)
                say("Preparing GPU renderer; CPU preview remains available");
            return false;
        }
        drop_gpu_tracing(error);
        return false;
    }
    say_ready();
    return true;
}

// Falls back to the CPU tracer for the rest of the session, or until the
// Device setting asks for the GPU again, and says why.
void Viewport::drop_gpu_tracing(const std::string &reason) {
    gpu_tracing = false;
    gpu_error = reason.substr(0, 120);
    gpu_live_tracer.reset();
    gpu_render_tracer.reset();
    gpu_resolve.reset();
    gpu_live_texture = 0;
    live_trace_on_gpu = false;
    live_trace.reset();
    say("GPU tracing unavailable, using the CPU: " + gpu_error);
}

void Viewport::advance_gpu_live(int width, int height) {
    std::shared_ptr<const dcc::TraceScene> built;
    {
        const std::lock_guard lock(live_trace->mutex);
        if (live_trace->built_revision != gpu_live_built) {
            built = live_trace->built;
            gpu_live_built = live_trace->built_revision;
        }
    }
    if (built) {
        try {
            gpu_live_tracer->upload(*built);
        } catch (const std::exception &e) {
            drop_gpu_tracing(e.what());
            return;
        }
        if (gpu_live_tracer->textures_reduced() && !gpu_textures_noted) {
            gpu_textures_noted = true;
            say("GPU tracing: textures halved to fit this GPU's buffer "
                "limit (Device: CPU keeps them full size)");
        }
        gpu_live_dirty = true;
    }
    auto &tracer = *gpu_live_tracer;
    if (!tracer.has_scene())
        return;
    if (gpu_live_dirty) {
        tracer.reset(gpu_live_settings.width, gpu_live_settings.height);
        gpu_live_dirty = false;
        gpu_live_posted_samples = kNoFilmPosted;
    }
    if (tracer.samples() >= viewport_samples || tracer.sampling_done()) {
        // Finished. A CPU denoiser chosen since then has no film to work on
        // unless it is handed this one: without this the view stays empty.
        if (!gpu_resolves_live() && tracer.samples() > 0 &&
            gpu_live_posted_samples != tracer.samples()) {
            live_trace->post_film(
                std::make_shared<const dcc::TraceFilm>(tracer.read_film()));
            gpu_live_posted_samples = tracer.samples();
            gpu_live_posted_ticks = formwright_sdl::ticks();
        }
        return;
    }
    try {
        // On ray-tracing hardware a pass is a millisecond or two, so the
        // frame takes several while its budget lasts; the OpenGL walk takes
        // one, as its pass is the frame's whole budget already.
        // The hardware batches the samples the budget has room for into
        // dispatches of several (GpuTracer::passes_within).
        // FORMWRIGHT_TRACE_NO_BATCH: one dispatch per sample, as before
        // batching, to time the two against each other.
        static const bool no_batch =
            SDL_getenv("FORMWRIGHT_TRACE_NO_BATCH") != nullptr;
        if (no_batch) {
            const auto frame_start = std::chrono::steady_clock::now();
            do {
                tracer.pass(gpu_live_camera, gpu_live_settings, width, height);
            } while (tracer.hardware() && !live_navigating &&
                     tracer.samples() < viewport_samples &&
                     !tracer.sampling_done() &&
                     std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - frame_start)
                             .count() < kGpuLiveFrameMs);
        } else if (tracer.hardware() && !live_navigating)
            (void)tracer.passes_within(gpu_live_camera, gpu_live_settings,
                                       width, height, viewport_samples,
                                       kGpuLiveFrameMs);
        else
            tracer.pass(gpu_live_camera, gpu_live_settings, width, height);
    } catch (const std::exception &e) {
        drop_gpu_tracing(e.what());
        return;
    }
    if (gpu_resolves_live()) {
        gpu_live_resolve_dirty = true;
        gpu_live_posted_samples = kNoFilmPosted;
        return;
    }
    const auto now = formwright_sdl::ticks();
    if (tracer.samples() <= 8 || tracer.samples() >= viewport_samples ||
        now - gpu_live_posted_ticks >= kGpuLivePublishMs) {
        live_trace->post_film(
            std::make_shared<const dcc::TraceFilm>(tracer.read_film()));
        gpu_live_posted_ticks = now;
        gpu_live_posted_samples = tracer.samples();
    }
}

void Viewport::advance_gpu_render() {
    auto &job = *path_render;
    std::shared_ptr<const dcc::TraceScene> built;
    {
        const std::lock_guard lock(job.mutex);
        if (job.built_revision != gpu_render_built) {
            built = job.built;
            gpu_render_built = job.built_revision;
        }
    }
    auto &tracer = *gpu_render_tracer;
    if (built) {
        try {
            tracer.upload(*built);
        } catch (const std::exception &e) {
            job.fail(e.what());
            return;
        }
        tracer.reset(job.settings.width, job.settings.height, job.passes,
                     job.cryptomatte);
        gpu_render_started_ticks = formwright_sdl::ticks();
    }
    // Until this render's scene is up, the tracer still holds the last
    // one's: tracing it would finish this render with that image.
    if (gpu_render_built == 0 || !tracer.has_scene() || gpu_render_done)
        return;
    int width{}, height{};
    framebuffer_size(width, height);
    // At least one pass a frame, then more while the frame's budget lasts.
    // glFinish makes the clock measure the GPU, not command submission.
    const auto frame_start = std::chrono::steady_clock::now();
    try {
        if (tracer.hardware())
            (void)tracer.passes_within(job.camera, job.settings, width, height,
                                       std::max(job.sample_limit, 1U),
                                       kGpuRenderFrameMs);
        else
            do {
                tracer.pass(job.camera, job.settings, width, height);
                glFinish();
            } while (dcc::render_sample_pending(tracer.samples(),
                                                job.sample_limit) &&
                     !tracer.sampling_done() &&
                     std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - frame_start)
                             .count() < kGpuRenderFrameMs);
    } catch (const std::exception &e) {
        job.fail(e.what());
        return;
    }
    const auto now = formwright_sdl::ticks();
    const bool done =
        !dcc::render_sample_pending(tracer.samples(), job.sample_limit) ||
        tracer.sampling_done();
    if (done || tracer.samples() <= 2 ||
        now - gpu_render_posted_ticks >= kGpuRenderPublishMs) {
        const double seconds =
            static_cast<double>(now - gpu_render_started_ticks) / 1000.0;
        job.post_film(
            std::make_shared<const dcc::TraceFilm>(tracer.read_film()),
            seconds, done);
        gpu_render_posted_ticks = now;
        gpu_render_done = done;
    }
}

// Fills the frame with the latest traced image, under everything else the
// frame draws. The UI pipeline's image mode is the whole shader it needs.
void Viewport::draw_live_trace(int width, int height) {
    const float w = static_cast<float>(width);
    const float h = static_cast<float>(height);
    std::vector<UiVertex> quad;
    // Traced through the unshifted frame, then moved by the view's off-axis
    // shift: the same image the shifted camera sees. The edge it uncovers
    // lies under the panels that caused the shift.
    ui_image(quad, view_shift[0] * w * 0.5F, -view_shift[1] * h * 0.5F, w, h);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glUseProgram(ui_pipe);
    glUniform2f(glGetUniformLocation(ui_pipe, "screen"), w, h);
    glUniform1i(glGetUniformLocation(ui_pipe, "splash_map"), 3);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D,
                  live_trace_on_gpu ? gpu_live_texture : live_trace_texture);
    glBindVertexArray(ui_vao);
    glBindBuffer(GL_ARRAY_BUFFER, ui_vbo);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(quad.size() * sizeof(UiVertex)),
                 quad.data(), GL_DYNAMIC_DRAW);
    // Colour only: the frame's alpha is left for the selection mask.
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(quad.size()));
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glActiveTexture(GL_TEXTURE0);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
}

void Viewport::open_render_view() {
    render_view_open = false;
    render_preferences_checked = 0;
    watch_render_preferences();
    splash_until = 0;
    render_save_message.clear();
    render_save_path.clear();
    render_save_error = false;
    render_output_menu.open = false;
    auto job = std::make_shared<PathRenderJob>();
    job->capture = capture_trace_inputs();
    job->camera = render_trace_camera();
    const auto [width, height] = render_output_size();
    job->settings.width = static_cast<std::uint32_t>(width);
    job->settings.height = static_cast<std::uint32_t>(height);
    job->sample_limit = render_samples;
    job->pass = render_pass;
    // The compositor opens under the render, unless F4 hid it or another
    // node editor is in use; it closes with the render.
    if (render_compositor_shown && !node_editor.open &&
        !paint_project_path.empty()) {
        render_view_opening = true;
        switch_node_editor(NodeEditorKind::compositor);
        render_view_opening = false;
        render_opened_compositor = node_editor.open;
        if (!render_viewer && render_aov < 0)
            render_composite = true;
    }
    composite_checked = 0;
    watch_compositor();
    if (render_composite || render_viewer)
        job->composite = composite_graph;
    job->viewer = render_viewer ? render_viewer_node : "";
    // With a compositor the render makes every pass, so the graph can be
    // edited to read any of them while it runs.
    job->cryptomatte =
        render_preferences.cryptomatte ||
        (composite_graph && dcc::composite::reads_crypto(*composite_graph));
    job->passes = render_preferences.passes || job->cryptomatte ||
                  composite_graph != nullptr ||
                  dcc::render_format_is_multilayer(render_preferences.format);
    dcc::copy_trace_controls(job->settings, render_preferences.light_paths);
    job->settings.env_exposure = env_exposure;
    job->settings.show_environment = world_background;
    job->settings.camera_background = camera_world_sky(
        job->camera, job->settings.width, job->settings.height);
    job->settings.subsurface_scale = subsurface_scale;
    job->background = canvas_color();
    job->display = trace_display(false);
    job->gpu = ensure_gpu_tracer(gpu_render_tracer);
    gpu_render_built = 0;
    gpu_render_done = false;
    gpu_render_started_ticks = formwright_sdl::ticks();
    auto *raw = job.get();
    job->worker = std::thread([raw] { raw->run(); });
    path_render = std::move(job);
    render_view_open = true;
    sync_render_output();
    render_view_revision = 0;
    say("Rendering  (Esc closes, Ctrl+S saves)");
}

void Viewport::close_render_view() {
    render_output_menu.open = false;
    render_view_open = false;
    if (render_opened_compositor && node_editor.open &&
        node_editor.kind == NodeEditorKind::compositor)
        toggle_node_editor();
    render_opened_compositor = false;
    if (!path_render)
        return;
    // Kept, as Blender keeps its last render for F11: sampling stops, and
    // Ctrl+F12 shows it again, still recomposited as the graph changes.
    path_render->halt.store(true);
    bool has_image{};
    {
        const std::lock_guard lock(path_render->mutex);
        has_image = !path_render->pixels.empty();
    }
    if (path_render->gpu && !gpu_render_done && gpu_render_tracer &&
        gpu_render_built != 0 && gpu_render_tracer->samples() > 0) {
        // The GPU traces on this thread: hand the worker what is there, as
        // the finished film.
        const auto now = formwright_sdl::ticks();
        path_render->post_film(
            std::make_shared<const dcc::TraceFilm>(
                gpu_render_tracer->read_film()),
            static_cast<double>(now - gpu_render_started_ticks) / 1000.0,
            true);
        gpu_render_done = true;
        has_image = true;
    }
    if (!has_image)
        path_render.reset(); // nothing traced yet: nothing to keep
}

void Viewport::reopen_render_view() {
    if (render_view_open)
        return;
    if (!path_render) {
        say("No render to show yet -- F12 renders");
        return;
    }
    render_view_open = true;
    if (render_compositor_shown && !node_editor.open &&
        !paint_project_path.empty()) {
        render_view_opening = true;
        switch_node_editor(NodeEditorKind::compositor);
        render_view_opening = false;
        render_opened_compositor = node_editor.open;
        if (!render_viewer && render_aov < 0)
            render_composite = true;
    }
    render_output_menu.open = false;
    render_save_message.clear();
    render_save_path.clear();
    render_save_error = false;
    render_view_revision = 0; // upload the image whatever it last showed
    composite_checked = 0;
    watch_compositor();
    sync_render_output();
}

void Viewport::save_render_view() {
    if (!path_render)
        return;
    bool has_pixels{};
    std::uint32_t samples{};
    bool updating{};
    {
        const std::lock_guard lock(path_render->mutex);
        has_pixels = !path_render->pixels.empty();
        samples = path_render->samples;
        updating = path_render->published_generation !=
                   path_render->display_generation;
    }
    if (updating) {
        render_save_error = true;
        render_save_message = "The selected output is updating. Wait for it "
                              "to appear, then press Ctrl+S.";
        say_error(render_save_message);
        return;
    }
    if (!has_pixels) {
        render_save_error = true;
        render_save_message = "Nothing rendered yet. Wait for the first "
                              "sample, then press Ctrl+S.";
        say_error(render_save_message);
        return;
    }
    try {
        auto path = std::filesystem::absolute(paint_project_path);
        path.replace_filename(
            path.stem().string() + "_render" +
            dcc::render_format_extension(render_preferences.format));
        render_save_path = path.string();
        {
            const std::lock_guard lock(path_render->mutex);
            if (path_render->save_request)
                throw std::runtime_error("A render save is already queued");
            path_render->save_request = RenderSaveRequest{
                path,
                render_preferences.format,
                render_preferences.transparent,
                ++path_render->save_ticket,
                path_render->display,
                path_render->pass,
                path_render->composite,
                path_render->viewer,
                false,
                render_aov >= 0
                    ? dcc::render_aov_names()[static_cast<std::size_t>(
                                                  render_aov)]
                          .first
                    : "Composite",
                render_aov >= 7};
            ++path_render->display_generation;
        }
        path_render->wake.notify_all();
        render_save_error = false;
        render_save_message =
            "Saving render after " + std::to_string(samples) + " samples...";
        say(render_save_message + " to " + render_save_path);
    } catch (const std::exception &e) {
        render_save_error = true;
        render_save_message = std::string("Render save failed: ") + e.what();
        say_error(render_save_message + "  " + render_save_path);
    }
}

// Owns the window while the view is up, like the unsaved-work confirmation:
// keys and clicks go nowhere else. Window events still reach the renderer,
// and quitting still quits.
bool Viewport::render_view_event(const SDL_Event &event) {
    if (!render_view_open) {
        if (event.type != SDL_KEYDOWN ||
            formwright_sdl::key_sym(event) != SDLK_F12)
            return false;
        const auto mod = formwright_sdl::key_mod(event);
        if ((mod & KMOD_SHIFT) != 0)
            open_render_settings();
        else if ((mod & KMOD_CTRL) != 0)
            reopen_render_view();
        else
            open_render_view();
        return true;
    }
#if FORMWRIGHT_SDL3
    if (event.type >= SDL_EVENT_WINDOW_FIRST &&
        event.type <= SDL_EVENT_WINDOW_LAST)
        return false;
#else
    if (event.type == SDL_WINDOWEVENT)
        return false;
#endif
    if (event.type == SDL_QUIT)
        return false;
    if (render_output_menu.open && render_output_menu_event(event))
        return true;
    // The compositor editor under the render takes what happens over it, as
    // a Blender area under the pointer does; the render keeps the rest.
    auto &ed = node_editor;
    if (ed.open) {
        if (event.type == SDL_MOUSEMOTION ||
            event.type == SDL_MOUSEBUTTONDOWN ||
            event.type == SDL_MOUSEBUTTONUP || event.type == SDL_MOUSEWHEEL) {
            const auto screen = ui_screen();
            if (node_editor_mouse(event, static_cast<int>(screen[0]),
                                  static_cast<int>(screen[1])))
                return true;
        }
        // Typed text reaches the editor's field or Add search as it does
        // outside the render.
        if (event.type == SDL_TEXTINPUT)
            return false;
        if (event.type == SDL_KEYDOWN) {
            const auto key = formwright_sdl::key_sym(event);
            const auto mod = formwright_sdl::key_mod(event);
            const auto screen = ui_screen();
            const bool over = ed.mouse_y >= render_view_bottom(screen[1]);
            const bool owned = ed.typing || ed.picking || ed.grabbing ||
                               ed.menu != NodeEditor::Menu::none ||
                               ed.drag != NodeEditor::Drag::none;
            if (key != SDLK_F4 && key != SDLK_F12 && (over || owned)) {
                static_cast<void>(node_editor_key(static_cast<int>(key),
                                                  (mod & KMOD_SHIFT) != 0,
                                                  (mod & KMOD_CTRL) != 0));
                return true;
            }
        }
    }
    if (render_output_menu_event(event))
        return true;
    if (event.type == SDL_KEYDOWN) {
        const auto key = formwright_sdl::key_sym(event);
        const bool ctrl = (formwright_sdl::key_mod(event) & KMOD_CTRL) != 0;
        if (key == SDLK_F4 && !ctrl) {
            // F4: the compositor, edited under the render, which shows its
            // Composite unless a Viewer or pass was picked.
            if (ed.open && ed.kind == NodeEditorKind::compositor) {
                toggle_node_editor();
                render_compositor_shown = false;
                render_opened_compositor = false;
                sync_render_output();
            } else {
                render_compositor_shown = true;
                switch_node_editor(NodeEditorKind::compositor);
                render_opened_compositor = true;
                if (composite_graph && !render_viewer && render_aov < 0)
                    render_composite = true;
                sync_render_output();
            }
            return true;
        }
        if (key == SDLK_ESCAPE)
            close_render_view();
        else if (key == SDLK_F12)
            open_render_view();
        else if (key == SDLK_s && ctrl)
            save_render_view();
        else if (key == SDLK_t)
            adjust_render_setting(0, 1);
        else if (key == SDLK_LEFTBRACKET || key == SDLK_RIGHTBRACKET)
            adjust_render_setting(1, key == SDLK_LEFTBRACKET ? -1 : 1);
        else if (key == SDLK_d)
            adjust_render_setting(3, 1);
        else if (key == SDLK_TAB)
            step_render_view((formwright_sdl::key_mod(event) & KMOD_SHIFT) != 0);
    }
    return true;
}

std::filesystem::path Viewport::compositor_path() const {
    auto path = paint_project_path;
    path.replace_filename(path.stem().string() + ".compositor.json");
    return path;
}

// Twice a second while the render view is up: a changed graph file is read
// again and the render re-shown through it; one that will not parse keeps
// the last good graph and says why.
void Viewport::watch_compositor() {
    const auto now = formwright_sdl::ticks();
    if (composite_checked != 0 && now - composite_checked < 500)
        return;
    composite_checked = now;
    const auto path = compositor_path();
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(path, ec);
    if (ec) {
        if (composite_graph || !composite_error.empty()) {
            composite_graph.reset();
            composite_error.clear();
            composite_stamp = {};
            if (path_render)
                sync_render_output();
        }
        return;
    }
    if (stamp == composite_stamp)
        return;
    composite_stamp = stamp;
    std::ifstream in(path, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
    try {
        composite_graph = std::make_shared<const dcc::composite::Graph>(
            dcc::composite::parse_graph(text, path.parent_path()));
        composite_error.clear();
    } catch (const std::exception &e) {
        composite_error = e.what();
    }
    sync_render_output();
}

void Viewport::adopt_composite_graph(
    std::shared_ptr<const dcc::composite::Graph> graph) {
    composite_graph = std::move(graph);
    composite_error.clear();
    sync_render_output();
}

bool Viewport::render_passes_available() const {
    return path_render && path_render->passes;
}

int Viewport::render_output_mode() const {
    if (render_aov >= 0 && render_passes_available())
        return 10000 + render_aov;
    if (render_viewer && composite_graph) {
        const auto names = dcc::composite::viewer_names(*composite_graph);
        const auto it =
            std::find(names.begin(), names.end(), render_viewer_node);
        if (it != names.end())
            return 5 + static_cast<int>(it - names.begin());
    }
    return render_composite && composite_graph ? 4
                                               : static_cast<int>(render_pass);
}

void Viewport::sync_render_output() {
    if (render_view_open && path_render && !path_render->cryptomatte &&
        composite_graph && dcc::composite::reads_crypto(*composite_graph)) {
        // A kept render is not thrown away for it: F12 renders again.
        if (path_render->halt.load()) {
            say("Cryptomatte needs a new render -- F12 renders");
        } else {
            open_render_view();
            return;
        }
    }
    if (render_aov >= 0 && path_render && path_render->passes) {
        const auto &names = dcc::render_aov_names();
        const auto &socket =
            names.at(static_cast<std::size_t>(render_aov)).first;
        const auto graph = std::make_shared<const dcc::composite::Graph>(
            dcc::composite::parse_graph(
                "{\"nodes\":{\"in\":{\"type\":\"render_layers\"},"
                "\"out\":{\"type\":\"composite\",\"input\":\"in:" +
                socket + "\"}}}"));
        path_render->set_pass(render_pass, graph);
        return;
    }
    const bool editing = node_editor.open &&
                         node_editor.kind == NodeEditorKind::compositor &&
                         render_view_open;
    if (path_render)
        path_render->set_thumbs(editing ? composite_graph : nullptr,
                                compositor_thumb_outputs);
    if (!render_preview_node.empty() && composite_graph && path_render) {
        const auto names = dcc::composite::node_names(*composite_graph);
        if (std::find(names.begin(), names.end(), render_preview_node) !=
            names.end()) {
            path_render->set_pass(render_pass, composite_graph,
                                  render_preview_node + ":" +
                                      std::to_string(render_preview_output));
            return;
        }
    }
    if (render_viewer) {
        const auto names = composite_graph
                               ? dcc::composite::viewer_names(*composite_graph)
                               : std::vector<std::string>{};
        if (names.empty())
            render_viewer = false;
        else if (std::find(names.begin(), names.end(), render_viewer_node) ==
                 names.end())
            render_viewer_node = names.front();
    }
    if (path_render)
        path_render->set_pass(
            render_pass,
            render_composite || render_viewer ? composite_graph : nullptr,
            render_viewer ? render_viewer_node : "");
}

void Viewport::select_render_output(int mode) {
    const int aov = mode - 10000;
    if (aov >= 0 && aov < static_cast<int>(dcc::render_aov_names().size()) &&
        render_passes_available()) {
        render_aov = aov;
        render_preview_node.clear();
        render_composite = render_viewer = false;
        render_output_menu.open = false;
        render_save_message.clear();
        sync_render_output();
        return;
    }
    const auto names = composite_graph
                           ? dcc::composite::viewer_names(*composite_graph)
                           : std::vector<std::string>{};
    if (mode < 0 || mode >= 5 + static_cast<int>(names.size()) ||
        (mode >= 4 && !composite_graph))
        return;
    render_output_menu.open = false;
    render_aov = -1;
    render_preview_node.clear();
    render_composite = mode == 4;
    render_viewer = mode >= 5;
    if (render_viewer)
        render_viewer_node = names[static_cast<std::size_t>(mode - 5)];
    else if (mode < 4)
        render_pass = static_cast<dcc::TracePass>(mode);
    render_save_message.clear();
    render_save_path.clear();
    sync_render_output();
}

bool Viewport::collect_compositor_thumbs() {
    if (!path_render)
        return false;
    const std::lock_guard lock(path_render->mutex);
    if (path_render->thumb_revision != compositor_thumb_uploaded) {
        compositor_thumb_uploaded = path_render->thumb_revision;
        compositor_thumb_names = path_render->thumb_names;
        compositor_thumb_w = path_render->thumb_w;
        compositor_thumb_h = path_render->thumb_h;
        compositor_thumb_cols = path_render->thumb_cols;
        compositor_thumb_rows = path_render->thumb_rows;
        upload_rgba(compositor_thumb_texture,
                    compositor_thumb_w * compositor_thumb_cols,
                    compositor_thumb_h * compositor_thumb_rows,
                    path_render->thumb_pixels);
    }
    return compositor_thumb_texture != 0 && !compositor_thumb_names.empty();
}

void Viewport::preview_compositor_node(const std::string &name,
                                       std::size_t output) {
    render_preview_node = name;
    render_preview_output = output;
    if (!name.empty())
        compositor_thumb_outputs[name] = output;
    if (!name.empty()) {
        render_aov = -1;
        render_viewer = false;
    }
    render_composite = true;
    sync_render_output();
}

void Viewport::save_compositor_outputs() {
    if (!path_render || !composite_graph ||
        !dcc::composite::has_file_outputs(*composite_graph))
        return;
    try {
        static_cast<void>(dcc::composite::file_output_paths(*composite_graph));
        {
            const std::lock_guard lock(path_render->mutex);
            if (path_render->samples == 0)
                throw std::runtime_error("Wait for the first sample");
            if (path_render->save_request)
                throw std::runtime_error("A render save is already queued");
            path_render->save_request =
                RenderSaveRequest{{},
                                  dcc::RenderFormat::exr_float,
                                  true,
                                  ++path_render->save_ticket,
                                  path_render->display,
                                  path_render->pass,
                                  composite_graph,
                                  {},
                                  true};
            ++path_render->display_generation;
        }
        path_render->wake.notify_all();
        render_save_error = false;
        render_save_message = "Writing compositor outputs...";
    } catch (const std::exception &e) {
        render_save_error = true;
        render_save_message = e.what();
        say_error(render_save_message);
    }
}

void Viewport::step_render_view(bool back) {
    const auto names = composite_graph
                           ? dcc::composite::viewer_names(*composite_graph)
                           : std::vector<std::string>{};
    const auto choices = dcc::render_output_options(
        composite_graph != nullptr, names, render_passes_available());
    auto at =
        std::find_if(choices.begin(), choices.end(), [&](const auto &choice) {
            return choice.mode == render_output_mode();
        });
    int index =
        at == choices.end() ? 0 : static_cast<int>(at - choices.begin());
    do {
        index = (index + (back ? -1 : 1) + static_cast<int>(choices.size())) %
                static_cast<int>(choices.size());
    } while (!choices[static_cast<std::size_t>(index)].enabled);
    select_render_output(choices[static_cast<std::size_t>(index)].mode);
}

void Viewport::update_render_view() {
    if (!render_view_open || !path_render)
        return;
    watch_compositor();
    if (path_render->gpu) {
        formwright_crash::step("F12 GPU render");
        advance_gpu_render();
    }
    const std::lock_guard lock(path_render->mutex);
    if (path_render->saved_ticket != 0 &&
        path_render->saved_ticket == path_render->save_ticket) {
        render_save_message = path_render->saved_message;
        render_save_path = path_render->saved_path;
        render_save_error = path_render->save_failed;
    }
    if (path_render->revision == render_view_revision ||
        path_render->pixels.empty())
        return;
    render_view_revision = path_render->revision;
    upload_rgba(render_view_texture, path_render->settings.width,
                path_render->settings.height, path_render->pixels);
}

namespace {

std::string render_status(std::uint32_t samples, std::uint32_t limit,
                          double seconds, bool finished, bool stopped) {
    char time[32];
    std::snprintf(time, sizeof time, "%.1f s", seconds);
    return std::string(finished && stopped && samples < limit ? "Stopped  "
                       : finished ? "Done  "
                                  : "Rendering  ") +
           std::to_string(samples) + " / " + std::to_string(limit) +
           " samples  " + time;
}

} // namespace

void Viewport::draw_render_view(std::vector<UiVertex> &ui, int width,
                                int height) {
    if (!render_view_open || !path_render)
        return;
    follow_compositor_selection();
    const float w = static_cast<float>(width);
    // Above the compositor editor while it is open under the render.
    const float h = render_view_bottom(static_cast<float>(height));
    ui_rect(ui, 0.F, 0.F, w, h, kCanvas.r, kCanvas.g, kCanvas.b, 0.5F, 2.F);
    std::string status;
    std::string error;
    std::string graph_error;
    {
        const std::lock_guard lock(path_render->mutex);
        status = render_status(path_render->samples, path_render->sample_limit,
                               path_render->seconds, path_render->finished,
                               path_render->halt.load());
        if (path_render->settings.adaptive_sampling)
            status +=
                "  Adaptive: " + std::to_string(path_render->active_pixels) +
                " active pixels";
        if (path_render->published_generation !=
            path_render->display_generation)
            status = "Updating output...  " + status;
        char stops[16];
        std::snprintf(stops, sizeof stops, "%+.1f EV",
                      path_render->display.exposure);
        status += std::string("    ") +
                  dcc::trace_tone_map_name(path_render->display.tone_map) +
                  "  " + stops +
                  (path_render->display.denoiser == dcc::TraceDenoiser::off
                       ? std::string()
                       : std::string("  ") +
                             denoiser_label(path_render->display.denoiser));
        status +=
            std::string("    ") +
            (render_aov >= 0
                 ? dcc::render_aov_names()[static_cast<std::size_t>(
                                               render_aov)]
                       .second
             : !render_preview_node.empty() && path_render->composite
                 ? "Preview: " + render_preview_node +
                       [&] {
                           const auto labels =
                               compositor_output_labels(render_preview_node);
                           return labels.size() > 1 &&
                                          render_preview_output < labels.size()
                                      ? " -- " + labels[render_preview_output]
                                      : std::string();
                       }()
             : render_viewer ? "Viewer: " + render_viewer_node
             : path_render->composite
                 ? std::string("Composite")
                 : std::string(dcc::trace_pass_name(path_render->pass))) +
            "    " + std::to_string(path_render->settings.width) + "x" +
            std::to_string(path_render->settings.height);
        error = path_render->error;
        if (!path_render->composite_error.empty())
            graph_error = "Compositor: " + path_render->composite_error;
    }
    // A graph that will not parse or run is the line's news, short of a
    // failed render; the image stays up, shown without it.
    if (!composite_error.empty())
        graph_error =
            compositor_path().filename().string() + ": " + composite_error;
    if (render_view_revision != 0 && error.empty()) {
        // The image keeps its own proportions, as large as fits above the
        // status bar, centred.
        const float iw = static_cast<float>(path_render->settings.width);
        const float ih = static_cast<float>(path_render->settings.height);
        const float room = std::max(1.F, h - kBarH - kRenderHeaderH);
        const float fit = std::min(w / iw, room / ih);
        const float dw = iw * fit, dh = ih * fit;
        ui_image(ui, (w - dw) * 0.5F, kRenderHeaderH + (room - dh) * 0.5F, dw,
                 dh);
    }
    ui_rect(ui, 0.F, h - kBarH, w, kBarH, kElevated.r, kElevated.g,
            kElevated.b, 0.85F, 2.F);
    const std::string line = !error.empty()         ? "Render failed: " + error
                             : !graph_error.empty() ? graph_error
                                                    : status;
    const Rgb tint = error.empty() && graph_error.empty() ? kFg : kDanger;
    const std::string hint =
        w > 1200.F ? "Tab output   T tone map   [ ] exposure   D denoise   "
                     "F4 compositor   Esc close   F12 restart   Ctrl+S save"
                   : "Tab output   F4 compositor   Esc close   Ctrl+S save";
    const float hint_x =
        std::max(w * 0.5F, w - text_width(hint, 0.75F) - 12.F);
    ui_text(ui, 12.F, h - kBarH + 7.F, clip_text(line, hint_x - 28.F, 0.9F),
            tint.r, tint.g, tint.b, 1.F, 0.9F);
    ui_text(ui, hint_x, h - kBarH + 8.F,
            clip_text(hint, w - hint_x - 12.F, 0.75F), kMuted.r, kMuted.g,
            kMuted.b, 1.F, 0.75F);
    // The render covers the normal toast. Keep a receipt here until another
    // save or render replaces it, including the full destination on failure.
    if (!render_save_message.empty()) {
        auto lines =
            wrap_text(render_save_message, std::max(w - 64.F, 1.F), 0.85F);
        if (!render_save_path.empty()) {
            const auto paths =
                wrap_text(render_save_path, std::max(w - 64.F, 1.F), 0.85F);
            lines.insert(lines.end(), paths.begin(), paths.end());
        }
        const float panel_h = 24.F + 21.F * static_cast<float>(lines.size());
        const float y = std::max(8.F, h - kBarH - panel_h - 12.F);
        ui_round_rect(ui, 12.F, y, w - 24.F, panel_h, 6.F, kElevated.r,
                      kElevated.g, kElevated.b, 0.5F, 2.F);
        const auto ink = render_save_error ? kDanger : kFg;
        for (std::size_t i = 0; i < lines.size(); ++i)
            ui_text(ui, 28.F, y + 12.F + 21.F * static_cast<float>(i),
                    lines[i], ink.r, ink.g, ink.b, 1.F, 0.85F);
    }
    draw_render_output_menu(ui, width, height);
}

} // namespace formwright_viewport
