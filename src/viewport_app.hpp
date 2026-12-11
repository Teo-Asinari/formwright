// The viewport session: everything run_viewport used to keep in locals, and
// the operations on it. Each member function lives in the source file for its
// area -- viewport.cpp (setup, the frame loop, camera), viewport_events.cpp,
// viewport_render.cpp, viewport_ui.cpp, viewport_outliner.cpp,
// viewport_uv.cpp, viewport_paint.cpp and viewport_sculpt.cpp.
#pragma once
#include "dcc/baking.hpp"
#include "dcc/brush_dynamics.hpp"
#include "dcc/brush_image.hpp"
#include "dcc/brush_materials.hpp"
#include "dcc/composite.hpp"
#include "dcc/detail_maps.hpp"
#include "dcc/environment.hpp"
#include "dcc/gpu_material_graph.hpp"
#include "dcc/mesh_edit.hpp"
#include "dcc/number_edit.hpp"
#include "dcc/outliner_ops.hpp"
#include "dcc/paint_coverage.hpp"
#include "dcc/paint_pattern.hpp"
#include "dcc/path_trace.hpp"
#include "dcc/render_menu.hpp"
#include "dcc/render_output_menu.hpp"
#include "dcc/render_preferences.hpp"
#include "dcc/retopo.hpp"
#include "dcc/sculpt_gesture.hpp"
#include "dcc/session_record.hpp"
#include "dcc/stamp_import.hpp"
#include "dcc/surface_graph.hpp"
#include "dcc/texture_export.hpp"
#include "dcc/viewport_keymap.hpp"
#include "dcc/voxel_material.hpp"
#include "dcc/voxel_smart_material.hpp"
#include "dcc/world_graph.hpp"
#include "gpu_path_trace.hpp"
#include "gpu_trace_resolve.hpp"
#include "json_value.hpp"
#include "viewport_common.hpp"
#include "viewport_frame_capture.hpp"
#include "viewport_logo.hpp"
#include "viewport_theme.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <exception>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>

namespace formwright_viewport {

// What a mesh vertex carries of the voxel paint around it
// (PreviewVertexMaterial's layout).
[[nodiscard]] dcc::PreviewVertexMaterial
vertex_paint(const dcc::SparseVoxelMaterial::Blend &blend);

// Path tracing jobs and their captured inputs (src/viewport_path_trace.cpp).
struct PathRenderJob;
struct AgentProp;
struct LiveTraceJob;
struct TraceCapture;

enum class FixtureField : std::uint8_t {
    light_type,
    intensity,
    hue,
    saturation,
    value,
    cone,
    inner_cone,
    projection,
    lens,
    near_clip,
    far_clip,
    depth_of_field,
    fstop,
    focus_distance,
    aperture_blades,
    aperture_rotation,
    aperture_ratio,
    focus_object,
    radius,
    sun_angle,
    area_shape,
    area_size,
    area_size_y
};

struct UvUnwrapJob;
struct EngineExportJob;
// A Game-Ready Copy's paint as a refresh found it, read on the main thread
// so a worker can carry it onto the new UVs: the stack, the old copy's
// geometry in the sculpt's raw frame, and what Base was seeded from.
// `mark` is the paint history's position when read from an open session;
// if it moves before the refresh lands, the carry is redone.
struct CopyPaint {
    dcc::PaintedTextureSet set;
    std::vector<dcc::Vec3> positions, normals;
    std::vector<std::array<float, 2>> uvs;
    std::vector<std::uint32_t> indices;
    std::vector<dcc::PaintedChannel> old_seed;
    bool from_session{};
    std::array<std::uint64_t, 3> mark{};
};

// A node, socket or field on the World editor's canvas
// (viewport_node_editor.cpp).
struct NodeItem;
// The graphs the node editor panel shows.
enum class NodeEditorKind : std::uint8_t { world, compositor, surface };

struct Viewport {
    Viewport() = default;
    Viewport(const Viewport &) = delete;
    Viewport &operator=(const Viewport &) = delete;

    // Opens the window and scene; nonzero if either failed. Then frames until
    // the window closes, and tears down.
    int run();
    int setup();
    // Opening a file (src/viewport_loading.cpp): read on a worker thread
    // behind a loading screen; what did not come across is listed after.
    struct LoadState {
        std::mutex mutex;
        std::string stage;
        std::size_t done{}, total{};
        // The share of the whole load done, and where it will be when the
        // current step ends; -1 when unknown, and the bar sweeps instead.
        double fraction{-1.0}, next{-1.0};
        std::uint64_t step_started{};
        // What the bar shows, eased toward `fraction`; main thread only.
        float shown{};
        std::uint64_t shown_at{};
        std::atomic<bool> finished{}, cancel{};
        std::exception_ptr error;
        std::uint64_t started{};
        bool cancellable{true};
        void set_stage(std::string text, double from = -1.0, double to = -1.0);
        // Caller holds `mutex`.
        void set_fraction(double from, double to);
    };
    struct NotesLayout {
        float x{}, y{}, w{}, h{};
        int rows{};
    };
    void load_scene_for_setup(LoadState &state);
    bool load_with_progress();
    void draw_loading_screen(LoadState &state, const std::string &title);
    // The loading screen's frosted pane over the blurred splash.
    struct LoadingBar {
        float from{0.F}, to{0.F}; // the filled span, as fractions
    };
    // Centred in the window, or in its left `region_width` pixels.
    void draw_loading_card(const std::string &title, const std::string &line,
                           LoadingBar bar, const std::string &elapsed,
                           int width, int height, float region_width = 0.F);
    void draw_glass_card(float x, float y, float w, float h, int width,
                         int height);
    // The startup splash: the logo, the name and the credit on the glass
    // card, while splash_until is ahead.
    void draw_splash(int width, int height);
    // Runs `work` on a worker thread while the window shows `title` and its
    // stage, keeping the window responsive; rethrows what `work` throws.
    void run_blocking(const std::string &title,
                      const std::function<void(LoadState &)> &work,
                      bool cancellable = false);
    // `image`, when set, is what UI mode 3 (ui_image) samples.
    void draw_ui_batch(const std::vector<UiVertex> &ui, int width, int height,
                       GLuint image = 0);
    NotesLayout import_notes_layout() const;
    void draw_import_notes(std::vector<UiVertex> &ui);
    bool import_notes_event(const SDL_Event &event);
    std::vector<std::string> import_notes;
    // Whether the scene's textures show exactly the stacks in opened_project,
    // as binding them would. A save records it, so opening can skip binding.
    bool painted_textures_bound = false;
    // The surface brush's radius on screen, in logical pixels: what a new
    // sculpt session starts from (Blender's default is 50).
    float surface_brush_pixels = 50.F;
    // Alt+F: every surface lit by its triangle's own normal, facets showing.
    bool flat_shading = false;
    // Which side the outliner, menus and panels dock to: the left unless the
    // palette's Swap Handedness moved them. Notices take the other side.
    // Kept beside the UI zoom between sessions.
    bool right_handed = false;
    [[nodiscard]] float outliner_x(float width) const {
        return right_handed ? width - outliner_width : 0.F;
    }
    // A panel w wide, inset from the docking side -- past the outliner when
    // it is open.
    [[nodiscard]] float dock_x(float w, float inset, float width) const {
        const float edge = (outliner_open ? outliner_width : 0.F) +
                           (second_outliner ? outliner_width : 0.F) + inset;
        return right_handed ? std::max(16.F, width - edge - w) : edge;
    }
    [[nodiscard]] float far_x(float w, float inset, float width) const {
        return right_handed ? inset : width - w - inset;
    }
    [[nodiscard]] bool over_outliner(float x, float width) const {
        const float left = outliner_x(width);
        return outliner_open && x >= left && x < left + outliner_width;
    }
    void swap_handedness();
    // Shift+Alt+F: Solid skips the triangles facing away from the camera. On a
    // closed sculpt they are hidden anyway, and skipping them roughly halves
    // what a dense mesh costs to draw; open surfaces vanish from behind.
    bool cull_back_faces = true;
    // The sculpt panel's ADD / SUBTRACT pill, x y w h in logical pixels, as
    // last drawn; zero width when not shown.
    std::array<float, 4> invert_pill{};
    void toggle_sculpt_invert();
    bool show_import_notes = false;
    int import_notes_scroll = 0;
    double load_seconds = 0.0;
    void handle_events();
    bool console_choice_event(const SDL_Event &event);
    // Locals one frame's scene pass hands to its UI pass.
    struct FrameLocals {
        int width{}, height{};
        std::optional<dcc::Vec3> reticle_hit;
        dcc::Vec3 reticle_normal{0.F, 1.F, 0.F};
        dcc::BrushReticle reticle{};
        bool have_cursor{};
        std::size_t cursor_index{};
    };
    struct RenderEvaluation {
        std::uint64_t revision{};
        std::uint64_t render_hash{};
        std::vector<Mat4> object_models;
        std::vector<char> object_deleted;
        std::vector<dcc::PreviewLight> lights;
        std::vector<dcc::PreviewDraw> draws;
        std::vector<ChannelSet> channels;
        dcc::Vec3 ambient{};
        float exposure{};
        float env_exposure{};
        bool shadows_on{};
        std::uint8_t shade_mode{};
        dcc::Vec3 target{};
        float yaw{}, pitch{}, distance{};
        bool ortho{};
    };
    void render_scene(FrameLocals &locals);
    // Still frames. When nothing that draws the 3D view has changed, the
    // last frame's scene, which render_ui keeps in glass_tex[0] for the
    // glass, goes back on screen instead of being drawn again, and the glass
    // keeps its blur. Input over the view, any running job or effect, and
    // half a second's age all draw it afresh.
    [[nodiscard]] std::uint64_t scene_still_key();
    bool scene_may_reuse();
    void reuse_scene(FrameLocals &locals);
    // Set by handle_events for anything but the pointer moving over the
    // outliner.
    bool scene_input = false;
    // Any event at all this frame, and whether something runs on its own.
    bool frame_event = false, scene_busy = false;
    // Frames in a row with neither; past half a second the loop waits for
    // input (or 100 ms) instead of drawing the same frame 60 times a second.
    int quiet_frames = 0;
    bool scene_reused = false, scene_cached = false;
    // Whether the kept scene was drawn for a clean capture (no overlays): a
    // frame of the other kind draws afresh rather than reuse it.
    bool scene_was_clean = false;
    std::uint64_t still_key = 0;
    int scene_age = 0;
    void render_ui(FrameLocals &locals);
    void publish_render_evaluation();
    void refresh_preview_textures();
    [[nodiscard]] std::uint64_t render_dependency_hash() const noexcept;

    // What run_viewport was called with.
    std::filesystem::path preview;
    std::filesystem::path journal;
    std::filesystem::path *reload_request{};
    // --headless: the window is never shown; --agent DIR: the inbox.
    bool headless = false;
    std::filesystem::path agent_dir;

    // The agent inbox (src/viewport_agent.cpp, docs/AGENT_DRIVEN_WORKFLOW.md):
    // requests dropped as JSON files are run one at a time, between frames,
    // as a sequence of steps; each step runs once a frame until it is done.
    struct AgentStep {
        std::function<bool()> run; // true when finished
    };
    struct AgentRequest {
        std::string id, method;
        dcc::rec::Value body;
        bool started = false;
        std::deque<AgentStep> steps;
        std::string result; // a JSON object's text, sent with the reply
        std::string error;
    };
    std::deque<AgentRequest> agent_queue;
    std::chrono::steady_clock::time_point agent_scanned{};
    // What the app said lately (say, say_error), for the agent to read.
    std::deque<std::string> agent_log;
    // Text events keep a pointer under SDL3; these outlive the frame.
    std::deque<std::string> agent_texts;
    bool agent_mods = false; // modifiers held for this frame's events
    std::uint64_t agent_frame_count = 0;
    void agent_frame();
    void agent_scan();
    void agent_reply(const AgentRequest &request);
    [[nodiscard]] std::filesystem::path agent_inbox() const;
    // Keys the agent pressed and handle_events has not seen yet, so the
    // contribution log can tell them from the hand's.
    std::deque<SDL_Keycode> agent_keys;
    bool last_key_by_agent = false; // the key being handled now

    // Proposals (src/viewport_proposal.cpp): the agent's work held for the
    // user to keep (Enter) or reject (Ctrl+Backspace).
    struct Proposal {
        std::string id, label;
        bool open = false;
    };
    Proposal proposal;
    // After a keep, the hand's changes are corrections of it for a while.
    std::string correction_of;
    std::chrono::steady_clock::time_point correction_until{};
    static constexpr std::chrono::minutes kCorrectionWindow{10};
    // The proposal a reject reopened from, put back on the first frame.
    std::filesystem::path proposal_restore;
    [[nodiscard]] std::filesystem::path proposal_dir() const;
    void propose(const std::string &label, std::string_view by);
    void accept_proposal(std::string_view by);
    void reject_proposal(std::string_view by);
    void forget_proposal_files(const std::string &id);
    void resume_from_proposal(const std::filesystem::path &opened);
    void apply_proposal_restore();

    // The contribution log (src/viewport_contrib.cpp): one line per stroke,
    // named key action and changing agent request, saying who made it.
    [[nodiscard]] std::filesystem::path contrib_path() const;
    void log_contribution(std::string_view author,
                          const dcc::rec::Json &entry);
    void contrib_input(const SDL_Event &event);
    void contrib_key(const SDL_Event &event);
    void contrib_frame();
    void finish_contrib_stroke();
    [[nodiscard]] const dcc::KeyAction *
    key_action_for(SDL_Keycode key, bool ctrl, bool shift, bool alt) const;
    std::string contrib_session;
    std::uint64_t contrib_serial_seen = 0;
    bool contrib_stroke = false;
    std::string contrib_stroke_author;
    dcc::rec::Json contrib_stroke_entry;
    std::chrono::steady_clock::time_point contrib_stroke_start{};
    // Where the pointer went: this frame's events, and the stroke's so far,
    // in screenshot pixels as x0, y0, x1, y1.
    std::array<float, 4> contrib_frame_box{}, contrib_stroke_box{};
    bool contrib_frame_moved = false, contrib_stroke_moved = false;
    std::size_t contrib_stroke_reached = 0;
    float contrib_stroke_peak = 0.F;
    // The last press came from the agent's pointer
    // (formwright_sdl::kReplayMouse) rather than the hand's.
    bool contrib_press_synthetic = false;

    dcc::PreviewScene scene{};
    std::optional<dcc::Project> opened_project{};
    std::filesystem::path seam_path{};
    std::string seam_source{};
    SDL_Window *window{};
    SDL_GLContext context{};
#if defined(_WIN32)
    IDXGIAdapter3 *gpu_adapter{};
#endif
    std::shared_ptr<dcc::OpenGlGpuTileStorage> tile_backend{};
    dcc::TiledRgbaImage viewport_image{64, 64};

    GLuint vao{};
    GLuint vbo{};
    GLuint ebo{};
    // The scene's voxel paint (PreviewScene::vertex_materials), attributes
    // 4-7 of `vao`; uploaded when geometry_revision moves.
    GLuint vertex_paint_bo{};
    // Recovery: a copy of the session beside the project
    // (<name>.recovery.andcc), written when something is unsaved and the
    // user has paused, at most every few minutes, and at once when input
    // stops reaching the app (formwright_crash::take_input_stall). A save or a
    // clean exit removes it; opening a project with a newer one opens that.
    [[nodiscard]] std::filesystem::path recovery_path() const;
    [[nodiscard]] std::uint64_t unsaved_key() const;
    void autosave_tick();
    bool write_recovery(const char *why);
    // The pause's copy is written behind the user: snapshotted in a frame,
    // compressed and written on a worker (start_recovery_job), its outcome
    // reported once done (settle_recovery_job).
    struct RecoveryJob {
        std::future<void> result;
        std::filesystem::path path;
        std::uint64_t started{};
        std::uint64_t snapshot_ms{};
    } recovery_job;
    void start_recovery_job();
    void settle_recovery_job(bool wait);
    std::uint64_t autosave_ticks{};
    std::uint64_t autosaved_key{};
    std::uint64_t last_input_ticks{};
    bool opened_recovery = false;
    // A stroke whose button release never arrived is released after the
    // button and pen have been up this long (release_lost_stroke).
    std::uint64_t stroke_up_since{};
    void release_lost_stroke();
    // The surface detail patterns, one layer each, made on first use.
    GLuint detail_maps_tex{};
    // Custom surface relief on the GPU (dcc::ReliefPack, as two R32UI
    // buffer textures): the scene's layers (PreviewScene::reliefs), and the
    // live voxel sculpt's own, patched in place as strokes change it.
    struct ReliefGpu {
        GLuint table_bo{}, table_tex{}, tile_bo{}, tile_tex{};
        std::size_t tile_words{}; // the tile buffer's size, in words
    };
    ReliefGpu relief_scene_gpu, relief_live_gpu;
    // The layers last uploaded, by identity: any scene change that swaps,
    // adds or drops one repacks them.
    std::vector<const dcc::SurfaceRelief *> relief_scene_uploaded;
    // Where each live relief cell sits in the tile buffer: its tile's first
    // word and its paint block's (dcc::kReliefNoTile until it is painted).
    // Words are handed out in order and kept, so a stroke rewrites cells in
    // place; a buffer outgrown is uploaded whole.
    struct LiveReliefSlot {
        std::uint32_t tile{};
        std::uint32_t paint{0xFFFFFFFFU};
    };
    std::map<dcc::VoxelCoord, LiveReliefSlot> relief_live_slots;
    std::size_t relief_live_words = 0;
    std::uint64_t relief_live_generation = ~std::uint64_t{0};
    std::uint64_t relief_live_revision = ~std::uint64_t{0};
    void upload_relief_table(ReliefGpu &gpu,
                             std::span<const std::uint32_t> table);
    void upload_relief_tiles(ReliefGpu &gpu,
                             std::span<const std::uint32_t> tiles);
    void sync_scene_relief_gpu();
    void sync_live_relief_gpu();
    void bind_relief(const ReliefGpu &gpu);
    void bind_detail_maps();
    // Where a project keeps it: Project::volumes under this name.
    static constexpr std::string_view kVertexPaintBlob = "scene/vertex_paint";
    std::uint64_t vertex_paint_uploaded{};
    bool scene_vertex_paint{};
    GLuint pipeline{};
    GLuint grid_pipe{}, grid_backdrop_pipe{}; // floor; axis-view backdrop
    // The floor's last image, reused while nothing it depends on changes:
    // its own sums were 2 ms of a 4K frame. See render_scene.
    GLuint grid_cached_pipe{}, grid_cache_fbo{}, grid_cache_tex{};
    int grid_cache_w = 0, grid_cache_h = 0;
    std::vector<float> grid_cache_inputs; // what the image was drawn from
    bool grid_cache_ready = false;
    GLuint ui_pipe{};
    GLuint blur_pipe{};
    GLuint shadow_pipe{};
    GLuint paint_depth_pipe{};
    GLuint paint_dab_pipe{};
    GLuint paint_coverage_pipe{};
    GLuint reduce_pipe{};
    GLuint seed_pipe{};
    GLuint triplanar_pipe{};
    GLuint layer_pipe{};
    GLuint mask_combine_pipe{};
    GLuint anchor_pipe{};
    GLuint filter_blur_pipe{};
    GLuint filter_spatial_pipe{};
    // Layers composite_paint_layers stops before; npos is all of them.
    std::size_t composite_end{static_cast<std::size_t>(-1)};
    GLuint paint_uv_pipe{};
    GLuint paint_fill_pipe{};
    GLuint uv_mask_pipe{};
    GLuint freeze_raster_pipe{}, freeze_finish_pipe{};
    // Baking the probe, the prefilter chain and the BRDF table costs a
    // fraction of a second once, and nothing per frame afterwards.
    Environment environment{};
    std::array<float, 27> probe_coefficients{};
    GLuint blur_vao{};
    // Full frame, quarter, sixteenth, and a second sixteenth the wider blur
    // radii ping-pong through.
    GLuint glass_fbo[4]{};
    GLuint glass_tex[4]{};
    // The blur radius the backdrop was last made with: a reused scene still
    // needs a new blur when the slider moves.
    float glass_blur_made{-1.F};
    int glass_w = 0;
    int glass_h = 0;
    GLuint grid_vao{};
    GLuint grid_vbo{};
    GLuint outline_mask_pipe{};
    GLuint outline_pipe{};
    GLuint outline_fbo{};
    GLuint outline_tex{};
    GLuint outline_depth{};
    GLuint outline_tmp_fbo{};
    GLuint outline_tmp_tex{};
    int outline_w = 0;
    int outline_h = 0;
    std::uint64_t outline_mask_key = 0; // what the kept mask shows
    // The window's framebuffer has alpha, so the mesh pass writes the
    // selection there and the outline reads it instead of drawing the
    // selected meshes again.
    bool frame_alpha = false;
    void make_frame_opaque();
    GLuint overlay_pipe{}, overlay_point_pipe{};
    GLuint uv_overlay_pipe{}, uv_overlay_point_pipe{};
    GLuint overlay_vao{};
    GLuint overlay_vbo{};
    // The UVs under the model overlay's checker fill (attribute 2).
    GLuint overlay_uv_vbo{};
    GLuint ui_vao{};
    GLuint glass_card_pipe{}; // the loading screen's backdrop and card
    // The live look (viewport_theme.hpp): re-read when theme.json or
    // glass_card.frag in the theme folder changes. F11 holds the loading
    // card on screen to look at it.
    Theme theme;
    FileWatch theme_watch, shader_watch;
    std::uint64_t theme_checked{};
    // Lookdev (viewport_lookdev.cpp), F11 or Ctrl+Shift+L.
    bool lookdev_open = false;
    // Lookdev's performance readout: GPU time of the scene and of the UI
    // (with the glass) per frame, and the frame-to-frame time.
    GpuTimer scene_timer, ui_timer;
    // The scene pass in stages: prepare (shadows, prepass, paint), meshes,
    // outline, sculpt and edit mesh, grid, overlays.
    GpuMarks scene_marks;
    // The UI's stages: the glass copy and blur, building the batch (a gap on
    // the GPU while the CPU works), the batch, the atlas, Lookdev.
    GpuMarks ui_marks;
    // CPU milliseconds spent in render_scene and render_ui this frame, the
    // latter up to the swap (which waits on the display), and in the swap.
    double scene_cpu_ms = 0.0, ui_cpu_ms = 0.0, swap_cpu_ms = 0.0;
    // The slowest frame's times since the agent last asked (ping).
    double scene_cpu_peak = 0.0, ui_cpu_peak = 0.0, other_cpu_peak = 0.0;
    // Events, jobs and everything else before the scene, this frame.
    double other_cpu_ms = 0.0;
    std::array<float, 120> frame_ms_history{};
    std::size_t frame_ms_at = 0;
    // agent_props() for this frame's panels (frame_props()): built once a
    // frame, not once per row drawn.
    std::shared_ptr<const std::vector<AgentProp>> frame_props_cache;
    std::size_t frame_props_frame = ~std::size_t{0};
    std::uint64_t last_frame_ticks{};
    void draw_lookdev_metrics(std::vector<UiVertex> &ui, float x, float y,
                              float w);
    int lookdev_element = 0; // a LookdevElement
    int lookdev_row = 0, lookdev_scroll = 0, lookdev_slot = 0;
    bool lookdev_dragging = false, lookdev_capture = false;
    bool lookdev_islands_before = false;
    std::uint8_t lookdev_atlas_before{}; // an AtlasView, declared further on
    // The object picked before Lookdev showed a light's panel, restored on
    // leaving that element; -2 when Lookdev has not changed it.
    int lookdev_cursor_before = -2;
    bool lookdev_panel_left = false, lookdev_panel_hidden = false;
    std::uint64_t lookdev_dirty_at{};
    void toggle_lookdev();
    void restore_lookdev_cursor();
    void enter_lookdev_element();
    void lookdev_changed();
    void flush_lookdev();
    bool lookdev_key(int key, bool shift, bool ctrl);
    bool lookdev_mouse(const SDL_Event &event, int width, int height);
    void save_lookdev_slot(int slot);
    void load_lookdev_slot(int slot);
    void draw_lookdev(int width, int height);
    void capture_lookdev();
    // Writes the back buffer, as it is about to be shown, as a PNG.
    void write_frame_png(const std::filesystem::path &path);
    // Where the frame being drawn goes as a PNG once it is finished; empty
    // for none.
    std::string frame_shot;
    // Every frame to a folder while the agent records (`record`).
    std::unique_ptr<FrameCapture> frame_capture;
    // With `record` fps set: replay's clock while recording, moved on by
    // 1/capture_fps per captured frame (replay_clock).
    double capture_fps = 0.0;
    double capture_clock = 0.0;
    // `clean` on `record` or `screenshot`: the frame is taken when the scene
    // is drawn and before the interface goes over it, and the scene leaves
    // out its overlays (reticle, tube ghost, gizmos), so a demo video or
    // still shows the model alone.
    bool capture_clean = false;
    bool frame_shot_clean = false;
    [[nodiscard]] bool clean_frame() const {
        return (frame_capture && capture_clean) ||
               (!frame_shot.empty() && frame_shot_clean);
    }
    // Takes the frame for `screenshot` and `record`; `clean` says which of
    // the two points in a frame this is, so each is taken once.
    void take_frame_captures(bool clean);
    [[nodiscard]] double replay_clock() const;
    // The agent's `view_lock`: frames are drawn from this pose while strokes
    // replay from their own cameras, so a recording holds one angle.
    struct ViewPose {
        dcc::Vec3 target{};
        float yaw{}, pitch{}, distance{}, view_half{};
        bool ortho{};
    };
    std::optional<ViewPose> view_lock;
    [[nodiscard]] ViewPose view_pose() const {
        return {target, yaw, pitch, distance, view_half, ortho};
    }
    void set_view_pose(const ViewPose &p) {
        target = p.target;
        yaw = p.yaw;
        pitch = p.pitch;
        distance = p.distance;
        view_half = p.view_half;
        ortho = p.ortho;
    }
    // The Logo element: designs from logos/*.frag (and the built-in one),
    // their values in logo.json.
    std::vector<LogoDesign> logo_designs;
    std::size_t logo_design = 0;
    std::map<std::string, LogoValues> logo_values;
    std::uint64_t logo_scanned{};
    bool logo_loaded = false;
    std::vector<ThemeParam> lookdev_params();
    void scan_logo_designs();
    LogoValues &current_logo_values();
    void draw_logo(const LogoDesign &design, const LogoValues &values, float x,
                   float y, float size, int height);
    void draw_logo_element(float region_width, int width, int height);
    void export_logo();
    std::string logo_state_json() const;
    void read_logo_state(const std::string &text);
    // A theme.json or glass_card.frag error, held until the file is fixed.
    std::string theme_error, shader_error;
    std::uint64_t lookdev_started{};
    void start_theme();
    // The liquid-glass uniforms and the scene behind, for the UI program.
    void bind_ui_glass();
    void watch_theme();
    GLuint glass_vao{};
    GLuint ui_vbo{};
    GLuint font_atlas{};
    GLuint icon_atlas{};
    GLuint splash_texture{};
    int splash_width{};
    int splash_height{};
    std::uint32_t splash_until{};
    std::vector<ObjectFrame> object_frames{};
    std::vector<std::vector<int>> outliner_children{};
    std::vector<int> outliner_roots{};
    std::vector<char> expanded{};
    std::vector<int> visible;
    // Parallel to `visible`: what a row is, for it can be a second row of an
    // object or a row of its contents. See docs/OUTLINER_MODEL.md.
    std::vector<int> visible_depth, visible_holder, visible_slot;
    std::vector<std::uint8_t>
        visible_kind; // 0 object, 1 mesh data, 2 material
    int outliner_cursor_row = -1;
    std::set<int> contents_open;
    bool outliner_show_contents = true;
    int context_holder = -1;
    bool console_link = false;
    std::vector<dcc::OutlinerInstance> object_instances;
    // A left press in the view: released where it began, it is a click.
    bool pick_pending = false;
    float pick_x = 0.F, pick_y = 0.F;
    void pick_in_view(int mx, int my, std::uint32_t mods);
    // Display modes, and the second outliner. Pane 0 is the docked one, which
    // draws its View Layer tree itself; everything else is rows of controls.
    enum class OutlinerMode : std::uint8_t {
        view_layer,
        scenes,
        blender_file,
        data_api,
        orphans
    };
    // What a pane lists, kept until `outliner_revision` moves on.
    struct PaneRow {
        std::string label, detail, key, property;
        int depth = 0;
        bool folder = false, is_open = false, tree = false, purge = false;
        int object = -1, material = -1;
    };
    struct OutlinerPane {
        std::vector<PaneRow> rows;
        std::uint64_t built_at = 0;
        std::size_t orphan_count = 0;
        OutlinerMode mode = OutlinerMode::view_layer;
        int scroll = 0;
        std::set<std::string> open;
        std::set<int> folded;
        dcc::OutlinerViewOptions filter{};
    };
    std::array<OutlinerPane, 2> outliner_panes{};
    bool second_outliner = false;
    std::uint64_t outliner_revision = 1;
    std::int64_t pane_rebuilds = 0;
    void rebuild_pane_rows(OutlinerPane &pane);
    // A row of the second Outliner pressed, for a drag or a double click.
    struct PaneDrag {
        int object = -1;
        float y = 0.F;
        bool moved = false;
        int last_click = -1;
        std::uint64_t last_click_at = 0;
    } pane_drag;
    std::vector<std::pair<int, std::array<float, 4>>> pane_row_boxes;
    void press_pane_row(int object);
    bool pane_drag_event(const SDL_Event &event, float x, float y);
    bool outliner_filters_pinned = false;
    std::vector<dcc::OutlinerPurged> purge_undo, purge_redo;
    [[nodiscard]] bool outliner_tree_mode() const {
        return outliner_panes[0].mode == OutlinerMode::view_layer;
    }
    [[nodiscard]] float second_outliner_x(float width) const {
        return right_handed ? width - 2.F * outliner_width : outliner_width;
    }
    [[nodiscard]] std::set<int> textures_in_graphs() const;
    void purge_orphans();
    void step_purge(bool redo);
    void save_outliner_pin() const;
    void load_outliner_pin();
    void select_from_pane(int object);
    [[nodiscard]] std::string outliner_row_label(int row) const;
    void add_collection_instance(int collection);
    void unlink_from_collection(int object, int collection);
    std::vector<ObjectMemory> object_memory{};
    // The M panel's breakdown (viewport_memory.cpp), taken again about once
    // a second while it shows, with the object column above it.
    MemoryReport memory_report{};
    void refresh_memory_report();
    void add_ram_lines(MemoryReport &report);
    void add_vram_lines(MemoryReport &report,
                        std::vector<std::uint64_t> &texture_vram);
    [[nodiscard]] float memory_card_height() const;
    void draw_memory_card(std::vector<UiVertex> &ui, float y, float width);
    // Per-object edit transforms. Geometry is baked in world space, so each
    // object's transform pivots on its own bounding-box centre and composes
    // down the parent chain.
    std::vector<dcc::Transform> object_xform{};
    std::vector<Mat4> object_model{};
    bool models_dirty = true;
    // Object identity -- name, transform, existence -- is owned by the
    // transactional core; the geometry above stays the only copy of the mesh.
    // See include/dcc/scene_bridge.hpp for the no-duplicate-geometry rationale
    // and for the two-writer hazard this follower does not solve.
    dcc::SceneBridge bridge;
    // The graph publishes the transactional identity/transform snapshot used
    // to derive display transforms. Geometry remains owned by PreviewScene/GPU
    // buffers; publishing never mirrors that large payload into Scene.
    dcc::EvaluationGraph evaluation;
    std::uint64_t evaluation_revision{};
    std::uint64_t evaluation_render_hash{};
    std::uint64_t preview_dependency_hash{};
    std::uint64_t hashed_geometry_revision{};
    // The vertices and indices part of preview_dependency_hash, as last
    // hashed. Hashing them is most of the cost in a big scene, so an edit
    // known to leave them alone reuses it.
    std::uint64_t preview_geometry_hash{};
    void rehash_preview(bool geometry_unchanged = false);
    std::shared_ptr<const RenderEvaluation> render_evaluation{};
    // An object deleted through the journal keeps its display slot (draw
    // ranges and parent indices are baked) but stops being drawn.
    std::vector<char> object_deleted{};
    std::string journal_note;
    std::uint32_t journal_note_until = 0;
    std::vector<int> draw_owner{};
    float lo[3]{1e30F, 1e30F, 1e30F};
    float hi[3]{-1e30F, -1e30F, -1e30F};

    std::vector<GLuint> textures;
    std::uint64_t texture_dependency_hash{};
    // Per entry of `textures`: the content hash of what was uploaded there
    // (dcc::preview_texture_hash), so refresh_preview_textures sends only
    // the textures that changed. 0, or missing, uploads again.
    std::vector<std::uint64_t> texture_hashes;

    // Per-draw channel textures. A draw with no authored map still gets a real
    // texture in every slot, so the mesh shader has one code path and a paint
    // session can swap its own target in without the shader knowing.
    ConstantTextures constants;
    std::vector<ChannelSet> draw_channels{};

    int light_count{};
    std::array<float, 24> light_color{};
    std::array<float, 24> light_position{};
    std::array<float, 24> light_direction{};
    std::array<float, 32> light_params{};

    bool running = true;
    bool show_grid = true;
    // Set by Ctrl+O or a drop; consumed by the entry point, which re-enters
    // run_viewport with it.
    std::filesystem::path pending_open_path;
    bool outliner_open = true;
    bool searching = false;
    // In-place rename in the outliner. The name is the only key the preview
    // format has for rebinding an object to its transactional identity, so a
    // rename is a real edit and goes through the core rather than being typed
    // into the display copy.
    bool renaming = false;
    int rename_object = -1;
    int rename_material = -1; // a material is renamed instead, from its panel
    std::string rename_entry;
    // The whole name is selected: a key replaces or clears it. A triple click
    // does this, the third click landing soon after the double that began it.
    bool rename_all_selected = false;
    std::uint64_t rename_click_at = 0;
    // A row dragged in the outliner: where it would land, as `parent` and the
    // child it would go before, and how that is drawn (a line above
    // `line_row`, or `into_row` lit). `narrow`: the press landed on a row of
    // a larger selection, which a release without a drag narrows to it.
    struct OutlinerDrag {
        bool pressed = false, moved = false, narrow = false, valid = false;
        int object = -1, parent = -1, before = -1;
        int line_row = -1, line_depth = 0, into_row = -1;
        bool into_scene = false;
        float press_x = 0.F, press_y = 0.F, x = 0.F, y = 0.F;
    } outliner_drag;
    int outliner_click_object = -1;
    std::uint64_t outliner_click_at = 0;
    // The tree as it was before a drop; a drop is not a journal transaction.
    // Visibility too: the Outliner's toggles undo with its moves.
    struct OutlinerPlace {
        std::int32_t parent{-1}, order{};
        bool hide_viewport{}, hide_render{};
        bool exclude{}, hide_select{}, holdout{}, indirect_only{};
        bool shadow_catcher{};
        bool flat_shading{};
        std::uint8_t color_tag{};
        std::vector<std::int32_t> collections{};
        std::uint32_t ray_visibility{dcc::kRayAll};
        bool operator==(const OutlinerPlace &) const = default;
    };
    // Records `before` as one undo step if the tree differs from it.
    bool outliner_commit(std::vector<OutlinerPlace> before);
    // Shade Flat or Shade Smooth on the cursor's object and every selected
    // mesh, as one undo step.
    void set_flat_shading(bool on);
    // Moves `carried` under `parent`, ahead of `before`, each staying where it
    // is on screen. One undo step.
    bool outliner_move(const std::vector<int> &carried, int parent,
                       int before);
    // The steps between these are one Ctrl+Z.
    void begin_undo_group();
    void end_undo_group();
    int undo_group_depth = 0;
    // New objects and collections go here, while it is alive; -1 is the root.
    int active_collection = -1;
    [[nodiscard]] int active_collection_index() const;
    void set_active_collection_from(int object);
    // A copy of objects and what they hold, independent of the scene.
    struct OutlinerClipNode {
        dcc::PreviewObject object;
        int parent = -1; // in the clip; -1 for a root of it
        int source_parent = -1;
        dcc::Transform xform{};
        Mat4 parent_model{};
        dcc::PreviewScene part;
        std::optional<dcc::PreviewLight> light;
        std::optional<dcc::PreviewCamera> camera;
    };
    std::vector<OutlinerClipNode> outliner_clipboard;
    [[nodiscard]] std::vector<OutlinerClipNode> outliner_clip_selection();
    // `beside`: each root goes where its source sat, otherwise into the active
    // collection.
    bool outliner_paste(const std::vector<OutlinerClipNode> &clip,
                        bool beside);
    void duplicate_selection();
    void copy_selection();
    void paste_clipboard();
    // The toggle columns at a row's end, left to right, each one on or off.
    enum class OutlinerColumn : std::uint8_t {
        exclude,
        select,
        eye,
        camera,
        holdout,
        indirect,
        count
    };
    std::array<bool, 6> outliner_shown_columns{false, false, true,
                                               true,  false, false};
    dcc::OutlinerViewOptions outliner_filter{};
    [[nodiscard]] std::vector<OutlinerColumn> outliner_columns() const;
    [[nodiscard]] float outliner_columns_left() const;
    [[nodiscard]] static bool &outliner_column_flag(dcc::PreviewObject &node,
                                                    OutlinerColumn column);
    void outliner_column_click(int clicked, OutlinerColumn column,
                               std::uint32_t mods);
    void set_color_tag(std::uint8_t tag);
    std::vector<int> outliner_depth;
    bool outliner_key(SDL_Keycode key, bool ctrl, bool shift, bool alt);
    void select_hierarchy();
    void hide_selection(bool others);
    void reveal_all();
    // A box dragged across the rows selects them.
    struct OutlinerBox {
        bool pending = false, active = false, extend = false;
        float x0 = 0.F, y0 = 0.F, x = 0.F, y = 0.F;
        std::set<int> base;
    } outliner_box;
    void update_outliner_box();
    std::vector<std::vector<OutlinerPlace>> outliner_undo, outliner_redo;
    [[nodiscard]] std::vector<OutlinerPlace> outliner_places() const;
    [[nodiscard]] std::vector<int> outliner_drag_objects();
    void aim_outliner_drag(float x, float y);
    void drop_outliner_drag();
    bool outliner_drag_event(const SDL_Event &event);
    void step_outliner_history(bool redo);
    void outliner_tree_changed();
    bool show_help = false;
    dcc::CommandPalette command_palette;
    // Visible workspace controls, rebuilt from the same actions and settings
    // used by the keyboard and agent. Coordinates are logical UI pixels.
    struct WorkspaceControl {
        std::array<float, 4> box{};
        std::string label, hint, shortcut;
        bool enabled = true, active = false;
        bool popup = false, flat = false, icon_only = false;
        // A line of text, not a control: its colour is icon_tint.
        bool note = false;
        // With `note`: a section title (ui_section_title), numbered when
        // `section_step` > 0, instead of a line in icon_tint.
        bool heading = false;
        int section_step = 0;
        // Drawn as an on/off switch showing `active`.
        bool toggle = false;
        // With `toggle`: the switch alone, centred, no label drawn (the label
        // still names it for hints and the agent).
        bool switch_only = false;
        // An action button (New Layer, Move Up, All): a frosted lozenge with
        // its label centred, where a list row or menu item is flat.
        bool pill = false;
        // Drawn in place of `label` when set; the label still names the
        // control for hints and the agent ("Add Roughness" shown as "R").
        std::string display;
        // Opens a menu: a chevron at its right end.
        bool dropdown = false;
        // A menu row that leaves the menu open, for a popover of switches.
        bool stays_open = false;
        // A colour shown ahead of the label.
        bool has_swatch = false;
        // A chevron at the right, without being the mode selector.
        bool menu_chevron = false;
        Rgb swatch{};
        // A brush material's sphere: its cell in brush_preview_atlas, or -1.
        int material_preview = -1;
        // The brush image's own picture: 1 the alpha, 2 the stencil, drawn
        // as the brush reads it and filling `thumb_rows` panel rows (the
        // rows after it are left empty for it).
        int brush_thumb = 0;
        int thumb_rows = 1;
        // Previous or next: a chevron alone, pointing left (-1) or right (1).
        int arrow = 0;
        // A section title: a chevron at its left, 1 folded and 2 open.
        int fold = 0;
        // In a menu, the one in force now; `active` there is the keyboard's.
        bool current = false;
        IconRect icon{};
        // Black is the text's own colour; full-colour icons take white.
        Rgb icon_tint{};
        float icon_size = 20.F;
        std::function<void()> press;
        std::function<void(float)> set;
        std::function<void(bool)> finish;
        float value{}, step{}, minimum{}, maximum{};
        // An angle in degrees: Ctrl snaps it to tens, as Blender does.
        bool degrees = false;
        bool typing_only = false;
    };
    std::vector<WorkspaceControl> workspace_controls;
    // The Bake tab (Properties, tab 6): bake maps from a high-poly onto the
    // selected low-poly's UVs, normal by default, on a worker thread with a
    // progress bar and Cancel, then onto the low-poly's material and/or into
    // PNGs beside the project. viewport_bake.cpp.
    struct BakePanel {
        // -2 picks the source automatically, -1 bakes the target from
        // itself, otherwise an object index.
        int source = -2;
        std::vector<std::string> maps{"normal"};
        int size_choice = 2; // kBakeSizes
        float cage_percent = 2.F;
        bool directx = false;
        bool apply_to_material = true;
        bool save_files = true;
        bool more_maps = false;
        // The running bake, its inputs owned by the worker.
        std::future<std::map<std::string, dcc::GraphImage>> result;
        std::shared_ptr<std::atomic<bool>> cancel;
        std::shared_ptr<std::atomic<std::uint64_t>> progress;
        std::uint64_t total = 0;
        std::uint64_t started = 0;
        int target = -1, used_source = -1;
        std::uint32_t size = 0;
        float used_cage = 0.F;
        // What the last bake did, shown under the button.
        std::vector<std::string> report;
        double miss_fraction = 0.0;
        bool error = false;
        // The material slots the last bake replaced, to put them back.
        struct Replaced {
            std::size_t draw{};
            std::array<std::int32_t, dcc::kPreviewChannelCount> textures{};
        };
        std::vector<Replaced> replaced;
        // The panel's facts about the meshes, which take a pass over every
        // vertex: worked out again only when the key below changes, not
        // every frame.
        struct Facts {
            std::array<std::uint64_t, 5> key{};
            bool valid = false;
            std::size_t triangles = 0;
            bool has_uvs = false;
            int auto_source = -1;
        } facts;
    } bake_panel;
    // Retopo mode: a new quad mesh traced over the selected high-poly, in
    // the high-poly's own space, written out as "<name>_retopo" on Done.
    // viewport_retopo.cpp.
    struct RetopoSession {
        bool on = false;
        int reference = -1, output = -1;
        std::shared_ptr<const dcc::retopo::Reference> ref;
        dcc::retopo::Mesh mesh;
        dcc::retopo::Mirror mirror{};
        enum class Tool : std::uint8_t { draw, tweak, relax, erase };
        Tool tool = Tool::draw;
        // Points clicked toward the next face: an existing vertex, or a
        // surface point not made into a vertex until the face is.
        struct Point {
            std::uint32_t vertex = dcc::retopo::npos;
            dcc::Vec3 at{};
        };
        std::vector<Point> pending;
        std::vector<dcc::retopo::Mesh> undo, redo;
        dcc::retopo::Mesh entered; // as it was on entering, for Cancel
        // Under the pointer.
        std::uint32_t hover_vertex = dcc::retopo::npos;
        std::array<std::uint32_t, 2> hover_edge{dcc::retopo::npos,
                                                dcc::retopo::npos};
        bool hover_hit = false;
        dcc::Vec3 hover_point{}, hover_normal{};
        int pointer_x = 0, pointer_y = 0;
        // A press in progress.
        bool pressed = false, moved = false, strip = false;
        std::uint32_t drag_vertex = dcc::retopo::npos;
        std::uint32_t drag_partner = dcc::retopo::npos;
        int press_x = 0, press_y = 0;
        float relax_radius_px = 70.F;
        float target_faces = 2000.F;
        bool follow_forms = true;
        bool changed = false;
        // Auto Retopo on its worker: the result, how far along, and the
        // flag that stops it.
        std::future<dcc::retopo::Mesh> job;
        std::shared_ptr<std::atomic<float>> job_progress;
        std::shared_ptr<std::atomic<bool>> job_cancel;
        std::uint64_t job_started = 0;
        // Which vertices the eye can see past the high-poly, and for which
        // view and positions that was worked out.
        std::vector<char> visible;
        std::uint64_t visible_key = 0;
    } retopo;
    // File > Export OBJ: the selected meshes (all of them, with nothing
    // selected) in world space, quads kept where the draws mark them.
    void export_scene_obj();
    void enter_retopo();
    // `keep` writes the mesh out as the retopo object; otherwise the edits
    // since entering are dropped.
    void leave_retopo(bool keep);
    bool retopo_key(SDL_Keycode key, bool ctrl, bool shift, bool alt);
    void retopo_press(int mx, int my, bool shift, bool ctrl);
    void retopo_motion(int mx, int my, bool shift);
    void retopo_release(int mx, int my);
    void retopo_auto();
    void retopo_poll();
    void retopo_cancel_job();
    void retopo_push_undo();
    void retopo_step_history(bool redo);
    void retopo_shelf(std::vector<WorkspaceControl> &tools);
    void append_retopo_overlay(std::vector<OverlayVertex> &tris,
                               const Mat4 &model, dcc::Vec3 eye);
    void draw_retopo_hint(std::vector<UiVertex> &ui, int width, int height);
    [[nodiscard]] std::string retopo_json();
    static constexpr std::array<std::uint32_t, 4> kBakeSizes{512, 1024, 2048,
                                                             4096};
    // The Paint tab (Properties, tab 7, while painting): the layer stack,
    // then the brush and what it paints. It stands in for the Tool tab,
    // which Paint does not list.
    // viewport_layers.cpp.
    void workspace_layers(std::vector<UiVertex> &ui, float x, float y,
                          float bottom);
    // The paint shelf: tools, materials, masks, brush tip, symmetry and
    // output as buttons, each the action its shortcut runs.
    void paint_shelf(std::vector<WorkspaceControl> &tools);
    void set_layer_visible(std::size_t index, bool shown);
    void set_layer_opacity(float opacity);
    enum class PaintRow : std::uint8_t {
        channels_title, // "Paint channels" with All / None
        channel,        // one channel: its value and its arm switch
        unarmed,        // the warning with nothing armed
        recent,         // the recent colours of the edited channel
        emission_strength
    };
    void draw_paint_row(std::vector<UiVertex> &ui, PaintRow kind,
                        std::size_t channel, float x, float y);
    // Adds a channel to the selected layer, empty, and arms it on the brush:
    // what Impasto's "add channel" does. One undo step.
    void add_layer_channel(std::size_t channel);
    // The selected layer's contribution to one channel: on/off, and how
    // much (0..1). Each an undoable layer edit; a drag is one step.
    void set_layer_channel_on(std::size_t channel, bool on);
    void set_layer_influence(std::size_t channel, float influence);
    std::size_t layer_list_scroll = 0;
    [[nodiscard]] bool bake_tab_available();
    void open_bake_tab();
    [[nodiscard]] int bake_auto_source(int low_object);
    [[nodiscard]] int bake_resolved_source(int low_object);
    const BakePanel::Facts &bake_facts(int low_object);
    void workspace_bake(std::vector<UiVertex> &ui, float x, float y,
                        float bottom);
    void start_bake();
    void poll_bake();
    void finish_bake(std::map<std::string, dcc::GraphImage> maps);
    void revert_bake_material();
    void set_draw_textures(
        std::size_t draw,
        const std::function<void(
            std::array<std::int32_t, dcc::kPreviewChannelCount> &)> &change);
    // The Data tab (Properties, tab 5): the selected light's or camera's
    // settings, or the parameters of the primitive just added, as Blender's
    // Object Data tab. They used to be floating panels over the viewport;
    // those now show only when Properties itself is not on screen.
    [[nodiscard]] bool data_tab_available();
    void workspace_data(std::vector<UiVertex> &ui, float x, float y,
                        float bottom);
    // Whether Properties was drawn this frame, and for which cursor the tab
    // was last chosen, so a newly selected light opens on its settings.
    bool properties_on_screen = false;
    int properties_tab_object = -2;
    // Per-property HSV memory also survives rebuilding the visible controls.
    mutable std::map<std::string, dcc::HsvEditor> color_editors;
    std::optional<WorkspaceControl> workspace_edit;
    std::string workspace_entry;
    // The press on a number field, from its click until it is released; the
    // value it began with, restored by Esc.
    std::optional<dcc::NumberDrag> workspace_drag;
    float workspace_start{};
    bool workspace_typing = false;
    // The typed text is all selected: a key replaces it, Backspace clears it.
    bool workspace_entry_all = false;
    bool workspace_tools = true, workspace_properties = true;
    bool workspace_details = false;
    float workspace_shelf_width = 240.F;
    struct PanelResize {
        int panel = 0; // 1/3: outliner panes, 2: tool shelf
        float start_x{}, original{}, direction{};
    } panel_resize;
    [[nodiscard]] std::array<float, 4> panel_resize_box(int panel);
    bool panel_resize_event(const SDL_Event &event);
    void draw_panel_resize_handles(std::vector<UiVertex> &ui);
    void load_panel_widths();
    void save_panel_widths() const;
    // The UV panel's floating position and square size, kept with the panel
    // widths so a moved or resized atlas comes back where it was left.
    void load_atlas_layout();
    void save_atlas_layout() const;
    int workspace_menu = -1, workspace_tab = 0;
    int workspace_tool_scroll = 0, workspace_property_scroll = 0;
    int workspace_menu_row = 0, workspace_menu_scroll = 0;
    std::array<float, 2> workspace_popup{}, workspace_pointer{};
    bool workspace_right_pending = false, workspace_right_moved = false;
    std::array<float, 2> workspace_right_origin{};
    std::string workspace_hover;
    std::uint64_t workspace_hover_since{};
    void draw_workspace(std::vector<UiVertex> &ui, int width, int height);
    void workspace_header(std::vector<UiVertex> &ui, float width);
    void workspace_shelf(std::vector<UiVertex> &ui, int width, int height);
    void workspace_tool_rows(std::vector<WorkspaceControl> &tools);
    std::vector<WorkspaceControl> workspace_menu_filter();
    std::vector<WorkspaceControl> workspace_menu_instance();
    std::vector<WorkspaceControl> workspace_menu_pane_filter();
    std::vector<WorkspaceControl>
    workspace_menu_outliner_mode(std::size_t pane);
    void workspace_outliner_pane(std::vector<UiVertex> &ui, std::size_t pane,
                                 float x, float bottom);
    void workspace_outliners(std::vector<UiVertex> &ui, int width, int height);
    std::vector<WorkspaceControl> workspace_menu_color_tag();
    // Voxel size, what it would make, and the button; nothing where a remesh
    // cannot run. The area is kept until the geometry changes.
    void workspace_remesh_rows(std::vector<WorkspaceControl> &rows);
    [[nodiscard]] double remesh_area();
    // How the voxel size suits what would be remeshed, of `extent`.
    [[nodiscard]] dcc::RemeshEstimate remesh_estimate(dcc::Vec3 extent);
    [[nodiscard]] dcc::RemeshAdvice remesh_advice_for(dcc::Vec3 extent);
    [[nodiscard]] std::size_t remesh_triangles();
    double remesh_area_value = 0.0;
    std::uint64_t remesh_area_revision = 0;
    int remesh_area_object = -2;
    void workspace_tool_tab(std::vector<UiVertex> &ui, float x, float bottom);
    // The left shelf is UV Edit's; Sculpt and Paint use the Tool tab.
    [[nodiscard]] bool workspace_shelf_shown() const {
        return workspace_tools && !sculpt_on &&
               (edit_mode || retopo.on || paint.painting());
    }
    dcc::CommandPaletteMode workspace_last_mode{};
    void workspace_inspector(std::vector<UiVertex> &ui, int width, int height);
    void workspace_dropdown(std::vector<UiVertex> &ui, int width, int height);
    void workspace_button(std::vector<UiVertex> &ui, WorkspaceControl item);
    void workspace_number(std::vector<UiVertex> &ui, WorkspaceControl item);
    void workspace_property(std::vector<UiVertex> &ui, const std::string &name,
                            std::array<float, 4> box,
                            const std::string &label = {});
    // The Tool tab's folding sections; both start folded.
    bool workspace_symmetry_open = false, workspace_auto_mask_open = false;
    void workspace_object(std::vector<UiVertex> &ui, float x, float y,
                          float bottom);
    void workspace_material(std::vector<UiVertex> &ui, float x, float y);
    // The Material tab (viewport_workspace.cpp): which of the selected
    // object's material slots it shows, and the draw that slot is.
    int workspace_slot = 0;
    [[nodiscard]] int material_slot_draw() const;
    // Applies `change` to the slot's material, reaching every draw that
    // shows it; a draw without one takes the change on its own values.
    void
    edit_material(std::size_t draw,
                  const std::function<void(dcc::PreviewMaterial &)> &change);
    // A material's values changed: the renderers take them up.
    void material_changed();
    void material_rows(std::vector<std::function<void(float)>> &rows,
                       std::vector<bool> &headings, float x,
                       std::vector<UiVertex> &ui);
    [[nodiscard]] std::string workspace_json();
    bool workspace_event(const SDL_Event &event);
    bool workspace_keyboard(const SDL_Event &event);
    bool workspace_adjust_event(const SDL_Event &event);
    // Blender's keys over a number field the pointer rests on: Ctrl+C and
    // Ctrl+V copy and paste its value, Minus negates it.
    bool workspace_number_key(const SDL_Event &event);
    // The enabled number field under the pointer, outside any open menu.
    [[nodiscard]] const WorkspaceControl *workspace_number_at(float x,
                                                              float y) const;
    // Typing into the field being edited, its value selected.
    void workspace_begin_typing();
    // One change to a field outside a drag, as one undo step.
    void workspace_apply(const WorkspaceControl &c, float value);
    bool workspace_context_event(const SDL_Event &event);
    bool workspace_palette_mouse(const SDL_Event &event);
    std::vector<WorkspaceControl> workspace_menu_main();
    std::vector<WorkspaceControl> workspace_menu_view();
    std::vector<WorkspaceControl> workspace_menu_mode();
    std::vector<WorkspaceControl> workspace_menu_choices();
    void workspace_tooltip(std::vector<UiVertex> &ui, int width, int height);

    void workspace_key(SDL_Keycode key, SDL_Keymod mods = KMOD_NONE);
    void workspace_end_edit(bool accept);
    int cursor = 0;
    int scroll = 0;
    int search_origin = 0;
    std::set<int> selected_objects{0};
    std::string query;
    bool show_memory = false;
    bool show_bounds = false;
    // Sculpt: draw each active mirror plane (Symmetry > Show Mirror Plane),
    // so an object whose origin is not at its middle shows where its
    // mirrored dabs will land. The plane's size follows the sculpted
    // object's bounds, measured once per object and geometry revision.
    bool show_symmetry_plane = true;
    int symmetry_extent_object = -1;
    std::uint64_t symmetry_extent_revision = 0;
    float symmetry_extent = 1.F;
    dcc::Vec3 symmetry_bounds_centre{};
    // UV island visualisation. One derivation feeds both views, and nothing is
    // derived at all while both are off -- an unwrap of a dense mesh is not a
    // cost to pay for a feature nobody switched on.
    bool show_uv_islands = false;
    bool show_uv_layout = false;
    // The texel-density checker on the model. It reads the UVs the mesh
    // already carries, so unlike the two above it derives nothing and costs
    // nothing to leave on.
    bool show_texel_checker = false;
    bool edit_mode = false;
    // Component selection on the outliner's mesh. F3 toggles it.
    bool mesh_edit = false;
    int mesh_edit_object = -1;
    dcc::EditableMesh mesh_edit_data;
    std::vector<dcc::PreviewDraw> mesh_edit_draws;
    bool plane_cut = false;
    bool plane_cut_ready = false;
    bool plane_cut_cap = true;
    int plane_cut_axis = -1;
    int plane_cut_end_x = 0, plane_cut_end_y = 0;
    dcc::Vec3 plane_cut_point{}, plane_cut_normal{};
    dcc::MeshSelection mesh_selection;
    float mesh_select_radius = 0.08F;
    bool mesh_select_down = false;
    bool mesh_select_moved = false;
    bool mesh_select_add = false;
    bool mesh_select_subtract = false;
    int mesh_select_x = 0;
    int mesh_select_y = 0;
    // Adjust-last-operation, Blender's F9. The parameters live here rather
    // than on the object, so nothing is stored per object and the .andmesh
    // format is untouched; the price is that the panel edits only the most
    // recent add.
    bool adjust_open = false;
    int adjust_field = 0;
    int adjust_object = -1;
    dcc::PrimitiveKind adjust_kind = dcc::PrimitiveKind::cube;
    dcc::PrimitiveParams adjust_params{};
    // Where the adjusted object's geometry starts in the shared arrays. The
    // panel regenerates on every keypress, so without a mark to rewind to each
    // step would append another copy and strand the previous draw.
    struct GeometryMark {
        std::size_t vertices{}, indices{}, draws{};
        std::size_t count{1}; // draws written at the mark
    };
    GeometryMark adjust_mark{};
    bool adjust_mark_valid = false;
    static constexpr bool grow_open() { return false; }
    // Typed entry for one field. Nudging with , and . is right for finding a
    // value by eye; it is useless for setting one you already know, which is
    // what naming a radius or a segment count usually is.
    bool adjust_typing = false;
    std::string adjust_entry;
    // Light and camera settings. The panel follows the outliner selection
    // and shows the values, but takes no keys until F9 focuses it: claiming
    // j and k the moment the cursor reached a light trapped outliner
    // navigation on that row. Focus belongs to the object it was given on,
    // so moving the cursor anywhere drops it. Focused, F9 or Escape
    // dismisses the panel until the selection moves to another object.
    int fixture_dismissed = -2;
    int fixture_focused = -1;
    int fixture_field = 0;
    bool fixture_typing = false;
    std::string fixture_entry;
    // Bumped when a light or camera changes, so the render cache republishes
    // without hashing the whole mesh.
    std::uint64_t fixture_revision = 0;
    std::set<MarkedUvEdge> marked_uv_seams;
    // The UV overlay's heavy parts (viewport_render.cpp), kept while `key`,
    // everything they are drawn from, is unchanged.
    struct UvOverlayCache {
        std::string key;
        std::vector<UvOverlayVertex> faces, dots, edges;
        std::vector<std::array<float, 2>> uvs;
        std::unordered_set<MarkedUvEdge, MarkedUvEdgeHash> selected_edges;
        GLuint vao{}, faces_vbo{}, edges_vbo{}, dots_vbo{}, uvs_vbo{};
    } uv_overlay_cache;
    std::vector<dcc::PreviewSeam> displayed_seams;
    bool displayed_seams_dirty = true;
    bool uv_path_active = false;
    bool uv_path_has_anchor = false;
    std::uint32_t uv_path_anchor = 0;
    std::vector<dcc::Vec3> uv_path_preview;
    std::vector<std::vector<dcc::Vec3>> uv_path_segments;
    // The welded edge graph the seam path walks, built with the layout and
    // kept for the life of it. Rebuilding it per query -- which is per mouse
    // motion -- is what made the tool feel like it was thinking rather than
    // tracking.
    dcc::UvPathGraph uv_path_graph;
    std::vector<std::uint32_t> uv_path_local;
    std::vector<std::uint32_t> uv_path_indices;
    bool uv_path_graph_ready = false;
    // The vertex under the pointer, and the one the path is anchored at. Both
    // are drawn as square handles, and the hover vertex is also the preview's
    // cache key: while it does not change there is no new path to find.
    // Object-space vertices put into world once per pick rather than three
    // times per triangle. On a 25k-triangle mesh the pick sweep ran ~77k
    // matrix transforms per mouse-motion event; this makes it 13k, and none at
    // all while neither the geometry nor the object's transform has moved.
    std::vector<dcc::Vec3> uv_path_world;
    std::uint64_t uv_path_world_revision =
        std::numeric_limits<std::uint64_t>::max();
    int uv_path_world_object = -1;
    Mat4 uv_path_world_model{};
    bool uv_path_hover_valid = false;
    std::uint32_t uv_path_hover_vertex = 0;
    dcc::Vec3 uv_path_hover_point{};
    dcc::Vec3 uv_path_anchor_point{};
    dcc::UvIslandLayout uv_layout;
    // Derived with the layout in one triangle pass. The atlas HUD reads this
    // cache, so a million-triangle mesh does not get measured every frame.
    std::vector<dcc::UvIslandMetrics> uv_island_metrics;
    // Seams come from the 3D derivation, not from the UV one. A mirrored
    // unwrap
    // -- which DamagedHelmet is, and which is ordinary practice for halving
    // texture cost -- lands each triangle on top of its twin, so the UV edge
    // between them counts two uses and stops looking like a border at all. On
    // that mesh the UV path can see 381 of 3512 cuts. Whether the surface
    // joins across an edge is a question about the surface, so it is asked
    // there.
    dcc::UvSeamMap uv_seams;
    // The object's vertices as the UV derivations want them, kept with the
    // layout: the atlas, picking and island edits all read it, and copying the
    // scene for each of those is what a dense mesh cannot afford.
    std::vector<dcc::SeamVertex> uv_vertices;
    int uv_layout_object = -1;
    std::uint64_t uv_layout_revision = 0;
    float uv_layout_coverage = 0.F;
    std::vector<std::uint8_t> uv_coverage_grid;
    bool uv_layout_ready = false;
    dcc::UvVisualization uv_visualization = dcc::UvVisualization::islands;
    float uv_density_target =
        0.F; // texels/source unit; zero uses mesh average
    // The Texel Density checker on the model: squares per UV unit, so at 32
    // each square spans 32 texels of a 1024 texture. Even squares across the
    // surface are even density.
    float uv_checker_squares = 32.F;
    [[nodiscard]] bool uv_checker_view() const {
        return uv_visualization == dcc::UvVisualization::density ||
               uv_visualization == dcc::UvVisualization::islands_density;
    }
    std::vector<dcc::UvTriangleMetrics> uv_triangle_metrics;
    double uv_average_density = 0;
    std::vector<dcc::UvIslandMetrics> uv_diagnostic_islands;
    double uv_min_density = 0, uv_max_density = 0, uv_max_stretch = 0;
    std::size_t uv_invalid_triangles = 0;
    bool uv_diagnostics_ready = false, uv_diagnostics_uploaded = false;
    std::uint64_t uv_diagnostics_transform = 0, uv_diagnostics_rebuilds = 0;
    void ensure_uv_diagnostics();
    void upload_atlas_diagnostics();
    void set_uv_visualization(dcc::UvVisualization mode);
    [[nodiscard]] std::uint32_t uv_texture_resolution() const;
    [[nodiscard]] double uv_density_reference() const;
    [[nodiscard]] Rgb uv_triangle_color(std::uint32_t island,
                                        std::size_t triangle) const;
    // --- UV editing ---------------------------------------------------------
    // The atlas panel is part of the UV mode and of nothing else. Entering the
    // mode opens it docked; I cycles it, and leaving the mode closes it.
    enum class AtlasView : std::uint8_t { off, docked, large };
    AtlasView atlas_view = AtlasView::off;
    // What the panel is looking at: the UV point under its centre, and how far
    // in.
    float atlas_zoom = 1.F;
    dcc::Vec3 atlas_centre{0.5F, 0.5F, 0.F};
    // Where it was drawn last frame, so a click, a drag or a wheel can be
    // tested against it before the camera ever sees them.
    float atlas_x = 0.F, atlas_y = 0.F, atlas_side = 0.F;
    // The whole panel as drawn last frame (title, square and footer), for
    // moving it by its title bar and resizing it by its corner grip.
    float atlas_panel_x = 0.F, atlas_panel_y = 0.F, atlas_panel_w = 0.F,
          atlas_panel_h = 0.F;
    // Where the user put the docked panel and how big they made its square;
    // atlas_floating false and atlas_user_side 0 keep the docked default.
    // Double-clicking the title bar returns both to the default.
    bool atlas_floating = false;
    float atlas_float_x = 0.F, atlas_float_y = 0.F, atlas_user_side = 0.F;
    static constexpr float kAtlasGripPx = 16.F;
    [[nodiscard]] bool atlas_panel_hit(float px, float py) const {
        return atlas_view != AtlasView::off && atlas_panel_w > 0.F &&
               px >= atlas_panel_x && py >= atlas_panel_y &&
               px <= atlas_panel_x + atlas_panel_w &&
               py <= atlas_panel_y + atlas_panel_h;
    }
    [[nodiscard]] bool atlas_title_hit(float px, float py) const {
        return atlas_panel_hit(px, py) && atlas_side > 0.F && py < atlas_y;
    }
    [[nodiscard]] bool atlas_grip_hit(float px, float py) const {
        return atlas_panel_hit(px, py) &&
               px >= atlas_panel_x + atlas_panel_w - kAtlasGripPx &&
               py >= atlas_panel_y + atlas_panel_h - kAtlasGripPx;
    }
    // The pointer where a move or resize began, and the panel then.
    float atlas_drag_x = 0.F, atlas_drag_y = 0.F, atlas_drag_from_x = 0.F,
          atlas_drag_from_y = 0.F, atlas_drag_from_side = 0.F;
    // The packed triangles and island borders, uploaded when the layout
    // changes rather than pushed through the UI batch every frame.
    GLuint atlas_pipe{}, atlas_point_pipe{}, atlas_vao{}, atlas_vbo{},
        atlas_line_vao{}, atlas_line_vbo{};
    // The unit square and the selected island's handles: a few segments,
    // rebuilt per frame because they follow the selection rather than the
    // layout.
    GLuint atlas_gizmo_vbo{};
    // Every atlas line is drawn as instanced quads (uv_atlas_line_program);
    // this array reads segments from whichever buffer is being drawn.
    GLuint atlas_line_pipe{}, atlas_segment_vao{};
    GLsizei atlas_fill_vertices = 0, atlas_line_vertices = 0;
    bool atlas_geometry_ready = false;
    // The island under the last click, and the modal move/turn/scale over it.
    std::uint32_t selected_island = std::numeric_limits<std::uint32_t>::max();
    enum class UvXf : std::uint8_t { none, move, rotate, scale };
    UvXf uv_xf = UvXf::none;
    std::unordered_set<std::uint32_t> selected_uv_islands;
    int uv_xf_axis = -1;
    std::string uv_xf_numeric;
    float uv_xf_angle{}, uv_xf_pointer_angle{};
    [[nodiscard]] bool uv_island_selected(std::uint32_t island) const;
    [[nodiscard]] std::array<float, 2> uv_selection_centre() const;
    dcc::Vec3 uv_xf_centre{};
    float uv_xf_anchor_u = 0.F, uv_xf_anchor_v = 0.F;
    // One island edit, for undo: the scene vertices it moved and the UVs they
    // had.
    struct UvEdit {
        std::vector<std::uint32_t> vertices;
        std::vector<std::array<float, 2>> uvs;
        std::vector<std::size_t> slots;
        std::vector<std::uint32_t> indices;
        std::vector<dcc::PreviewSeam> seams_added, seams_removed;
    };
    UvEdit uv_xf_before;
    bool uv_handle_drag = false;
    std::vector<dcc::UvIslandMetrics> uv_xf_metrics_before;
    std::vector<UvEdit> uv_undo, uv_redo;
    // Object-space voxel size the cost band is quoted against. Blender's
    // default 0.1 m is the value Calipers exists to warn about, so it is the
    // honest start.
    float remesh_voxel = 0.1F;
    bool show_remesh_guide = false;
    bool show_voxel_size = false;
    float remesh_armed_voxel = 0.F;
    std::uint64_t remesh_armed_revision = 0;
    // -2 disarmed, -1 the surface session, otherwise a preview object index.
    int remesh_armed_object = -2;
    // Object-mode remesh repoints a draw. Geometry is not in the transactional
    // scene, so these swaps share an order log with scene commits. Entering
    // sculpt drops them: the session has already copied the draw.
    // `split` is one user action: the source draw binding and the journal
    // record that created the new object. Undoing only one of those hides the
    // piece that was split off and leaves it out of the original mesh.
    // collection_delete: a scene commit and the outliner places it changed, as
    // one step.
    enum class UndoKind : std::uint8_t {
        scene,
        geometry,
        uv,
        split,
        outliner,
        collection_delete,
        purge,
        group_begin,
        group_end
    };
    struct DrawBinding {
        int object{-1};
        std::uint32_t first_draw{};
        std::uint32_t draw_count{};
    };
    std::vector<UndoKind> undo_kinds;
    std::vector<UndoKind> redo_kinds;
    std::vector<DrawBinding> geometry_undo;
    std::vector<DrawBinding> geometry_redo;
    std::vector<DrawBinding> split_undo;
    std::vector<DrawBinding> split_redo;
    // Blender-style modal transform on the outliner's selected object.
    enum class Xf { none, grab, rotate, scale };
    enum class StencilXf { none, move, scale, rotate };
    Xf xf = Xf::none;
    StencilXf stencil_xf = StencilXf::none;
    int stencil_anchor_x = 0;
    int stencil_anchor_y = 0;
    float stencil_start_cx = 0.5F;
    float stencil_start_cy = 0.5F;
    float stencil_start_scale = 0.5F;
    float stencil_start_rot = 0.F;
    float stencil_start_height = 0.F;
    int xf_axis = -1; // -1 free, else 0/1/2 for X/Y/Z
    // Scale from a planar handle: the shown axis kept, -1 for none.
    int xf_plane = -1;
    // The constrained axis is the world's unless the key was pressed twice,
    // which takes the object's own (as in Blender: X, X again, X a third
    // time frees it).
    bool xf_local = false;
    // The active object, and its transform when the gesture began.
    int xf_object = -1;
    dcc::Transform xf_start{};
    // Everything the gesture moves: the selection and collection contents,
    // less objects that cannot be selected, and any carried by a moving
    // parent. Each keeps where it began, its centre and own shown axes in
    // world space then, and the map from world into its parent's space.
    struct XfTarget {
        int index{-1};
        dcc::Transform start{};
        dcc::Vec3 center{};
        std::array<dcc::Vec3, 3> frame{};
        Mat4 to_parent{};
    };
    std::vector<XfTarget> xf_targets;
    [[nodiscard]] bool xf_moving(int index) const;
    // Clickable handles on the selected object in Object mode: arrows move
    // along the world's axes, rings turn about them, the squares past the
    // arrows scale along the object's own, the dot in the middle moves
    // freely. A press starts that G, R or S on that axis and the release
    // keeps it, so Ctrl snapping and F landing work as with the keys.
    // Ctrl+Shift+G shows or hides them.
    bool show_xf_handles = true;
    struct XfHandle {
        Xf op{Xf::none};
        int axis{-1};
        // Planar scale: the shown axis left alone, the other two scaled.
        int plane{-1};
    };
    struct XfHandleLayout {
        dcc::Vec3 pivot{};
        float arm{};
        std::array<dcc::Vec3, 3> move_axes{};
        std::array<dcc::Vec3, 3> scale_axes{};
    };
    static constexpr float kXfHandleArmPx = 90.F;
    // Where the handles are, shared by drawing and picking so a handle is
    // grabbed exactly where it shows. Arcs and planar squares sit in the
    // quadrant facing the camera.
    struct XfHandleShapes {
        // Rotate: a quarter arc about each move axis.
        std::array<std::vector<dcc::Vec3>, 3> arcs{};
        // Planar scale: a square in the plane that leaves scale axis k.
        std::array<std::array<dcc::Vec3, 4>, 3> planes{};
        // Move: shaft start, cone base and tip along each move axis.
        std::array<dcc::Vec3, 3> shaft{}, cone_base{}, tip{};
        // Scale one axis: a cube past each arrow.
        std::array<dcc::Vec3, 3> cube{};
        float cone_radius{}, cube_half{}, centre_half{};
        // The free-move ring round the centre cube, in screen pixels.
        float ring_px{};
    };
    [[nodiscard]] XfHandleShapes
    xf_handle_shapes(const XfHandleLayout &layout);
    [[nodiscard]] bool xf_handles_visible();
    [[nodiscard]] std::optional<XfHandleLayout> xf_handle_layout();
    [[nodiscard]] XfHandle xf_handle_at(float px, float py);
    [[nodiscard]] XfHandle handle_at(const XfHandleLayout &layout, float px,
                                     float py);
    void draw_handles(const XfHandleLayout &layout, XfHandle hover,
                      std::vector<OverlayVertex> &out);
    void press_xf_handle(int mx, int my, int raw_x, int raw_y);
    void append_xf_handles(std::vector<OverlayVertex> &out);
    // The gesture began on a handle: its release keeps it, and Scale follows
    // the pointer's distance from the pivot as it was at the press.
    bool xf_by_handle = false;
    float xf_handle_press_px = 0.F;
    // The median point of everything moving, where it is now.
    [[nodiscard]] dcc::Vec3 xf_current_pivot();
    // Where a target's model was when the gesture began, in world space.
    [[nodiscard]] Mat4 xf_rest_model(const XfTarget &moving) const;
    int xf_anchor_x = 0;
    int xf_anchor_y = 0;
    std::string xf_numeric;
    // Rotate: the pointer's angle round the pivot on screen when last seen,
    // and the signed angle turned so far about xf_turn_axis (world).
    float xf_pointer_angle = 0.F;
    float xf_angle = 0.F;
    dcc::Vec3 xf_turn_axis{0.F, 1.F, 0.F};
    // The pivot in world space and the world directions of the object's own
    // shown (Z-up) X, Y and Z axes, both as they were when the gesture began.
    dcc::Vec3 xf_pivot{};
    std::array<dcc::Vec3, 3> xf_frame{
        {{1.F, 0.F, 0.F}, {0.F, 1.F, 0.F}, {0.F, 0.F, 1.F}}};
    // The world direction of the chosen axis, or the view axis when free.
    [[nodiscard]] dcc::Vec3 transform_axis();
    // An object's rotation as shown: Blender's Z-up XYZ Euler, in radians.
    // The last angles shown or typed are kept with the stored rotation they
    // stand for, so a value typed reads back as typed and a turn in progress
    // never flips through 180 degrees.
    [[nodiscard]] dcc::Vec3 shown_rotation(std::size_t index);
    // Metres in one scene unit: an import is framed into a unit volume, and
    // scene.unit_scale takes it back to the file's own units.
    [[nodiscard]] float metres_per_unit() const {
        return scene.unit_scale > 0.F ? scene.unit_scale : 1.F;
    }
    void set_shown_rotation(std::size_t index, dcc::Vec3 shown);
    struct ShownRotation {
        dcc::Vec3 stored, shown;
    };
    std::map<std::size_t, ShownRotation> shown_rotations;
    // Gizmo readouts placed while the scene draws, drawn with the panels.
    struct GizmoLabel {
        // The anchor, in window pixels, and the way the plate is pushed off
        // it (a unit vector).
        float x{}, y{}, dx{1.F}, dy{};
        std::string text, sub;
        Rgb tint{};
        float alpha{1.F};
        // Size, or 0 for the theme's readout size.
        float size{};
        bool degrees{};
        // A factor: a small times sign before it.
        bool times{};
    };
    std::vector<GizmoLabel> gizmo_labels;
    // The Move and Rotate gizmos as filled triangles (viewport_render.cpp).
    void append_transform_gizmo(std::vector<OverlayVertex> &out);
    void draw_gizmo_labels(std::vector<UiVertex> &ui);
    // atlas_pan is a drag inside the UV panel: it moves the atlas view and
    // never reaches the camera.
    // brush: right-drag in sculpt or paint, as 3D-Coat has it -- across
    // sizes the brush, up and down sets its strength, the cursor held where
    // the drag began so the ring being sized stays put.
    // atlas_move and atlas_resize drag the UV panel by its title bar and
    // its bottom-right grip.
    enum class Drag {
        none,
        orbit,
        pan,
        atlas_pan,
        brush,
        atlas_move,
        atlas_resize
    };
    Drag drag = Drag::none;
    struct BrushDrag {
        int x{}, y{}; // window pixels where it began
        float radius{}, strength{};
    } brush_drag;
    void begin_brush_drag(int x, int y);
    void brush_drag_motion(int x, int y);
    void brush_cursor(int &raw_x, int &raw_y) const;
    float yaw = .785398F;
    float pitch = .4F;
    float distance = 7.5F;
    float exposure = 0.12F;
    bool ortho = false;
    // Free view uses a fixed half-angle. Camera view replaces it with the
    // selected camera's lens, and Numpad 0 toggles between the two.
    float view_half = 0.45F;
    // Voxel Sculpt's Ctrl+L removes pieces smaller than this share of the
    // largest.
    float loose_piece_fraction = 0.02F;
    // The view's centre follows the part of the window the panels leave
    // clear: an off-axis shift, in normalised device units, that every
    // projection adds (kProject, pointer_ray, project_to_screen, the sculpt
    // stencil matrix, the sky, the traced image). `view_shift` is what is
    // drawn; it eases toward `view_shift_goal` when a panel opens or closes,
    // so what was centred stays centred. The scene camera and F12 renders
    // never shift.
    std::array<float, 2> view_shift{};
    std::array<float, 2> view_shift_goal{};
    std::uint64_t view_shift_tick = 0;
    bool view_shift_placed = false;
    // From the docked panels, at the end of the UI pass; logical pixels.
    void update_view_shift(int width, int height);
    [[nodiscard]] bool view_shift_moving() const {
        return std::abs(view_shift[0] - view_shift_goal[0]) > 1e-4F ||
               std::abs(view_shift[1] - view_shift_goal[1]) > 1e-4F;
    }
    float camera_ortho_half = 0.F;
    int camera_view_object = -1;
    bool camera_view_saved = false;
    float saved_yaw = .785398F;
    float saved_pitch = .4F;
    float saved_distance = 7.5F;
    dcc::Vec3 saved_target{};
    bool saved_ortho = false;
    bool console_open = false;
    int console_sel = 0;
    int console_page = 0;
    int console_kind = 0;
    std::string console_note;
    enum class Shade { wireframe, solid, material, render, path };
    static constexpr int kShadeCount = 5;
    Shade shade = Shade::solid;
    // Paint shows its maps: Solid (the startup shading) ignores them, so
    // every stroke looked as though it had not landed. Entering Paint in
    // Solid switches to Material Preview, and leaving puts Solid back --
    // unless the shading was changed by hand in between.
    bool paint_shade_switched = false;
    void sync_paint_shading();
    static constexpr const char *kShadeNames[] = {
        "Wireframe", "Solid", "Material", "Rendered", "Path Traced"};
    // Blender exports light intensity in watts, so the scene-light term needs
    // a small exposure; the environment is authored display-referred and
    // starts at one. Both move together on - and =.
    float env_exposure = 1.F;
    bool shadows_on = true;
    // Bumped whenever object matrices or scene geometry change, which is what
    // tells the cached shadow map it has to be re-rendered.
    std::uint64_t transform_revision = 1;
    // Bumped only when the vertex/index buffers are refilled. The border skirt
    // is derived from UVs, so it survives every transform but not a mesh
    // change.
    std::uint64_t geometry_revision = 1;
    dcc::ShadowCacheKey shadow_key{};
    GLuint shadow_fbo{};
    GLuint shadow_tex{};
    // GPU paint session. The targets bind into the same channel slots the mesh
    // shader samples, so a stroke is lit immediately with no CPU round-trip.
    PaintSession paint;
    // Painted work that is not on disk. The tile history is not a substitute:
    // it is empty after a stroke that overran its capture budget, it is empty
    // after Ctrl+L reloads and then repaints, and it stays non-empty after a
    // save. This flag tracks the one thing a discard prompt has to know.
    bool paint_unsaved = false;
    // Sculpt has no project format -- Ctrl+E writes an OBJ and that is the
    // only way out -- so the volume is unrecoverable once the session ends.
    bool sculpt_unsaved = false;
    // The confirmation those two flags raise, drawn by the viewport rather
    // than by the window system. Because it is drawn, it cannot block for an
    // answer, so the exit waits on it instead: `confirm_stage` counts the
    // questions already put (paint, then sculpt) and `confirm_path` carries
    // what the exit was for -- empty to quit, a file for the next run to open.
    // See src/viewport_confirm.cpp.
    bool confirm_open = false;
    bool confirm_is_sculpt = false;
    // The panel asking how Fewer-Islands Unwrap should start its charts,
    // rather than about unsaved work.
    bool confirm_unwrap = false;
    // ... and its answer starts Export for Engine rather than an unwrap.
    bool confirm_for_export = false;
    std::string confirm_reason;
    // Set when a save or export the panel offered came back failed.
    std::string confirm_note;
    std::filesystem::path confirm_path;
    int confirm_stage = 0;
    int confirm_focus = 2;
    int confirm_hover = -1;
    struct ConfirmLayout {
        float x{}, y{}, w{}, h{};
        float body_y{}, button_y{}, hint_y{}, note{};
        float button_x[3]{};
        float button_w[3]{};
        int lines{};
        // Export for Engine and Game-Ready Copy: the size rows, row 0 the
        // triangle budget and row 1 the texture size, each a label and its
        // chips. Empty otherwise.
        float size_y[2]{};
        float size_label_w{};
        std::vector<float> chip_x[2], chip_w[2];
        float chip_h{};
    };
    // The chip a point is over: {row, index}, or {-1, -1}.
    [[nodiscard]] std::pair<int, int> confirm_chip_at(float px, float py);
    std::size_t paint_channel = kChBase;
    // Paint symmetry over the painted object's X, Y and Z
    // (dcc::mirror_images).
    std::array<bool, 3> paint_mirror{};
    // The parameter the panel's Ctrl+[/] moves, an index into layer_params.
    std::size_t paint_param = 0;
    std::size_t paint_swatch = 2;
    // Every channel carries its own armed flag and its own stored value, so
    // one stroke writes as many of the six as the painter armed -- which is
    // what the seven-channel MRT dab pass could always do, and what a
    // channel's zero alpha has always gated. Base colour alone starts armed,
    // so the behaviour on opening a session is the one that was there before.
    std::array<bool, kChannelCount> channel_armed{};
    std::array<dcc::ColorHsv, kChannelCount> channel_hsv{};
    // The last colours painted with, newest first: [0] base colour, [1]
    // emissive. Kept in the project's "paint.recent_colors" block.
    std::array<std::vector<dcc::ColorHsv>, 2> recent_colors;
    static constexpr std::size_t kRecentColors = 8;
    // A stroke or fill is starting: its armed colours go to the front.
    void remember_colors();
    [[nodiscard]] std::vector<std::uint8_t> recent_colors_block() const;
    void load_recent_colors(const std::vector<std::uint8_t> &block);
    std::array<float, kChannelCount> channel_scalar{};
    // The picker: an HSV square and hue strip for the colour channels, a
    // single 0..1 track for the scalar ones, the eight presets under both, and
    // a typed field because this is a keyboard-first app.
    bool picker_open = false;
    enum class PickerDrag { none, square, hue, track, h, s, v };
    PickerDrag picker_drag = PickerDrag::none;
    bool picker_typing = false;
    std::string picker_entry;
    // What the typed entry sets: 0 the field (hex, or a 0-1 value), 1-3 the
    // hue (degrees), saturation or value (percent) row.
    int picker_entry_target = 0;
    PaintDepthKey last_depth_key{};
    float brush_radius = 48.F; // drawable pixels
    float brush_hardness = 0.5F;
    float brush_opacity = 1.F;
    float brush_spacing = dcc::kDabSpacingFactor;
#if FORMWRIGHT_HAS_PEN
    formwright_sdl::TabletState tablet{};
#endif
    float stroke_pressure = 1.F;
    std::string paint_note;
    std::uint32_t paint_note_until = 0;
    bool stroke_active = false;
    bool stroke_end_pending = false;
    float stroke_x = 0.F;
    float stroke_y = 0.F;
    float stroke_leftover = 0.F;
    std::vector<dcc::BrushDab> pending_dabs;
    // Paint timing readout. Painting is the one interaction whose per-frame
    // millisecond budget the hand can feel, so the cost is split the way the
    // work is: coverage (which tiles this batch of dabs can reach), undo (the
    // tile snapshots that make the stroke reversible) and submission (the dab
    // pass itself). F9 shows the last frame in the paint HUD; every stroke
    // also prints its totals, in the spirit of the reference implementation's
    // logs.
    struct PaintTiming {
        double coverage_ms{}, undo_ms{}, submit_ms{}, composite_ms{},
            total_ms{};
        // Synchronized timing (Shift+F9) only: the GPU work still queued when
        // a tile capture began, finished first so undo_ms is the transfer.
        double undo_wait_ms{};
        // Of undo_ms, the part spent closing the stroke's record.
        double undo_commit_ms{};
        std::uint64_t dabs{}, batches{}, flushes{}, tiles{};
        std::uint64_t cpu_coverage{}, gpu_coverage{};
        void add(const PaintTiming &other) {
            coverage_ms += other.coverage_ms;
            undo_ms += other.undo_ms;
            undo_wait_ms += other.undo_wait_ms;
            undo_commit_ms += other.undo_commit_ms;
            submit_ms += other.submit_ms;
            composite_ms += other.composite_ms;
            total_ms += other.total_ms;
            dabs += other.dabs;
            batches += other.batches;
            flushes += other.flushes;
            cpu_coverage += other.cpu_coverage;
            gpu_coverage += other.gpu_coverage;
            // The stroke's tile count is a running total already, not a
            // per-frame delta, so the latest value is the stroke's value.
            if (other.tiles != 0)
                tiles = other.tiles;
        }
    };
    PaintTiming paint_frame_time{};
    PaintTiming paint_stroke_time{};
    // The finished stroke, kept for the paint panel: stdout is the only other
    // place its numbers go, and the Windows GUI build has no console. Whether
    // any flush of it found texels to write is what tells a stroke that missed
    // the UVs from one that painted.
    PaintTiming paint_last_stroke{};
    bool paint_stroke_landed = false;
    bool paint_last_stroke_landed = false;
    std::uint64_t paint_strokes_finished = 0;
    // A flush only disturbs the strip its dabs landed in, so the composite is
    // rebuilt there rather than across the whole atlas. Anything else that
    // dirties the composite -- a new layer, an undo, a visibility toggle --
    // leaves this false and gets the full pass.
    dcc::ImageRegion paint_composite_rect{};
    bool paint_composite_partial = false;
    // How much of the atlas the last coverage pass turned out to cover. A
    // fragmented UV layout scatters one brush across the whole texture, and
    // then the pass buys nothing; a compact layout keeps it well under half.
    float paint_scissor_fraction = 0.F;
    bool show_paint_timing = false;
    dcc::PaintCoverageIndex paint_coverage_index;
    std::uint64_t paint_coverage_revision = ~std::uint64_t{0};
    int paint_coverage_object = -1;
    double paint_coverage_build_ms = 0;
    void prepare_paint_coverage();
    [[nodiscard]] dcc::PaintCoverageGeometry paint_coverage_geometry() const;
    [[nodiscard]] std::optional<dcc::TileMask>
    conservative_paint_tiles(dcc::DabBounds bounds, bool mirrored,
                             std::size_t max_tiles);
    using PaintClock = std::chrono::steady_clock;
    GLuint paint_depth_fbo{};
    GLuint paint_depth_tex{};
    GLuint paint_depth_rbo{};
    int paint_depth_w = 0;
    int paint_depth_h = 0;
    bool depth_ready = false;
    // Texel undo lives here, not in the scene journal: one stroke is one
    // record of the tiles it touched, in the layer it touched them on.
    dcc::TileHistory paint_history;
    GlPaintTileBackend paint_tiles{paint};
    int paint_resolution_choice =
        1; // index into kPaintResolutions: 1K / 2K / 4K
    std::filesystem::path paint_project_path{};
    // A session started with no file has no place of its own yet: its
    // project and recovery copy sit in %LOCALAPPDATA%\Formwright\untitled,
    // and the first save asks where it goes (save_painted).
    bool project_untitled = false;
    bool opened_from_backup = false;
    dcc::SculptStencil sculpt_stencil{};
    dcc::SculptScreenProjection sculpt_screen{};
    // Locating an object should not require staring at a strobe. The previous
    // flash toggled hard every 80ms -- 12.5Hz at 78% toward white, which is
    // both unpleasant on a large object and inside the band that provokes
    // photosensitive reactions. This is a slow sine pulse at a fraction of
    // that contrast, tinted toward the selection blue rather than blowing out.
    static constexpr std::uint32_t kFlashDurationMs = 2200;
    static constexpr float kFlashPeriodMs =
        733.F; // ~1.4Hz: three pulses per press
    static constexpr float kFlashPeak = 0.30F;
    std::uint32_t flash_until = 0;
    dcc::Vec3 target{};
    int last_x{};
    int last_y{};
    static constexpr float kRowH = 32.F;
    static constexpr float kWorkspaceHeaderH = 96.F;
    static constexpr float kWorkspacePanelTop = kWorkspaceHeaderH;
    // The panel's head, then the Scene Collection's row.
    static constexpr float kHeaderH = 68.F;
    static constexpr float kOutlinerColumn = 28.F;
    static constexpr float kTreePad = 14.F;
    static constexpr float kDepthStep = 18.F;
    static constexpr float kChevSlot = 22.F;
    static constexpr float kChevIconGap = 8.F;
    static constexpr float kTypeIcon = 20.F;
    static constexpr float kVisIcon = 20.F;
    static constexpr auto kTreeLine = rgb8(118, 120, 126);
    static constexpr float kFooterH = 44.F;
    static constexpr float kStatusH = static_cast<float>(kMonoLine + 10);
    static constexpr float kConsoleW = 400.F;
    float outliner_width = 360.F;
    bool seam_marks_dirty = false;
    // --- voxel sculpting
    // -------------------------------------------------------- A mode, not a
    // scene object. The session owns a bounded density field and hands back a
    // surface; the viewport keeps only the buffers that surface was uploaded
    // into. None of it goes through the transactional scene, which is why it
    // carries an undo stack of its own, exactly as painting does.
    std::unique_ptr<dcc::SculptSession> sculpt;
    bool sculpt_on = false;
    bool sculpt_stroke = false;
    bool sculpt_brush_menu = false;
    // A press off the mesh: the stroke starts when the drag reaches it.
    bool sculpt_press_pending = false;
    // `/`: only the mesh being sculpted, centred. A way of looking, not an
    // edit: nothing's hide flags change, so nothing of it can be saved.
    bool sculpt_isolate = false;
    dcc::Vec3 isolate_target{};
    float isolate_distance = 0.F;
    void toggle_sculpt_isolate();
    void end_sculpt_isolate();
    int sculpt_object = -1;
    Mat4 sculpt_source_model{};
    std::uint64_t sculpt_committed_revision = 0;
    // material_revision() + relief_revision() at that commit.
    std::uint64_t sculpt_committed_paint_revision = 0;
    std::uint64_t sculpt_scene_revision = ~std::uint64_t{0};
    float sculpt_voxel_size = dcc::kSculptVoxelSize;
    [[nodiscard]] float active_remesh_voxel() const {
        return sculpt_on ? sculpt_voxel_size : remesh_voxel;
    }
    void set_sculpt_remesh_voxel(float value);
    void apply_voxel_remesh();
    // Automatic density follows current bounds until explicitly overridden.
    // A different mesh starts at the responsive default again; -/= step it.
    int sculpt_resolution = dcc::kDefaultSculptResolution;
    bool sculpt_density_explicit = false;
    // Starting radius inside the session's own band; the keys below clamp to
    // the same two constants the session clamps to.
    dcc::SculptBrush sculpt_brush{dcc::SculptBrushMode::add, 0.2F,
                                  kVoxelBrushStrength[0], 0.35F};
    // The voxel brush's size as it carries between sessions: in voxels, so
    // it is the same size against any object. A world radius carried over
    // was a boulder on a small object, pinned at the largest brush and the
    // slowest tube. , and . set it; each new voxel session starts from it.
    float sculpt_brush_voxels = 10.F;
    void size_voxel_brush(float voxel_size);
    // Add or subtract, a switch rather than a held key: V, the panel pill, or
    // Ctrl pressed and released on its own flips it, and it stays until
    // flipped again.
    bool sculpt_invert = false;
    // Ctrl is down and nothing has used it yet; releasing it now is a tap.
    bool ctrl_tap_armed = false;
    void ctrl_tap(const SDL_Event &event);
    // Shift held while sculpting is Smooth, voxel and surface alike, as in
    // Blender; letting go brings back the brush (and voxel tool) it stood in
    // for. A stroke under way keeps its brush: the change waits for it.
    struct ShiftSmooth {
        bool on{};
        dcc::SculptBrushMode voxel{};
        dcc::SurfaceBrushMode surface{};
        std::uint8_t tool{};
    };
    ShiftSmooth shift_smooth;
    void sync_shift_smooth(bool shift_down);
    // The sculpt tool: the brushes, a shape stamp, or a tube drawn along the
    // stroke. A stamp is live while it is dragged -- the drag's length sizes
    // it, its direction turns it about the surface normal -- and commits on
    // release. How the stroke's path is arrived at. Freehand is the pointer
    // itself; the other two are given whole and then resampled into the same
    // stream of points a drag would have produced (dcc::stroke_path_samples),
    // so one writer serves all three. Stamps place one shape and ignore this.
    enum class SculptStroke : std::uint8_t { freehand, line, spline };
    SculptStroke sculpt_stroke_mode = SculptStroke::freehand;
    static constexpr const char *kSculptStrokeNames[]{"freehand", "line",
                                                      "spline"};
    // The controls a line or spline has collected so far, on the stroke plane.
    // A line holds two; a spline holds a click each.
    std::vector<dcc::Vec3> stroke_controls;
    // Where the pointer is now, shown as the path's live end while it is being
    // placed but not yet one of the controls.
    std::optional<dcc::Vec3> stroke_preview;
    bool stroke_path_open = false;
    // Appended, never reordered: recordings and the agent name them.
    enum class SculptTool : std::uint8_t { brush, stamp, tube, paint, grab };
    static constexpr int kSculptToolCount = 5;
    SculptTool sculpt_tool = SculptTool::brush;
    static constexpr const char *kSculptToolNames[]{"brush", "stamp", "tube",
                                                    "paint", "grab"};
    // Voxel grab: where the pointer last asked the held clay to go, on the
    // plane the grab took hold in (tube_anchor, tube_plane); laid once a
    // frame by advance_grab, as the tube is by advance_tube.
    dcc::Vec3 grab_target{};
    bool grab_pending = false;
    // Ctrl at the press: the drag's length presses the clay away from the
    // camera instead of pulling it across the screen.
    bool grab_push = false;
    void advance_grab();
    // The dedicated Paint tool defaults to the surface's interpolation band.
    // Turning Surface only off soaks paint `voxel_paint_depth` brush radii
    // into the clay. `voxel_paint_clay` controls material on added clay;
    // sculpt brushes do not use the surface-only paint path.
    float voxel_paint_depth = 1.F;
    bool voxel_paint_surface = true;
    bool voxel_paint_clay = false;
    // Surface detail a voxel stroke lays (dcc/detail_maps.hpp): 0 leaves
    // the detail as it is, 1 smooths it away, 2 onwards pattern n - 1. Depth
    // and size are 0..1 of the voxel's bytes.
    int voxel_detail = 0;
    float voxel_detail_depth = 0.5F;
    float voxel_detail_size = 0.65F;
    [[nodiscard]] dcc::VoxelPbr voxel_paint_material() const;
    // Brush materials (dcc/brush_materials.hpp): the shipped library, then
    // the user's own, loaded on first use. Applying one sets the paint
    // channels' values and arms base colour through subsurface scale;
    // saving keeps the current values under a new name.
    std::vector<dcc::BrushMaterial> brush_materials;
    // Per brush material, the procedural library pattern it stands for
    // (voxel_pattern's numbering, 0 for a flat material): picking a library
    // material paints its pattern and height, not its average.
    std::vector<int> brush_material_patterns;
    // Per brush material, its rendered pattern (null for a flat one), so its
    // sphere shows the pattern and relief rather than the average.
    std::vector<std::shared_ptr<const dcc::PaintPattern>>
        brush_material_pattern_images;
    // Every brush material's sphere, rendered at kBrushPreviewPixels into
    // one texture the UI samples (its mode 10); rebuilt when the library
    // changes.
    GLuint brush_preview_atlas{};
    std::size_t brush_preview_count = 0;
    std::uint64_t brush_preview_revision = ~std::uint64_t{0};
    std::uint64_t brush_materials_revision = 0;
    void ensure_brush_preview_atlas();
    int brush_material_index = -1;
    bool brush_materials_loaded = false;
    void ensure_brush_materials();
    void apply_brush_material(std::size_t index);
    void save_brush_material();
    // Texture brush presets (dcc::BrushPreset): the starter set and the
    // user's own, loaded on first use. Applying one sets hardness, opacity,
    // spacing, scatter and the dynamics; size and colour stay.
    std::vector<dcc::BrushPreset> brush_presets;
    int brush_preset_index = -1;
    bool brush_presets_loaded = false;
    bool workspace_dynamics_open = false;
    void ensure_brush_presets();
    void apply_brush_preset(std::size_t index);
    void save_brush_preset();
    // The "Material" row and "Save as new material" button, as tool-tab
    // controls (voxel sculpt and paint).
    [[nodiscard]] std::vector<WorkspaceControl> brush_material_controls();
    // A Properties row built once and drawn by either panel: buttons side
    // by side, or one property under `label`.
    struct PanelRow {
        std::vector<WorkspaceControl> cells;
        std::string property, label;
    };
    // The Brush image section: its folding header, which names the image
    // and its usage, then (open) the loaders and settings. Paint, voxel
    // sculpt and voxel paint share it.
    [[nodiscard]] std::vector<PanelRow> brush_image_rows();
    void draw_brush_thumb(std::vector<UiVertex> &ui, WorkspaceControl item);
    // Paint's brush preset, Save, and the folding Brush dynamics section.
    [[nodiscard]] std::vector<PanelRow> paint_brush_rows();
    // The armed paint channels: which parts of it a voxel stroke writes.
    [[nodiscard]] dcc::VoxelPbrMask voxel_paint_mask() const;
    // The Brush image section's selected projection, when Use image is on:
    // what scales a voxel Paint dab.
    [[nodiscard]] bool voxel_paint_alpha() const noexcept {
        return paint_image_enabled && !paint_profile_stencil;
    }
    [[nodiscard]] bool voxel_paint_stencil() const noexcept {
        return paint_image_enabled && paint_profile_stencil;
    }
    // Voxel Paint's custom surface relief: on, an image usage that makes
    // height (Normal Relief, Height Profile, Normal and Height) stamps the
    // brush image as relief, raised or, with Invert relief, carved;
    // `voxel_relief_erase` flattens it under the round brush instead.
    bool voxel_relief_erase = false;
    // Voxel Paint with a procedural material (dcc::PaintPattern): which
    // library material (1-based into material_library(); 0 none), one
    // tile's size as a fraction of the object's largest side, and how deep
    // its height is laid as relief (0 none).
    int voxel_pattern = 0;
    float voxel_pattern_size = 0.25F;
    float voxel_pattern_relief = 1.F;
    // Whether a pattern lays its height as relief. Off, it lays only its
    // colour, roughness and metallic (each still under its channel switch):
    // a material's look with no bumps.
    bool voxel_pattern_height = true;
    std::map<std::string, std::shared_ptr<const dcc::PaintPattern>>
        paint_patterns;
    [[nodiscard]] std::shared_ptr<const dcc::PaintPattern>
    voxel_paint_pattern();
    // One pattern tile in world units, for the sculpted object.
    [[nodiscard]] float voxel_pattern_tile() const;
    [[nodiscard]] std::optional<dcc::SculptSession::ReliefBrush>
    voxel_relief_brush() const;
    [[nodiscard]] bool voxel_relief_painting() const {
        return voxel_relief_brush().has_value();
    }
    // The colour picker serves texture painting and the voxel Paint tool.
    [[nodiscard]] bool picker_available() const;
    // Hands the session this stroke's clay material, or none.
    void sync_clay_material();
    // Voxel sculpts kept between sessions and in the project, by object name:
    // the volume as last sculpted, its paint, and the object's transform and
    // shape (counts and bounds) when it was committed. Entering sculpt reuses
    // the volume while the object is still that shape at that transform;
    // otherwise it revoxelizes and carries the paint across.
    struct VoxelRecord {
        std::vector<std::uint8_t> volume;
        std::vector<std::uint8_t> material;
        // Custom surface relief (SurfaceRelief::encode), in the object's own
        // space, so valid even when the volume is not.
        std::vector<std::uint8_t> relief;
        Mat4 model{};
        std::array<float, 8> shape{};
        // The rigid frame the volume's grid sat in. Records from before
        // grids had frames are in the world (the default), with `shape`
        // the object's world bounds; framed ones keep its own bounds.
        dcc::SymmetryFrame grid{};
        bool framed{};
    };
    // The relief layer an object's mesh names (its first vertex naming
    // one), or null.
    [[nodiscard]] const dcc::SurfaceRelief *object_relief(int object) const;
    // From the sculpt's space (the world) into `object`'s own.
    [[nodiscard]] dcc::ReliefFrame relief_frame_for(int object) const;
    // The scene layer the open session's relief was taken from or last
    // committed to, and the session's relief revision then: a commit with
    // the relief unchanged names that layer again instead of adding one.
    std::size_t sculpt_relief_layer = 0;
    std::uint64_t sculpt_relief_layer_revision = ~std::uint64_t{0};
    std::map<std::string, VoxelRecord> voxel_records;
    // The volume Join as Voxels made, for the sculpt it opens to start from
    // instead of voxelizing the joined mesh a second time; taken by the next
    // switch to voxels on `join_volume_object` and dropped by any other.
    std::optional<dcc::SparseVoxelVolume> join_volume;
    dcc::SymmetryFrame join_volume_frame{};
    int join_volume_object = -1;
    // The open voxel sculpt is the one Join as Voxels opened, still on the
    // volume it made: Ctrl+Z with no stroke left to undo takes back the join.
    bool sculpt_opened_by_join = false;
    // Y enters voxel sculpting; surface (dynamic topology) is D away.
    bool voxel_sculpt_default = true;
    // Set just before the entry's automatic D, so that switch may take the
    // stored volume instead of revoxelizing.
    bool use_voxel_record = false;
    // Index count, then bounds: in the world, or `local`ly in the object's
    // own coordinates, which no transform changes.
    [[nodiscard]] std::array<float, 8> object_shape(int object,
                                                    bool local = false) const;
    // The voxel session as a record for its object (no commit).
    void stash_voxel_record();
    // The record's volume, when its object's shape is unchanged and the
    // object has only moved, turned or scaled evenly since: the grid carried
    // along with it, its voxels scaled with it.
    struct MatchedVolume {
        dcc::SparseVoxelVolume volume;
        dcc::SymmetryFrame grid;
    };
    [[nodiscard]] std::optional<MatchedVolume>
    matching_voxel_record(int object) const;
    void load_voxel_records(const dcc::Project &project);
    // The object's volumetric voxel paint as a bake reads it: world point
    // and normal in, sRGB colour, roughness and metallic out, nothing where
    // unpainted. Empty when the object has none. Safe on bake threads.
    [[nodiscard]] std::function<std::optional<std::array<float, 8>>(dcc::Vec3,
                                                                    dcc::Vec3)>
    voxel_paint_sampler(int object);
    // The voxels' own paint alone, without the relief's over it.
    [[nodiscard]] std::function<std::optional<std::array<float, 8>>(dcc::Vec3,
                                                                    dcc::Vec3)>
    voxel_volume_paint_sampler(int object);
    // The object's custom surface relief for a bake: a world point and unit
    // normal to the bent normal; empty when it has none. The open voxel
    // session's own relief when it is on this object.
    std::function<dcc::Vec3(dcc::Vec3, dcc::Vec3)> relief_sampler(int object);
    void save_voxel_records(dcc::Project &project);
    // From the view target back toward the eye: the way volumetric paint
    // soaks in from, for a stroke laid along a path rather than the pointer.
    [[nodiscard]] dcc::Vec3 view_back_direction() const;
    static constexpr const char *kStampShapeNames[]{
        "sphere", "box", "cylinder", "cone", "torus"};
    dcc::StampShape stamp_shape = dcc::StampShape::sphere;
    // The stamp library: every .gvs file under the stamps folder, its
    // subfolders the library's folders. Listing reads no stamp; each is
    // decoded the first time it is used (saved_stamp_source).
    struct SavedStamp {
        std::string name;
        std::string folder; // "" for the top level
        std::filesystem::path path;
        std::shared_ptr<const dcc::VoxelStamp> source;
        bool unreadable{};
        // Where it came from and on what terms (its `.credit` file).
        dcc::StampCredit credit{};
    };
    // The credited stamps this project has applied, saved with it and
    // written beside every glTF export as `<name>.credits.txt`.
    std::vector<dcc::StampCredit> project_credits;
    // Notes an applied stamp's credit, if it came from the library.
    void note_stamp_credit(const dcc::ShapeStamp &stamp);
    // Steps the library stamp's licence to the next in
    // dcc::kStampLicences, and saves it.
    void cycle_stamp_licence(std::size_t index);
    static constexpr std::size_t kStampLibraryLimit = 4096;
    std::vector<SavedStamp> saved_stamps;
    [[nodiscard]] std::shared_ptr<const dcc::VoxelStamp>
    saved_stamp_source(std::size_t index);
    [[nodiscard]] const char *stamp_name() const {
        return saved_stamp_index >= 0 &&
                       static_cast<std::size_t>(saved_stamp_index) <
                           saved_stamps.size()
                   ? saved_stamps[static_cast<std::size_t>(saved_stamp_index)]
                         .name.c_str()
                   : kStampShapeNames[static_cast<std::size_t>(stamp_shape)];
    }
    int saved_stamp_index = -1;
    bool saved_stamps_loaded = false;
    void ensure_saved_stamps();
    void save_sculpt_stamp();
    // Lists the library again from disk, keeping the chosen stamp.
    void rescan_saved_stamps();
    void add_saved_stamp(const std::string &base,
                         std::shared_ptr<const dcc::VoxelStamp> source,
                         const std::string &verb,
                         dcc::StampCredit credit = {});
    void import_stamp_file(const std::filesystem::path &path);
    void import_stamp_dialog();
    bool stamp_dragging = false;
    // A Height Stamp being dragged out from stamp_point: the drag sets its
    // radius and turns its alpha; the clay shows it live, and release keeps
    // it. A click without a drag stamps at the brush radius.
    bool height_dragging = false;
    bool height_preview_pending = false;
    int height_x = 0, height_y = 0; // the pointer, for a deferred preview
    float stamp_scale = 1.F, stamp_rotation = 0.F;
    // How far a stamp blends into the clay, as a fraction of its size
    // (dcc::ShapeStamp::blend): organic parts grow out of the form.
    float stamp_blend = 0.15F;
    void set_stamp_blend(float blend);
    std::optional<dcc::ShapeStamp> stamp_ghost;
    bool stamp_subtract = false;
    // A stamp let go stays live while stamp_live_edit: shown in the clay as
    // a preview, with handles on its own axes -- arrows move it, rings turn
    // it, the squares size it along that axis (Shift: all three), the dot
    // moves it in the view -- until Enter applies it or Esc drops it. A press
    // anywhere else applies it and goes on, so blocking out is press, adjust,
    // press. Off, a stamp is applied when the drag ends, as it was.
    bool stamp_live_edit = true;
    // Stamp along a stroke: a drag lays the stamp every stamp_trail_spacing
    // of its size, each standing on the surface and turned so its x axis
    // follows the drag (Rotation turns them all further), the whole row one
    // undo record -- scales down a neck, rivets along a seam. A line or
    // spline stroke lays the row along its path. Size is Scale times the
    // brush diameter.
    bool stamp_trail = false;
    float stamp_trail_spacing = 1.F;
    struct StampTrail {
        bool active{};
        bool placed{}; // the first stamp is down
        bool subtract{};
        dcc::Vec3 start{}; // where the press landed
        dcc::Vec3 last{};  // the pointer's last point on the surface
        float travelled{}; // since the last stamp
        std::optional<dcc::ShapeStamp> credited;
    } trail;
    [[nodiscard]] float stamp_trail_size() const;
    void begin_stamp_trail(dcc::Vec3 at, bool subtract);
    void stamp_trail_to(dcc::Vec3 at);
    void end_stamp_trail();
    void lay_trail_stamp(dcc::Vec3 at, dcc::Vec3 heading);
    std::optional<dcc::ShapeStamp> stamp_live;
    struct StampHandleDrag {
        bool active{false};
        Xf op{Xf::none};
        int axis{-1};
        int plane{-1};
        dcc::ShapeStamp start{};
        float press_x{}, press_y{};
        float press_px{};
        float pointer_angle{};
        float angle{};
        // A right-drag anywhere sizes the whole stamp, by how far the
        // pointer moves sideways, as a right-drag sizes the brush; a right
        // click that does not move drops the stamp.
        bool right{false};
        bool moved{false};
    } stamp_handle;
    // The clay shows the stamp while it is dragged out or adjusted, not
    // only once it is let go. Rewriting a dense stamp takes a while, so it
    // is rewritten at most as often as its last rewrite allows; whatever the
    // pointer did meanwhile lands on a later frame.
    std::optional<dcc::ShapeStamp> stamp_preview_pending;
    PaintClock::time_point stamp_previewed{};
    float stamp_preview_ms{};
    void preview_stamp(const dcc::ShapeStamp &shape, bool now);
    void flush_stamp_preview();
    void make_stamp_live();
    void finish_live_stamp(bool apply);
    [[nodiscard]] std::optional<XfHandleLayout> stamp_handle_layout();
    bool press_stamp_handle(int mx, int my);
    void drag_stamp_handle(int mx, int my);
    void release_stamp_handle();
    void press_stamp_resize(int mx, int my);
    // Grid stamping: the stamp keeps the world's axes instead of standing on
    // the surface normal, its centre and size land on `snap_step_m` and its
    // turn on 15 degrees, so blocked-out shapes line up with one another.
    bool stamp_grid = false;
    // The snapping increment, in metres (scene units through
    // metres_per_unit), shared by everything that snaps to a grid. 0 follows
    // the zoom, as Blender's increments do: the 1, 2 or 5 times a power of
    // ten metres that is at least kSnapPx across on screen at `at`.
    float snap_step_m = 0.F;
    static constexpr float kSnapPx = 24.F;
    [[nodiscard]] float snap_step_units(dcc::Vec3 at);
    // 1, 2 or 5 times a power of ten: the least of them at or above `least`.
    [[nodiscard]] static float nice_step(float least);
    // Object Move, Rotate and Scale snap their change to whole increments:
    // the grid step, 15 degrees, a tenth of the scale. Tab during a gesture
    // flips this for good; holding Ctrl flips it for the moment.
    bool snap_increments = false;
    [[nodiscard]] bool xf_snapping() const;
    // Move onto surfaces (F in the gesture): the active object's base, the
    // middle of its underside along its own up axis, lands where the pointer
    // meets another object, stood on that surface's normal while
    // snap_align_normal (N). Off any surface it follows the pointer as ever.
    bool snap_surface = false;
    bool snap_align_normal = true;
    bool land_on_surface(int mx, int my);
    // The nearest visible surface under a drawable-pixel point, if any.
    [[nodiscard]] std::optional<dcc::Vec3> surface_at(int px, int py);
    // Zoom by `factor` about the surface under a drawable-pixel point, so
    // that point stays put and the camera can come right up to it; about
    // the orbit centre when nothing is under it.
    void zoom_toward(float factor, int px, int py);
    // How close and how far the orbit camera may be from its centre.
    static constexpr float kMinDistance = 1e-4F, kMaxDistance = 1e5F;
    // The stamp a press at `point` makes, `size` across and turned `angle`
    // radians: on the surface normal, or on the grid with stamp_grid.
    [[nodiscard]] dcc::ShapeStamp place_stamp(dcc::Vec3 point,
                                              dcc::Vec3 normal, float size,
                                              float angle, bool subtract);
    bool tube_subtract = false;
    // Pen pressure thins the tube, down to a point; on by default, its own
    // switch apart from the brushes' pressure sizing. A mouse is full
    // pressure throughout, so it is unaffected.
    bool tube_pressure_taper = true;
    // The tube's stroke plane, captured at mouse-down exactly as the surface
    // brushes capture theirs. It is what lets a tube leave the mesh: once the
    // stroke has an anchor, a ray that hits nothing lands here instead of
    // ending the stroke at the silhouette. `tube_airborne` is set by the first
    // miss and holds for the rest of the drag.
    dcc::Vec3 tube_anchor{};
    dcc::Vec3 tube_plane{};
    bool tube_airborne = false;
    // The tube trails the pointer rather than ending at it: the pointer sets
    // `tube_target` and the frame walks `tube_end` toward it, which is what
    // smooths the stroke and what gives the ghost a span to show. The advance
    // is `dcc::tube_follow_advance`; it is ticked per frame, not per motion
    // event, so a tube keeps closing on its target while the pen sits still.
    dcc::Vec3 tube_target{};
    dcc::Vec3 tube_end{};
    // Where the pointer went since the frame last advanced the tube, in the
    // order it was reported, starting from `tube_aim`, the target that frame
    // ended on. A frame steps the tube along this path rather than straight at
    // the newest target, so a fast stroke on a slow frame stays a curve
    // instead of a polygon of one chord a frame.
    dcc::Vec3 tube_aim{};
    std::vector<std::pair<dcc::Vec3, float>> tube_trail;
    float tube_pressure = 1.F;
    // The stroke's last few pressure reports, newest last: what the tube
    // held before the pen began to lift (dcc::tube_release_pressure).
    std::array<float, dcc::kTubeLiftReports> tube_recent_pressure{};
    std::size_t tube_recent_count = 0;
    void note_tube_pressure(float pressure, bool first);
    [[nodiscard]] float tube_held_pressure() const;
    bool tube_following = false;
    dcc::TubeFollow tube_follow{};
    PaintClock::time_point tube_advanced{};
    dcc::Vec3 stamp_point{};
    dcc::Vec3 stamp_normal{};
    int stamp_press_x = 0;
    int stamp_press_y = 0;
    // One GPU buffer per 8^3 brick of surface, so a dab uploads the bricks it
    // moved rather than the whole sculpt. The total is kept for the readouts.
    // `mbo` is the chunk's per-vertex volumetric paint, 16 bytes a vertex
    // (upload_sculpt_material).
    struct SculptGpuChunk {
        GLuint vao{}, vbo{}, ebo{}, mbo{};
        GLsizei count{};
    };
    // The material revision the chunks' colours were last uploaded at.
    std::uint64_t sculpt_material_uploaded = ~std::uint64_t{0};
    // Writes `chunk`'s per-vertex material from the session's volume paint.
    void upload_sculpt_material(dcc::VoxelCoord key, SculptGpuChunk &chunk);
    // Whether the sculpt shows volume paint: once any is there, or while
    // clay is being laid down with a material.
    [[nodiscard]] bool sculpt_material_live() const;
    std::map<dcc::VoxelCoord, SculptGpuChunk> sculpt_gpu;
    GLsizei sculpt_index_count = 0;
    ChannelSet sculpt_channels{};
    // No revision can equal this, so the first frame of a session always
    // uploads.
    static constexpr std::uint64_t kSculptNoUpload = ~std::uint64_t{0};
    std::uint64_t sculpt_uploaded = kSculptNoUpload;
    // --- surface sculpting
    // ------------------------------------------------------- The same object
    // as a triangle mesh with dynamic topology instead of a density field. D
    // converts whatever is on screen between the two; each has its own undo,
    // and the voxel session is rebuilt from the surface on the way back.
    std::unique_ptr<dcc::SurfaceSculptSession> surface;
    // Selection state retained while the object is represented as voxels, so a
    // deliberate D round trip does not discard mask or Pose work.
    std::unique_ptr<dcc::SurfaceMesh> voxel_selection_source;
    bool surface_mode = false;
    dcc::SurfaceBrush surface_brush{};
    // Shift+M arms a through-object gesture in the last shape used; pressing
    // it again steps box, lasso, line, polyline, then disarms, and plain M
    // while armed steps what it does: mask, hide, a new face set, or (with
    // the line) project the far side flat. Points
    // are held in drawable pixels and become the sculpt projection's region
    // only when the gesture completes (dcc/sculpt_gesture.hpp).
    enum class GestureAction : std::uint8_t { mask, hide, face_set, project };
    struct SculptGesture {
        bool armed{};
        bool dragging{};
        // Ctrl as the gesture began: erase the mask, or reveal.
        bool erase{};
        dcc::GestureShape shape{dcc::GestureShape::box};
        GestureAction action{GestureAction::mask};
        // A polyline's last point is the rubber band following the pointer.
        std::vector<dcc::GesturePixel> points;
    };
    SculptGesture gesture;
    // Shift+F arms a whole-mesh filter and steps through them; a horizontal
    // drag sets the amount live, release keeps it, right-click or Esc undoes
    // the drag. Stays armed for another drag until Esc.
    struct SculptFilterTool {
        bool armed{};
        bool dragging{};
        dcc::MeshFilter filter{dcc::MeshFilter::smooth};
        float press_x{};
    };
    SculptFilterTool filter_tool;
    // Face sets tinted on the surface sculpt; Alt+K toggles.
    bool show_face_sets = true;
    // Tint what the hand sculpted (Alt+M); Ctrl+Alt+M clears the marks.
    bool show_hand_marks = false;
    // Whether the agent's next strokes and drags leave the hand's work alone
    // (the request's `protect`, default true).
    bool agent_protect = true;
    std::map<std::uint32_t, SculptGpuChunk> surface_gpu;
    GLsizei surface_index_count = 0;
    std::uint64_t surface_uploaded = kSculptNoUpload;
    // Grab and snake hook follow the pointer on the plane through where the
    // stroke began, facing along the ray that began it.
    dcc::Vec3 surface_anchor{};
    dcc::Vec3 surface_plane{};
    // Pose's modal transform and always-visible, screen-sized surface gizmo.
    enum class PoseXf : std::uint8_t {
        none,
        move,
        rotate,
        scale,
        bend,
        twist,
        warp
    };
    PoseXf pose_xf = PoseXf::none;
    int pose_axis = -1; // -1 is view-plane/free, otherwise world X/Y/Z.
    int pose_anchor_x = 0, pose_anchor_y = 0;
    bool pose_was_unsaved = false;
    std::filesystem::path sculpt_export_path{"formwright_sculpt.obj"};
    static constexpr const char *kSculptBrushNames[]{
        "Draw",    "Subtract", "Smooth",   "Flatten",
        "Inflate", "Crease",   "Clay Add", "Clay Strips",
        "Pinch",   "Scrape",   "Fill",     "Height Stamp"};
    static_assert(
        std::size(kSculptBrushNames) == dcc::kSculptBrushModeCount,
        "every voxel brush mode needs the name the palette lists it by");
    static_assert(kIconVoxelBrushCount ==
                      static_cast<int>(dcc::kSculptBrushModeCount),
                  "every voxel brush needs a palette icon");
    static_assert(kIconSurfaceBrushCount ==
                      static_cast<int>(dcc::kSurfaceBrushCount),
                  "every surface brush needs a palette icon");
    static_assert(kIconPaintChannelCount ==
                      static_cast<int>(kCoreChannelCount),
                  "every core paint channel needs a palette icon");
    // Each voxel brush keeps its own strength: picking one brings back the
    // strength it was last used at, starting from these. Clay builds in thin
    // layers (low), Smooth and the plane brushes work at once (higher).
    static constexpr std::array<float, dcc::kSculptBrushModeCount>
        kVoxelBrushStrength{
            0.25F, // Add
            0.25F, // Subtract
            0.5F,  // Smooth
            0.35F, // Flatten
            0.2F,  // Inflate
            0.3F,  // Crease
            0.15F, // Clay Add
            0.15F, // Clay Strips
            0.3F,  // Pinch
            0.35F, // Scrape
            0.3F,  // Fill
            0.3F,  // Height Stamp
        };
    std::array<float, dcc::kSculptBrushModeCount> voxel_brush_strength =
        kVoxelBrushStrength;
    // Switch the voxel brush, storing the old one's strength and taking the
    // new one's.
    void set_voxel_brush_mode(dcc::SculptBrushMode mode);
    // The sculpt shelf in workflow order: Block Out, Build, Planes, Detail.
    void voxel_sculpt_stages(std::vector<WorkspaceControl> &tools);
    static constexpr std::array<float, dcc::kSurfaceBrushCount>
        kSurfaceBrushStrength{
            0.3F,  // Draw
            0.2F,  // Clay
            0.2F,  // Clay Strips
            0.5F,  // Smooth
            0.35F, // Flatten
            0.2F,  // Inflate
            0.3F,  // Crease
            0.3F,  // Grab
            0.3F,  // Snake Hook
            0.3F,  // Mask
            0.3F,  // Pose
            0.3F,  // Draw Sharp
            0.3F,  // Pinch
            0.35F, // Scrape
            0.3F,  // Fill
            0.3F,  // Plateau
            0.3F,  // Subdivide
            0.3F,  // Collapse
            0.3F,  // Face Sets
            0.5F,  // Nudge: follows the pointer fully from 0.5
            0.5F,  // Thumb: likewise
            0.3F,  // Rotate
            0.3F,  // Elastic Grab
            0.5F,  // Relax
            0.35F, // Multiplane Scrape
            0.2F,  // Clay Thumb
            0.3F,  // Layer
        };
    std::array<float, dcc::kSurfaceBrushCount> surface_brush_strength =
        kSurfaceBrushStrength;
    void set_surface_brush_mode(dcc::SurfaceBrushMode mode);
    void surface_sculpt_stages(std::vector<WorkspaceControl> &tools);
    // Vertex under the pointer, Blender's rule: cast into the surface and take
    // the hit triangle's corner nearest the cursor *on screen*; off the
    // silhouette, fall back to the nearest visible vertex inside a pixel
    // radius.
    //
    // The version this replaces ranked candidates by perpendicular distance to
    // the view ray and accepted anything within 0.35 world units. Both halves
    // were wrong: a world-space radius means one mesh snaps to everything and
    // the next to nothing, and perpendicular distance cannot tell the front of
    // the mesh from the back, so the pick regularly landed on a vertex hidden
    // behind the surface and the path shot away across the model.
    static constexpr float kUvPickRadiusPx = 42.F;

    // The operations, grouped by the file that defines them. Declared after
    // the members because several take the nested types above. viewport.cpp
    // `geometry_unchanged` when the caller knows no vertex or index changed
    // (a transform, a scene undo), so the costly part of the hash is reused.
    void sync_from_scene(bool geometry_unchanged = false);
    static Rgb channel_default(const dcc::PreviewDraw &draw,
                               std::size_t channel);
    void rebuild_channels();
    void say(std::string message);
    // As say, but held long enough to read in full: a failed save used to
    // vanish after 2.6 s, clipped to its first words.
    void say_error(std::string message);
    float flash_amount();
    dcc::Vec3 orbit_offset();
    void camera_basis(dcc::Vec3 &right, dcc::Vec3 &up);
    void drawable_size(int &w, int &h);
    void framebuffer_size(int &w, int &h);
    std::array<float, 2> ui_screen();
    // Physical pixels per logical one (src/ui_font.hpp): the display's
    // scaling, tempered, times the user's zoom (Ctrl+= Ctrl+- Ctrl+0).
    float ui_scale = 1.F;
    float display_scale = 1.F;
    float ui_zoom = 1.F;
    bool ui_scale_forced = false;
    void apply_ui_scale();
    void zoom_ui(int step);
    void scale_mouse(int x, int y, int &mx, int &my);
    void rebuild_models();
    void pointer_ray(int mx, int my, dcc::Vec3 &origin, dcc::Vec3 &direction);
    bool project_to_screen(dcc::Vec3 point, float &sx, float &sy);
    float world_per_pixel_at(dcc::Vec3 p);
    // viewport_events.cpp
    void viewport_key(SDL_Keycode key, bool ctrl, bool shift, bool alt);
    void toggle_camera_view();
    void sync_camera_view();
    void leave_camera_view(bool restore);
    void zoom_view(float factor);
    [[nodiscard]] float ortho_frame_half() const;
    [[nodiscard]] bool fixture_panel_open() const;
    [[nodiscard]] bool fixture_panel_focused() const;
    [[nodiscard]] int fixture_row_count() const;
    [[nodiscard]] FixtureField fixture_field_id(int row) const;
    void fixture_row_text(int row, const char *&name, char *value,
                          std::size_t value_size) const;
    void nudge_fixture(bool more, bool fine);
    void commit_fixture_text();
    void refresh_fixtures();
    int fixture_under_pointer(float x, float y);
    void select_fixture(int object);
    void append_fixture_gizmos(std::vector<OverlayVertex> &overlay);
    void toggle_mesh_edit();
    void leave_mesh_edit();
    void sync_mesh_edit_history();
    bool load_edited_mesh();
    bool edited_mesh_ray(int x, int y, dcc::Vec3 &origin,
                         dcc::Vec3 &direction);
    float edited_brush_radius(dcc::Vec3 world_point);
    void paint_edited_mesh(int x, int y, bool subtract);
    void click_edited_mesh(int x, int y, bool add, bool subtract);
    void install_edited_mesh(int object, const dcc::EditableMesh &mesh,
                             bool record_undo = true);
    void separate_edited_mesh();
    // Object > Separate by Loose Parts: every connected part of the mesh
    // under the cursor becomes its own object (the largest keeps the name),
    // as one undo step. Parts are joined by shared positions, so a mesh
    // split at UV seams or hard edges stays whole.
    void separate_loose_parts();
    void begin_plane_cut();
    void update_plane_cut(int x, int y);
    void commit_mesh_split(const dcc::SplitMeshes &split);
    bool step_split(bool redo);
    bool mesh_edit_key(SDL_Keycode key, bool ctrl, bool shift, bool alt);
    void mesh_edit_press(int x, int y, bool shift, bool ctrl);
    void mesh_edit_drag(int x, int y);
    void mesh_edit_release(int x, int y);
    void append_mesh_selection(std::vector<OverlayVertex> &overlay);
    void append_select_brush(std::vector<OverlayVertex> &overlay);
    void draw_fixture_panel(std::vector<UiVertex> &ui, int width);
    void note_scene_edit();
    void undo_user_edit(bool redo);
    void upload_preview_geometry();
    // Brings the scene's voxel paint buffer up to date with its geometry.
    void sync_vertex_paint_gpu();
    bool step_object_draw(bool redo);
    void remesh_selected_object();
    // viewport_outliner.cpp
    int object_count();
    std::vector<int> collection_indices();
    int list_rows();
    int console_nitem();
    void console_rect(float &cx, float &cy, float &cw, float &ch);
    int node_depth(int index);
    void stop_rename();
    void begin_rename();
    void commit_rename();
    dcc::CommandPaletteMode command_palette_mode() const;
    // The key scopes live now (dcc::key_scope_bit, viewport_keymap.hpp):
    // whose named keys a press would reach.
    std::uint64_t key_scopes() const;
    // Which handler a key press goes to (dcc::keyboard_owner).
    dcc::KeyboardOwner key_owner(SDL_Keycode key, bool ctrl, bool shift,
                                 bool alt) const;
    void run_palette_command(const dcc::ViewportCommand &command);
    void rebuild_outliner_tree();
    void rebuild_visible();
    int visible_index(int object);
    void clamp_outliner();
    bool name_matches(int index);
    void reveal(int index);
    int find_match(int start, int dir, bool include_start);
    void stop_search();
    void close_outliner();
    void frame_cursor();
    void move_cursor(int delta);
    void jump_visible(int vis);
    void begin_transform(Xf op);
    void cancel_transform();
    void confirm_transform();
    void update_transform(int mx, int my);
    void set_expanded_all(char value);
    // `initial` is its transform; `quiet` leaves the scene sync to the caller,
    // for adding many; `keep_parent` places it where it says, not in the
    // active collection.
    int register_new_object(const std::string &name,
                            const dcc::Transform *initial = nullptr,
                            bool quiet = false, bool keep_parent = false);
    bool write_primitive_geometry(int object, dcc::PrimitiveKind kind,
                                  const dcc::PrimitiveParams &params,
                                  bool rewind = false);
    bool write_object_geometry(int object, const dcc::PreviewScene &part,
                               GeometryMark &mark, bool &mark_valid,
                               bool rewind);
    int add_primitive(dcc::PrimitiveKind kind);
    template <class T>
    void upload_tail(GLenum target, GLuint buffer, const std::vector<T> &data,
                     std::size_t first);
    void update_object_frame(int object);
    // A collection's own contents are not targets unless `hierarchy`: they
    // move up to what held it, as Blender's Delete does.
    std::vector<int> delete_targets(bool hierarchy = false);
    void ask_delete(bool hierarchy);
    // Blender's New Collection: empty, inside the collection in use.
    int new_collection();
    void add_collection_action();
    bool delete_hierarchy_pending = false;
    bool workspace_menu_on_outliner = false;
    void delete_selected(bool hierarchy = false);
    // viewport_uv.cpp
    void cycle_atlas_view();
    void atlas_reset_view();
    void ensure_atlas_geometry();
    void release_atlas_geometry();
    // Is this drawable pixel over the atlas panel, and where in UV does it
    // fall?
    bool atlas_hit(float px, float py);
    // Which gizmo handle the pointer is on, if any.
    UvXf atlas_handle_at(float px, float py);
    // The gizmo's reach, in panel pixels, so it stays the same size at any
    // zoom.
    static constexpr float kAtlasGizmoArmPx = 46.F;
    void atlas_uv_at(float px, float py, float &u, float &v);
    void atlas_wheel(float px, float py, float steps);
    void atlas_pan_by(float dx, float dy);
    void select_island_at(float px, float py);
    void begin_island_transform(UvXf kind);
    void update_island_transform(float px, float py);
    void finish_island_transform(bool keep);
    bool step_uv_edit(bool redo);
    void record_uv_edit(UvEdit edit);
    void clear_selected_uvs();
    // Pushes the working UVs to the scene and the GPU, so the model shows the
    // island where the atlas shows it.
    void apply_uv_vertices(std::uint32_t first, std::uint32_t last);
    int uv_layout_target();
    void ensure_uv_layout();
    // U unwraps by axis charts at once; Shift+U by xatlas on a worker,
    // which poll_uv_unwrap applies when it lands, if the object is still
    // the one it unwrapped.
    // Fewer-Islands Unwrap: dcc::unwrap_merged on a worker, as Shift+U runs
    // xatlas. Charts start from Smart UV Project's (smooth forms: fewest
    // islands, quickest), from xatlas's (bumpy ones), or both are run and the
    // one with fewer islands kept. ask_unwrap_seeds puts the choice up in
    // the confirmation panel.
    enum class UnwrapSeeds : std::uint8_t { smooth, bumpy, both };
    // `for_export`: the answer starts Export for Engine instead.
    void ask_unwrap_seeds(bool for_export = false);
    // Export for Engine (viewport_bake.cpp): the selected object decimated
    // to the chosen triangle budget, unwrapped by Fewer-Islands Unwrap, its
    // material, voxel paint and relief baked onto that at the chosen texture
    // size, and written as a textured glTF -- one action, on a worker, Esc
    // cancels. The scene is left as it was. Game-Ready Copy is the same job
    // with `into_scene`: the result is added as a new textured object beside
    // the source (install_game_copy), ready to paint, instead of being written
    // out. The sizes the dialog offers, and the ones chosen (kept for the
    // session; 20k and 2K to start).
    static constexpr std::array<std::size_t, 4> kEngineTriangleChoices{
        5000, 20000, 50000, 100000};
    // The texture row: fixed sizes, then target texel densities (texels
    // per metre, a file unit read as a metre), which the job turns into a
    // size from the unwrapped mesh's area and UV coverage.
    static constexpr std::array<std::uint32_t, 3> kEngineTextureChoices{
        1024, 2048, 4096};
    static constexpr std::array<float, 3> kEngineDensityChoices{256.F, 512.F,
                                                                1024.F};
    static constexpr std::size_t kEngineTextureRow =
        kEngineTextureChoices.size() + kEngineDensityChoices.size();
    std::size_t engine_triangles_choice = 1;
    std::size_t engine_texture_choice = 1;
    [[nodiscard]] std::size_t engine_triangles() const {
        return kEngineTriangleChoices[engine_triangles_choice];
    }
    // The fixed size, or 0 when a density is chosen.
    [[nodiscard]] std::uint32_t engine_texture() const {
        return engine_texture_choice < kEngineTextureChoices.size()
                   ? kEngineTextureChoices[engine_texture_choice]
                   : 0U;
    }
    // The texels per metre, or 0 when a fixed size is chosen.
    [[nodiscard]] float engine_density() const {
        return engine_texture_choice < kEngineTextureChoices.size()
                   ? 0.F
                   : kEngineDensityChoices[engine_texture_choice -
                                           kEngineTextureChoices.size()];
    }
    void ask_engine_export(bool into_scene = false);
    void start_engine_export(UnwrapSeeds seeds);
    void poll_engine_export();
    void cancel_engine_export();
    bool install_game_copy(EngineExportJob &job);
    // A refresh's paint: the copy's stack (its open session's, else the
    // project's) with what carrying it needs, or empty when it has none.
    // Main thread: it reads the GPU and the scene.
    std::optional<CopyPaint> read_copy_paint(int copy);
    // That stack carried onto `to` (the new copy, same raw frame), Base
    // merged with `new_seed` (reproject_painted_set). Pure: a worker runs
    // it.
    static dcc::PaintedTextureSet
    carry_copy_paint(const CopyPaint &paint, const dcc::BakeSurface &to,
                     std::vector<dcc::PaintedChannel> new_seed,
                     const std::atomic<bool> *cancel = nullptr);
    // What begin_paint seeds a Base layer from for `draw`, on the CPU: each
    // core channel's map in `textures`, or its constant as 1x1;
    // subchannels transparent.
    static std::vector<dcc::PaintedChannel>
    seed_channels(const dcc::PreviewDraw &draw,
                  std::span<const dcc::PreviewTexture> textures);
    // Where the paint history stands; it moves with every change to a layer.
    [[nodiscard]] std::array<std::uint64_t, 3> paint_mark() const;
    // The object `source`'s Game-Ready Copy made: the live mesh named
    // `<source>_game`, or -1. Running the copy again refreshes it.
    [[nodiscard]] int game_copy_of(int source) const;
    // The other way: the sculpt a copy named `<sculpt>_game` (or
    // `_game.001` ...) was made from, or -1. Paint bakes a copy's smart-mask
    // maps (AO, curvature, cavity ...) from it, the full detail.
    [[nodiscard]] int game_copy_source(int copy) const;
    // How many paint layers a copy carries -- an open session's, or the
    // project's saved stack -- which a refresh replaces.
    [[nodiscard]] std::size_t game_copy_layers(int copy) const;
    // The copy the open dialog would refresh, or -1.
    int engine_refresh_target = -1;
    // What the unwrap question's answer starts: a copy in the scene or a file.
    bool engine_into_scene = false;
    std::shared_ptr<EngineExportJob> engine_export_job;
    // The merged unwrap from one start, or from both with the one with fewer
    // islands kept; `detail` says which. Safe off the main thread.
    static dcc::ChartUnwrap
    run_merged_unwrap(std::span<const dcc::SeamVertex> vertices,
                      std::span<const std::uint32_t> indices,
                      std::span<const std::array<dcc::Vec3, 2>> cuts,
                      std::uint32_t resolution, UnwrapSeeds seeds,
                      const std::function<bool(float)> &progress,
                      std::string &detail);
    // With `merged`, `method` is ignored and the merged unwrap runs.
    void unwrap_selected(
        dcc::UvUnwrapMethod method = dcc::UvUnwrapMethod::strict_seams,
        std::optional<UnwrapSeeds> merged = std::nullopt);
    void poll_uv_unwrap();
    void cancel_uv_unwrap();
    void apply_unwrap(const dcc::ChartUnwrap &unwrap,
                      const std::vector<std::size_t> &slots,
                      const std::vector<std::uint32_t> &local_of);
    std::shared_ptr<UvUnwrapJob> uv_unwrap_job;
    void ensure_uv_path_graph();
    std::vector<dcc::UvPathEdge>
    seam_path_between(std::uint32_t start, std::uint32_t destination) const;
    void persist_seam(dcc::Vec3 p0, dcc::Vec3 p1, bool clear);
    void flush_seam_marks();
    std::string uv_layout_summary();
    bool mark_uv_edge_at(int mx, int my);
    bool uv_path_vertex_at(int mx, int my, std::uint32_t &picked,
                           dcc::Vec3 *world = nullptr);
    bool commit_uv_path_click(int mx, int my, bool clearing = false);
    void set_seam_tool(bool on);
    void set_edit_mode(bool on);
    // viewport_paint.cpp
    static double paint_ms_since(PaintClock::time_point since);
    Rgb channel_paint_value(std::size_t channel);
    void apply_swatch(std::size_t channel, std::size_t swatch);
    std::size_t armed_count();
    std::string channel_value_text(std::size_t channel);
    void close_picker_entry();
    void commit_picker_entry();
    void begin_picker_entry();
    void begin_picker_component_entry(int component);
    PickerLayout current_picker_layout();
    bool picker_press(float px, float py);
    void picker_motion(float px, float py);
    void print_stroke_timing();
    void composite_paint_layers(dcc::ImageRegion region = {});
    // Whether any layer paints emission strength, subsurface radius, scale:
    // only then do the renderers read those maps over the material's values.
    [[nodiscard]] std::array<bool, 3> paint_subchannels_painted() const;
    // Whether the channel list shows a channel: a subchannel only while
    // its group's head (Emissive, Subsurface) or itself is armed or edited,
    // so the list stays short until a group is in use.
    [[nodiscard]] bool paint_channel_listed(std::size_t c) const {
        const auto head = channel_group_head(c);
        return c == head || channel_armed[c] || channel_armed[head] ||
               paint_channel == c || paint_channel == head;
    }
    void spatial_filter_passes(const PaintLayer &layer, float opacity,
                               const ChannelSet &below, bool into_main);
    bool add_paint_layer(std::string name);
    // Fill layers and masks (viewport_paint.cpp). The library is every
    // material graph under resources/materials.
    [[nodiscard]] std::vector<std::filesystem::path> material_library() const;
    // Imported texture sets (dcc/texture_set.hpp): each a folder under
    // texture_materials beside the settings, sorted. Voxel Paint numbers
    // them after material_library(): pattern material_library().size() + k
    // + 1 is set k.
    [[nodiscard]] std::vector<std::filesystem::path>
    texture_set_library() const;
    // Imports a folder of texture maps as a patterned brush material, saves
    // its copy, and shows it in the material library. Re-importing the same
    // folder replaces its copy.
    void import_texture_folder(const std::filesystem::path &folder);
    // Smart materials (resources/smart_materials) as the material library
    // lists them: path, name and layer names, loaded with the brush
    // materials. Their thumbnails follow the brush materials' spheres in
    // brush_preview_atlas.
    struct SmartEntry {
        std::filesystem::path path;
        std::string name;
        std::vector<std::string> layers;
    };
    std::vector<SmartEntry> smart_entries;
    // A smart material laid over the voxel sculpt (dcc/voxel_smart_material):
    // measured and evaluated on a worker from a density snapshot, written
    // as one undo step when done. Each sculpted object remembers the last
    // one laid (by object name, saved with the project), so Re-apply lays it
    // again over the new form after more sculpting.
    struct VoxelSmartJob {
        std::future<dcc::VoxelSmartLaying> result;
        std::filesystem::path path;
        std::string name, object;
        std::uint64_t revision{};
        std::chrono::steady_clock::time_point start;
        // The smart material laid before had height: its relief goes,
        // flattened wherever this one has none.
        bool replace_relief{};
    };
    std::optional<VoxelSmartJob> voxel_smart_job;
    std::map<std::string, std::string> voxel_smart_materials;
    void apply_voxel_smart_material(const std::filesystem::path &path);
    void reapply_voxel_smart_material();
    void poll_voxel_smart_material();
    // The smart material the open voxel sculpt's object remembers, or empty.
    [[nodiscard]] std::filesystem::path remembered_smart_material() const;
    // Made on first use, on the GL thread; reset if it ever fails, which
    // sends fills and generators to the CPU evaluator.
    std::unique_ptr<dcc::GpuMaterialGraph> material_gpu;
    bool render_fill_layer(PaintLayer &layer);
    // Records the active layer's procedural edit as one undo step, given its
    // layer_procedural_state from before the edit.
    // `merge` folds the edit into the newest undo step when that is the same
    // edit continued (TileHistory::merge_states).
    void record_layer_edit(std::string label, const std::string &before,
                           bool merge = false);
    // Ctrl+Delete and Ctrl+Shift+J/K: undoable changes to the stack's shape.
    // `also` joins the order change in the same step: the layers whose
    // folder it moved.
    bool record_layer_order(std::string label, const dcc::LayerOrder &before,
                            std::vector<dcc::StateDelta> also = {});
    void add_blank_layer();
    bool add_fill_layer_from(std::string graph_json);
    // Ctrl+Shift+N, and Ctrl+Shift+F on a filter layer.
    void add_filter_layer();
    // Ctrl+I: the active layer's mask follows a layer below, in the edited
    // channel; again, the next layer down.
    void anchor_mask();
    // Ctrl+Shift+I arms it; a click on the painted object then picks the
    // region under it, from the baked ID map, into the active layer's ID
    // mask (a new one if it has none). Shift+click adds a region and stays
    // armed. False when the click missed the object.
    void arm_id_pick();
    bool pick_id_region(int mx, int my, bool add);
    // The gray one anchor effect reads, at paint resolution; 0 when the
    // layer it names is not below `masked`.
    GLuint render_anchor(const PaintLayer &masked, const dcc::MaskEffect &);
    // Re-evaluates every anchored mask, bottom up, when the history moved.
    void refresh_anchored_masks();
    void cycle_filter_preset(bool back);
    void delete_paint_layer();
    void move_paint_layer(bool up);
    // Layer folders. Ctrl+Alt+N puts the active layer in a new folder;
    // Ctrl+Alt+K moves it into the folder just above it, Ctrl+Alt+J out of
    // the folder holding it. Each is one undo step.
    void add_layer_folder();
    void move_into_folder(bool into);
    void toggle_layer_visible();
    // Frees removed layers no undo record can bring back.
    void collect_removed_layers();
    void add_fill_layer();
    // A fill holding only the armed channels, at the brush's values (as an
    // Impasto fill's per-channel values), and refreshing one from the brush.
    [[nodiscard]] std::string brush_fill_graph();
    void add_brush_fill_layer();
    void set_brush_fill_from_brush();
    void cycle_fill_material(bool back);
    // Ctrl+Alt+U: the active fill between UV and tri-planar projection.
    void toggle_fill_projection();
    bool prepare_triplanar_fill(const PaintLayer &layer);
    void draw_triplanar_fill(bool normal);
    void scale_fill(bool up);
    void cycle_mask_target();
    void toggle_mask_enabled();
    void cycle_layer_blend(bool back);
    void step_layer_opacity(bool up);
    // The active layer's parameter panel: its filter's values, then its
    // mask anchor's channel and strength. `amount` is where a value sits in
    // its range, or negative for one without a track.
    struct LayerParam {
        std::string name, value;
        float amount{-1.F};
    };
    [[nodiscard]] std::vector<LayerParam> layer_params();
    // Ctrl+; and Ctrl+': the previous or next parameter.
    void step_layer_param(bool next);
    // Ctrl+[ and Ctrl+]: the chosen parameter moved by `steps` steps; held
    // or repeated, one undo step.
    void nudge_layer_param(float steps);
    // Bakes curvature, AO and friends for the painted object when there is
    // no current bake, re-rendering fill layers against it.
    [[nodiscard]] bool paint_bake_current() const;
    bool ensure_paint_bake();
    void write_baked_details();
    void cycle_bake_source();
    void apply_mask_generator(bool back);
    void cycle_mask_generator_op();
    // The paint freeze (viewport_paint.cpp): Ctrl+Alt+I arms picking (again:
    // the next kind of region), a click freezes or thaws the region under
    // it, Ctrl+Alt+M inverts. `ensure_paint_freeze` rasterises the map when
    // it is stale and says whether strokes should read it.
    void arm_freeze_pick();
    bool pick_freeze_region(int mx, int my);
    void invert_freeze();
    void clear_freeze();
    void toggle_freeze();
    bool ensure_paint_freeze();
    void say_freeze();
    // Mask stacks (viewport_paint.cpp). `ensure_mask_stack` gives a layer a
    // stack of one paint effect; `refresh_layer_mask` re-renders its
    // generators when the stack or the bake changed and flattens it.
    bool ensure_mask_stack(PaintLayer &layer);
    void refresh_layer_mask(PaintLayer &layer);
    void refresh_all_masks();
    // Re-bakes and re-runs every fill and generator after the mesh changed.
    void rerun_smart_layers();
    // Smart materials: the shipped library plus the user's own.
    [[nodiscard]] std::vector<std::filesystem::path>
    smart_material_library() const;
    bool apply_smart_material(const std::filesystem::path &path);
    void save_smart_material();
    std::size_t smart_cursor = 0;
    // Which dcc::export_presets() entry Ctrl+Shift+S writes; Ctrl+Alt+E
    // steps it.
    std::size_t paint_export_preset = 0;
    // Paint tools (B in paint mode). Smudge and clone look points up in a
    // screen-space UV target of the painted object, rebuilt with the depth
    // prepass.
    PaintTool paint_tool = PaintTool::paint;
    GLuint paint_uv_fbo{}, paint_uv_tex{}, paint_uv_rbo{};
    int paint_uv_w = 0, paint_uv_h = 0;
    bool uv_ready = false;
    std::uint64_t paint_uv_revision{};
    bool ensure_screen_uv(int fb_w, int fb_h);
    // Clone: the source point (Alt+click or Ctrl+Alt+C), and the offset the
    // stroke's first dab fixes, in drawable pixels, GL origin.
    bool clone_source_set = false;
    float clone_source_x = 0.F, clone_source_y = 0.F;
    bool clone_offset_set = false;
    float clone_offset_x = 0.F, clone_offset_y = 0.F;
    // Smudge: where the stroke's previous dab was.
    bool smudge_have_last = false;
    float smudge_last_x = 0.F, smudge_last_y = 0.F;
    // Fill bucket: a click waiting for the render pass, GL origin.
    bool bucket_pending = false;
    bool bucket_whole = false;
    float bucket_x = 0.F, bucket_y = 0.F;
    void run_bucket_fill(int fb_w, int fb_h);
    // Texture brushes share the sculpt alpha and stencil; these mirror them
    // on the GPU, re-uploaded when the image changes.
    GLuint paint_alpha_tex{}, paint_stencil_tex{};
    // The alpha's and the stencil's masks as R8 textures, as the brush reads
    // them (sculpt_brush.alpha, sculpt_stencil): the panel's thumbnails and
    // the stencil drawn on the mesh. Re-uploaded when the mask changes.
    std::array<GLuint, 2> brush_thumb_tex{};
    struct ThumbSource {
        const void *data{};
        std::size_t size{};
        std::uint32_t width{}, height{};
        // Its brightest value: dark alphas (packs peaking at a third
        // grey are common) are shown stretched to it, the brush unchanged.
        std::uint8_t peak{255};
    };
    std::array<ThumbSource, 2> brush_thumb_from{};
    [[nodiscard]] float brush_thumb_gain(std::size_t slot) const {
        return 255.F /
               float(std::max<std::uint8_t>(brush_thumb_from[slot].peak, 16));
    }
    void sync_brush_thumbs();
    GLuint stencil_overlay_pipe{};
    // Draws the view stencil on the surface it will paint (regular Paint's
    // object, or the voxel or surface sculpt), after the scene.
    void
    draw_stencil_overlay(float width, float height,
                         const std::function<void(GLuint)> &set_camera,
                         const std::vector<Mat4> &render_models,
                         const std::vector<dcc::PreviewDraw> &render_draws);
    const void *paint_alpha_from{}, *paint_stencil_from{};
    dcc::BrushImage paint_alpha_image, paint_stencil_image;
    std::string paint_alpha_path, paint_stencil_path;
    dcc::BrushImageUsage paint_image_usage = dcc::BrushImageUsage::coverage;
    // Normalize levels: each loaded alpha and stencil is scaled so the
    // channel the brush reads peaks at white (dark ZBrush packs peak near a
    // third grey). The gain in force is kept, with the channel it was taken
    // on, so turning it off or changing channel undoes it exactly.
    bool paint_image_normalize = false;
    struct ImageLevels {
        float gain{1.F};
        dcc::BrushImageChannel channel{};
    };
    ImageLevels paint_alpha_levels{}, paint_stencil_levels{};
    // Puts the levels the switch and channel ask for on both images, then
    // refreshes what reads them (GPU images, voxel masks, thumbnails).
    void apply_image_levels();
    dcc::BrushImageChannel paint_image_channel =
        dcc::BrushImageChannel::grayscale;
    bool paint_image_enabled = true, paint_profile_stencil = false;
    bool paint_profile_invert = false, paint_image_coverage = true;
    float paint_image_opacity = 1.F, paint_profile_strength = 1.F;
    float paint_image_preview_opacity = 0.4F;
    float paint_alpha_scale_y = 1.F, paint_stencil_height = 0.F;
    bool workspace_brush_image_open = false;
    void load_brush_image_file(const std::filesystem::path &path,
                               bool stencil);
    void sync_sculpt_image_masks();
    void sync_paint_brush_images();
    // Per-dab jitter: scatter (of the radius), size, and a random turn of
    // the alpha. Seeded by the dab's index in the session, so the coverage
    // pass and the dab pass agree.
    float paint_scatter = 0.F;
    float paint_size_jitter = 0.F;
    bool paint_random_turn = false;
    // Brush dynamics (dcc/brush_dynamics.hpp): what pen pressure drives and
    // how, and per-dab variation of opacity, angle and colour, and dabs per
    // spacing step.
    dcc::BrushDynamics paint_dynamics{};
    std::uint64_t paint_dab_serial = 0;
    // The material browser (viewport_browser.cpp), Ctrl+E in paint mode.
    struct BrowserEntry {
        std::filesystem::path path;
        bool smart{};
        std::string name;
    };
    struct BrowserCell {
        std::size_t index{};
        float x{}, y{};
    };
    struct BrowserLayout {
        float x{}, y{}, w{}, h{};
        float materials_y{}, smart_y{}, save_y{};
        int columns{5};
        // The close button, at the title bar's right end.
        std::array<float, 4> close{};
        std::vector<BrowserCell> cells;
    };
    bool browser_open = false;
    bool browser_stale = true;
    GLuint browser_atlas{};
    int browser_atlas_rows = 1;
    std::vector<BrowserEntry> browser_entries;
    // Thumbnails render in the background (and come from a disk cache when
    // they can); until they land the cells show placeholders.
    struct BrowserAtlas {
        int size{}, width{}, height{};
        std::vector<std::uint8_t> rgba;
        std::vector<std::string> names;
    };
    std::future<BrowserAtlas> browser_pending;
    int browser_thumb_size = 0;
    float browser_scroll = 0.F;
    void rebuild_browser();
    void collect_browser();
    BrowserLayout browser_layout();
    void draw_browser(std::vector<UiVertex> &ui);
    bool browser_press(float px, float py);
    // Scrolls the browser when the pointer is over it; false otherwise.
    bool browser_wheel(float px, float py, float amount);
    // The stamp library panel (viewport_stamp_browser.cpp): open from the
    // Stamp tool, it narrows by folder chip and typed search and picks with
    // a click. Its atlas holds the stamps last shown, by file.
    struct StampBrowserChip {
        std::string folder;
        float x{}, y{}, w{};
    };
    struct StampBrowserLayout {
        float x{}, y{}, w{}, h{};
        float title_y{}, search_y{}, grid_top{}, credit_y{}, footer_y{};
        std::vector<StampBrowserChip> chips;
        std::vector<BrowserCell> cells;
    };
    bool stamp_browser_open = false;
    bool stamp_browser_stale = true;
    std::string stamp_browser_search;
    std::string stamp_browser_folder;
    float stamp_browser_scroll = 0.F;
    GLuint stamp_browser_atlas{};
    int stamp_browser_atlas_rows = 1;
    int stamp_browser_thumb_size = 0;
    std::vector<std::filesystem::path> stamp_browser_atlas_paths;
    std::vector<std::filesystem::path> stamp_browser_building;
    std::future<BrowserAtlas> stamp_browser_pending;
    [[nodiscard]] std::vector<std::size_t> stamp_browser_shown();
    void open_stamp_browser(bool open);
    void rebuild_stamp_browser();
    void collect_stamp_browser();
    StampBrowserLayout stamp_browser_layout();
    void draw_stamp_browser(std::vector<UiVertex> &ui);
    // Takes the event when the panel is open and it is the panel's: typing,
    // its keys, the wheel over it, a press on or off it.
    bool stamp_browser_event(const SDL_Event &event);
    // The alpha library (viewport_alpha_browser.cpp): every brush image
    // (PNG, JPEG, PSD, TGA, BMP) under the folders added to it, as
    // thumbnails drawn here -- the system's file dialog shows none for PSD
    // -- with folder chips and type-to-search; a click loads one as the
    // alpha or the stencil. Thumbnails are drawn on a worker, appear as
    // each is done, and are cached on disk.
    struct AlphaEntry {
        std::string name;
        std::string folder; // its root's name, then the path below it
        std::filesystem::path path;
    };
    std::vector<std::filesystem::path> alpha_roots;
    bool alpha_roots_loaded = false;
    // Names of the added roots that Remove may take away (not a default
    // folder), found at each rescan so drawing never touches the disk.
    std::vector<std::string> alpha_removable_roots;
    std::vector<AlphaEntry> alpha_entries;
    bool alpha_browser_open = false;
    bool alpha_browser_stale = true;
    // A click loads the image as the stencil (else as the alpha).
    bool alpha_browser_stencil = false;
    std::string alpha_browser_search;
    std::string alpha_browser_folder;
    float alpha_browser_scroll = 0.F;
    GLuint alpha_browser_atlas{};
    int alpha_browser_atlas_rows = 1;
    int alpha_browser_thumb_size = 0;
    std::vector<std::filesystem::path> alpha_browser_atlas_paths;
    std::size_t alpha_browser_uploaded = 0;
    struct AlphaThumbJob;
    std::shared_ptr<AlphaThumbJob> alpha_browser_job;
    void load_alpha_roots();
    void save_alpha_roots() const;
    void add_alpha_root(const std::filesystem::path &folder);
    void remove_alpha_root(const std::string &name);
    void rescan_alpha_library();
    [[nodiscard]] std::vector<std::size_t> alpha_browser_shown();
    void open_alpha_browser(bool open, bool stencil = false);
    void rebuild_alpha_browser();
    void collect_alpha_browser();
    StampBrowserLayout alpha_browser_layout();
    void draw_alpha_browser(std::vector<UiVertex> &ui);
    bool alpha_browser_event(const SDL_Event &event);
    // The brush material library (viewport_material_library.cpp): the
    // materials as a folding category tree under Favourites and Recent,
    // type-to-search over names, categories, uses and tags, and a card on
    // hover with the material's channels and what it is for. A click
    // applies one and leaves the panel open to try the next.
    bool material_library_open = false;
    std::string material_library_search;
    float material_library_scroll = 0.F;
    // Tree folders whose open/closed state differs from the default
    // (Favourites and Recent start open, categories closed).
    std::vector<std::string> material_library_toggled;
    // Favourite and recently applied materials, by name, newest first;
    // kept in material_marks.txt beside the other settings.
    std::vector<std::string> material_favourites, material_recent;
    bool material_marks_loaded = false;
    float material_library_mx = -1e6F, material_library_my = -1e6F;
    struct MaterialLibraryRow {
        bool heading{};
        std::string path; // a heading's folder path
        std::string label;
        int index = -1; // a material row's brush_materials index
        int smart = -1; // a smart material row's smart_entries index
        int depth = 0;
        std::size_t count = 0; // a heading's materials
        bool open = false;
        float y{}, h{};
    };
    struct MaterialLibraryLayout {
        float x{}, y{}, w{}, h{};
        float title_y{}, search_y{}, list_top{}, list_bottom{}, footer_y{};
        // Re-apply's button, above Import's; negative when there is none.
        float reapply_y{-1.F};
        std::vector<MaterialLibraryRow> rows;
    };
    void open_material_library(bool open);
    void load_material_marks();
    void save_material_marks() const;
    void note_recent_material(const std::string &name);
    void toggle_favourite_material(const std::string &name);
    [[nodiscard]] bool
    material_library_folder_open(const std::string &path) const;
    MaterialLibraryLayout material_library_layout();
    void draw_material_library(std::vector<UiVertex> &ui);
    bool material_library_event(const SDL_Event &event);
    void begin_paint(int object);
    void undo_paint(bool redo);
    dcc::PaintedLayer read_painted_layer(const PaintLayer &layer);
    dcc::Scene snapshot_project_scene();
    void publish_painted_material();
    bool save_painted();
    dcc::Project write_project(const std::filesystem::path &path,
                               const std::string &title, bool bind_paint);
    // write_project in halves: the GPU readback and the copy out of the
    // session on the main thread, then the compaction and write, which
    // touch nothing but `project` and may run on any thread.
    std::optional<dcc::PaintedTextureSet> read_paint_session();
    dcc::Project
    snapshot_project(std::optional<dcc::PaintedTextureSet> session,
                     bool bind_paint, bool &textures_changed);
    static void write_snapshot(const std::filesystem::path &path,
                               dcc::Project &project, LoadState *state);
    // Session recording (src/viewport_record.cpp, dcc/session_record.hpp):
    // F10 toggles it; sessions go beside the project in <name>.formwright-rec.
    struct RecSample {
        double t{};
        float x{}, y{}, pressure{1.F}, tilt_x{}, tilt_y{};
        bool press{}, release{};
    };
    std::unique_ptr<dcc::rec::SessionLog> rec_log;
    // Counts strokes begun, so a stroke that starts and ends within one frame
    // (a tap; a fast pen) is still seen.
    std::uint64_t stroke_serial = 0, rec_serial_seen = 0;
    std::chrono::steady_clock::time_point rec_start{};
    std::size_t rec_strokes = 0;
    bool rec_stroke = false;
    double rec_stroke_t0 = 0.0;
    std::string rec_stroke_kind, rec_stroke_mode, rec_stroke_object;
    dcc::rec::Json rec_stroke_brush, rec_stroke_camera;
    std::vector<RecSample> rec_samples, rec_frame_samples;
    std::string rec_camera_last, rec_mode_last;
    double rec_camera_t = 0.0;
    std::set<int> rec_selection_last;
    std::filesystem::path recording_dir() const;
    double rec_now() const;
    std::string rec_mode() const;
    dcc::rec::Json rec_camera() const;
    dcc::rec::Json rec_brush() const;
    // The library material or texture set voxel_pattern numbers, by file
    // name ("" for none), and back: a session names its pattern so it still
    // finds it once the library has grown.
    [[nodiscard]] std::string voxel_pattern_name() const;
    [[nodiscard]] int voxel_pattern_by_name(const std::string &name) const;
    // What a voxel stroke paints and how a tube is shaped, beyond the brush
    // itself: the paint channels, the library pattern, relief and detail,
    // and the tube's switches. Each voxel stroke records it, so a session
    // replays with the material that was picked at the time.
    struct VoxelLook {
        int pattern{}, detail{}, material_index{-1};
        float pattern_size{}, pattern_relief{}, detail_depth{}, detail_size{},
            paint_depth{};
        bool pattern_height{}, paint_clay{}, paint_surface{}, relief_erase{},
            tube_subtract{}, tube_taper{};
    };
    [[nodiscard]] VoxelLook voxel_look() const;
    void set_voxel_look(const VoxelLook &look);
    void toggle_recording();
    void record_input(const SDL_Event &event);
    void record_frame();
    void finish_recorded_stroke();
    void record_view_changes();
    void record_action(std::string_view what);
    // Replay (src/viewport_replay.cpp): Shift+F10, Ctrl+Shift+F10 at 8x.
    struct ReplayStroke {
        double t{}, duration{};
        std::string mode, object;
        dcc::rec::Value brush, camera;
        std::vector<std::array<float, 6>>
            samples; // t x y pressure tilt_x tilt_y
    };
    struct Replay {
        std::vector<ReplayStroke> strokes;
        bool by_agent = false; // the contribution log's author
        std::size_t next = 0, sample = 0, replayed = 0, skipped = 0,
                    missing_patterns = 0;
        enum class Phase {
            between,
            pushing,
            finishing
        } phase = Phase::between;
        double phase_start = 0.0, last_end = 0.0, speed = 1.0;
        dcc::Vec3 saved_target{};
        float saved_yaw{}, saved_pitch{}, saved_distance{}, saved_view_half{};
        bool saved_ortho{};
        dcc::SurfaceBrush saved_surface_brush{};
        dcc::SculptBrush saved_sculpt_brush{};
        bool saved_sculpt_invert{};
        SculptTool saved_sculpt_tool{};
        SculptStroke saved_sculpt_stroke_mode{};
        float saved_brush_radius{}, saved_brush_hardness{},
            saved_brush_opacity{}, saved_brush_spacing{};
        std::size_t saved_paint_channel{};
        std::array<bool, kChannelCount> saved_channel_armed{};
        std::array<dcc::ColorHsv, kChannelCount> saved_channel_hsv{};
        std::array<float, kChannelCount> saved_channel_scalar{};
        VoxelLook saved_voxel_look{};
    };
    std::unique_ptr<Replay> replay;
    std::deque<std::array<float, 3>> replay_pen;
    std::uint32_t replay_pen_event = 0;
    void start_replay(bool fast);
    // Starts r: saves the sculptor's view and brush, which stop_replay
    // restores. `from` names where the strokes came from.
    void begin_replay(std::unique_ptr<Replay> r, double speed,
                      const std::string &from);
    void stop_replay(const std::string &why);
    void replay_frame();
    void apply_replay_pen();
    void apply_replay_stroke(const ReplayStroke &s);
    std::pair<float, float> replay_window_point(const ReplayStroke &s, float x,
                                                float y);
    std::string replay_object_name() const;
    // Whether a sculpt stroke starting now subtracts: the switch, or during a
    // replay the stroke's recorded inversion, since the switch is off then.
    bool replay_ctrl = false;
    bool stroke_invert() const {
        return replay ? sculpt_invert != replay_ctrl : sculpt_invert;
    }
    void save_as();
    static std::filesystem::path default_project_folder();
    // Writes the scene as glTF, with viewport moves, paint and deletions.
    void export_scene_gltf();
    void refresh_window_title();
    void load_sculpt_alpha_file();
    void load_sculpt_stencil_file();
    // Alt+G/R/S on a loaded stencil: move, turn or scale it with the mouse.
    void begin_stencil_transform(SDL_Keycode key);
    void bind_sculpt_stencil();
    void update_stencil_projection();
    void update_stencil_transform(int mx, int my);
    void export_painted();
    // Export Textures on its worker: the layers are read back from the GPU
    // first (that must happen here), then flattened, encoded and written
    // off the UI thread with a progress bar.
    struct ExportJob {
        std::future<std::vector<dcc::ExportedTexture>> result;
        std::shared_ptr<std::atomic<float>> progress;
        std::string preset;
        std::uint32_t resolution = 0;
        std::uint64_t started = 0;
    } export_job;
    void poll_export();
    void draw_job_progress(std::vector<UiVertex> &ui, int width, int height);
    void load_painted();
    [[nodiscard]] const dcc::PaintedTextureSet *
    painted_set_for(const dcc::Project &project, int object) const;
    bool restore_painted(const dcc::PaintedTextureSet &set);
    // Other objects the open paint stack shows on (a shared material).
    std::vector<std::string> paint_shared;
    // viewport_sculpt.cpp
    std::pair<float, float> sculpt_radius_limits();
    std::pair<float, float> surface_radius_limits();
    bool export_sculpt();
    void delete_sculpt_chunk(SculptGpuChunk &chunk);
    void upload_sculpt_mesh();
    void delete_surface_gpu();
    void upload_surface_mesh();
    void ensure_sculpt_channels();
    void end_sculpt_stroke();
    void sculpt_dab_at(int mx, int my);
    [[nodiscard]] std::optional<dcc::Vec3>
    tube_plane_point(dcc::Vec3 origin, dcc::Vec3 direction) const;
    void tube_step(dcc::Vec3 point, float pressure);
    // Line and spline: begin_stroke_path opens one on the plane through the
    // first hit, apply_stroke_path lays it, cancel_stroke_path throws it away.
    bool begin_stroke_path(int mx, int my);
    void update_stroke_path(int mx, int my);
    void apply_stroke_path();
    void cancel_stroke_path();
    [[nodiscard]] std::optional<dcc::Vec3> stroke_plane_point_at(int mx,
                                                                 int my);
    void advance_tube();
    [[nodiscard]] float tube_sizing_pressure(float pressure) const;
    void flush_tube();
    void follow_tube_trail(float dt);
    void update_stamp(int mx, int my);
    // Past the largest stamp the clay previews live (stamp_preview_max), only
    // its outline shows, with a warning, until it is applied or shrunk.
    [[nodiscard]] bool stamp_outline_only(const dcc::ShapeStamp &stamp) const;
    bool stamp_outline_active = false;
    void update_height_stamp(int mx, int my, bool now);
    void end_height_stamp(bool keep);
    // With `regions`, also the object's face sets and hidden triangles,
    // triangle for triangle with the mesh.
    std::optional<dcc::Mesh>
    sculpt_mesh_for_cursor(dcc::SurfaceRegions *regions = nullptr);
    [[nodiscard]] std::optional<dcc::Mesh>
    world_mesh_of(int object, dcc::SurfaceRegions *regions = nullptr);
    // Join (Ctrl+J): the other selected meshes into the active one, as they
    // are (each its own face set), or as voxels -- their union, or the
    // active one with the others carved out of it -- then the others go.
    enum class JoinMode : std::uint8_t { mesh, voxel_union, voxel_carve };
    void join_selected(JoinMode mode);
    // Blender's Apply Transform: bakes part of each selected mesh's
    // transform into its vertices (UVs, material slots, face sets and voxel
    // paint kept) and leaves the rest on the object, so nothing moves on
    // screen. Children keep their places. One undo step.
    enum class ApplyPart : std::uint8_t {
        all,
        rotation_scale,
        scale,
        location
    };
    void apply_transform(ApplyPart part);
    // Mirror the selection (and what its collections and parents hold)
    // across the plane through the pivot square to `axis` (0 X, 1 Y, 2 Z):
    // each mesh reflected in its own space and re-posed, so it stays a
    // clean transform with its faces outward. `copy` mirrors a duplicate and
    // leaves the original. One undo step either way.
    void mirror_selection(int axis, bool copy);
    // The pivot Mirror reflects about: the world origin, or the centre of
    // the selection's bounds.
    bool mirror_about_origin = false;
    std::vector<WorkspaceControl> workspace_menu_mirror();
    std::optional<dcc::SparseVoxelVolume> sculpt_volume_for_cursor();
    bool commit_sculpt_to_scene();
    bool
    replace_object_mesh(int object, const dcc::Mesh &mesh,
                        std::span<const dcc::PreviewVertexMaterial> carried,
                        dcc::SurfaceRegions regions);
    void sculpt_key(SDL_Keycode key, bool ctrl, bool shift, bool alt = false);
    void begin_pose_transform(PoseXf operation, int axis = -1);
    void update_pose_transform(int mx, int my);
    void finish_pose_transform(bool keep);
    PoseXf pose_handle_at(float px, float py, int &axis);
    void finish_gesture(bool keep);
    void gesture_press(float x, float y, bool ctrl);
    void gesture_motion(float x, float y);
    bool gesture_key(SDL_Keycode key, bool shift);
    [[nodiscard]] std::string gesture_name() const;
    void step_gesture_shape();
    std::optional<std::uint32_t> face_set_under_pointer();
    void face_set_key(SDL_Keycode key, bool ctrl, bool shift, bool alt);
    void step_mesh_filter();
    void step_auto_mask();
    [[nodiscard]] std::string auto_mask_label() const;
    [[nodiscard]] std::string radial_label() const;
    void filter_press(float x);
    void filter_motion(float x);
    void finish_filter_drag(bool keep);
    bool filter_key(SDL_Keycode key);
    // viewport_confirm.cpp
    void request_exit(std::filesystem::path open_path = {});
    void confirm_advance();
    void confirm_choose(int button);
    bool confirm_event(const SDL_Event &event);
    void draw_confirm(std::vector<UiVertex> &ui);
    // The welcome card (src/viewport_welcome.cpp).
    enum class WelcomeAction { tour, sculpt, open, recent, close, never };
    struct WelcomeRow {
        std::string title, detail;
        WelcomeAction action{};
        std::filesystem::path path;
    };
    struct WelcomeLayout {
        float x{}, y{}, w{}, h{}, hint_y{};
        std::vector<float> row_y, row_h;
    };
    bool welcome_open = false;
    int welcome_focus = 0;
    int welcome_hover = -1;
    std::vector<std::filesystem::path> recent_files;
    void load_recent_files();
    void remember_recent(const std::filesystem::path &file);
    void open_welcome();
    [[nodiscard]] std::vector<WelcomeRow> welcome_rows() const;
    WelcomeLayout welcome_layout();
    int welcome_row_at(float px, float py);
    void welcome_choose(int index);
    bool welcome_event(const SDL_Event &event);
    void draw_welcome(std::vector<UiVertex> &ui);
    // Simple interface and the quick-start tutorial
    // (src/viewport_onboarding.cpp).
    bool simple_ui = false;
    void load_simple_ui();
    void set_simple_ui(bool on);
    int tutorial_step = -1; // -1: off; one past the last: finished
    int tutorial_hover = -1;
    float tutorial_yaw0{}, tutorial_pitch0{};
    int tutorial_strokes = 0;
    bool tutorial_was_stroking = false;
    std::uint64_t tutorial_paint0 = 0;
    int tutorial_objects0 = 0;
    std::array<bool, kChannelCount> tutorial_armed0{};
    bool paint_armed_seen = false;
    struct TutorialLayout {
        float x{}, y{}, w{}, h{}, button_y{};
        float skip_x{}, skip_w{}, end_x{}, end_w{};
        std::vector<std::string> lines;
    };
    void start_tutorial();
    void tutorial_enter(int step);
    void tutorial_tick();
    TutorialLayout tutorial_layout();
    bool tutorial_event(const SDL_Event &event);
    void draw_tutorial(std::vector<UiVertex> &ui);
    [[nodiscard]] ConfirmLayout confirm_layout();
    [[nodiscard]] int confirm_button_at(float px, float py);
    [[nodiscard]] const char *confirm_button_label(int button) const;
    // viewport_path_trace.cpp: F12 path traces the current view into a
    // window-filling render view. The job owns copies of everything it reads
    // and its worker thread; resetting the pointer cancels and joins it.
    std::shared_ptr<PathRenderJob> path_render;
    bool render_view_open = false;
    GLuint render_view_texture = 0;
    std::uint64_t render_view_revision = 0;
    // Save results stay visible inside F12, which covers ordinary toasts.
    std::string render_save_message, render_save_path;
    bool render_save_error = false;
    dcc::RenderOutputMenu render_output_menu;
    bool render_output_menu_event(const SDL_Event &event);
    void select_render_output(int mode);
    void draw_render_output_menu(std::vector<UiVertex> &ui, int width,
                                 int height);
    bool render_view_event(const SDL_Event &event);
    void open_render_view();
    // Shows the last render again as it was left: no new samples.
    void reopen_render_view();
    void close_render_view();
    // Where the render view's image area ends: the window's foot, or the
    // compositor editor's top while it is open under the render.
    [[nodiscard]] float render_view_bottom(float height) const;
    // The compositor's view of one node: a Viewer fed by it, shown.
    void view_compositor_node(std::size_t index);
    void save_render_view();
    void update_render_view();
    void draw_render_view(std::vector<UiVertex> &ui, int width, int height);
    // Path Traced shading: a worker traces the live view at reduced resolution
    // and the frame shows its latest image under the overlays.
    std::shared_ptr<LiveTraceJob> live_trace;
    GLuint live_trace_texture = 0;
    std::uint64_t live_trace_revision = 0;
    bool live_trace_shown = false;
    std::uint64_t live_scene_posted = 0;
    std::uint64_t live_view_posted = 0;
    // While the camera moves the live trace restarts every frame, so it
    // traces at a lower resolution, one pass a frame, until the view has
    // been still for a moment (Blender's navigation resolution).
    std::uint64_t live_camera_seen = 0;
    std::uint64_t live_camera_moved_ticks = 0;
    bool live_navigating = false;
    std::uint32_t live_capture_ticks = 0;
    std::uint64_t live_paint_epoch = 0;
    bool live_stroke_was_active = false;
    std::uint32_t live_samples = 0;
    std::string live_trace_error;
    // How traced images are shown: tone map, exposure and denoiser. Applied
    // when a film is resolved, so changing them never restarts a trace. The
    // Render Settings menu (Shift+F12) edits them; see render_setting_label.
    dcc::TraceToneMap trace_tone_map = dcc::TraceToneMap::agx;
    float trace_exposure = 0.F;
    // The viewport starts unfiltered; a final render uses OpenImageDenoise.
    dcc::TraceDenoiser viewport_denoiser = dcc::TraceDenoiser::off;
    dcc::TraceDenoiser render_denoiser = dcc::TraceDenoiser::oidn;
    float denoise_strength = 1.F;
    // Path Traced shading stops refining at this many samples per pixel.
    std::uint32_t viewport_samples = 10;
    // Auto=0, divisors 1..4, or an aspect-preserving 1080p cap=5.
    int viewport_resolution = 5;
    [[nodiscard]] int live_divisor(int width, int height) const;
    // The World (Render Settings; src/viewport_world.cpp): what lights
    // Rendered and Path Traced shading besides the scene's own lights.
    // Material shading keeps the studio sky, as Blender's Material Preview
    // keeps its own HDRI. Automatic uses the sky only for a scene without
    // lights; Scene colour is the scene's ambient (a Blender world colour).
    enum class WorldSource : std::uint8_t {
        automatic,
        sky,
        hdri,
        scene_colour,
        off,
        // Never stored: Auto resolves to it while the project has a world
        // graph beside it (<project>.world.json).
        graph
    };
    WorldSource world_source = WorldSource::automatic;
    // The world graph beside the project, read again whenever the file
    // changes; what was wrong with it, when it would not parse.
    std::shared_ptr<const dcc::world::Graph> world_graph;
    std::string world_graph_error;
    std::filesystem::file_time_type world_graph_stamp{};
    std::uint32_t world_graph_checked = 0;
    [[nodiscard]] std::filesystem::path world_graph_path() const;
    void watch_world_graph();
    // The node editor panel (viewport_node_editor.cpp), one for the world,
    // the compositor and a material's surface: the graph's document,
    // drawn as Blender's node editor draws a node tree, on a canvas under
    // the view, and applied live.
    struct NodeEditor {
        // What a held mouse button is doing.
        enum class Drag : std::uint8_t {
            none,
            pan,
            node,
            link,
            field,
            ramp,
            curve,
            picker,
            resize,
            box,     // a box select
            cut,     // Ctrl+right drag, cutting the links it crosses
            reroute, // Shift+right drag, a reroute on each link crossed
            frame    // a frame and its nodes
        };
        // The popup menu that is open, if any.
        enum class Menu : std::uint8_t { none, choice, add, preset };
        bool open = false, maximized = false, frame = false;
        dcc::json::Value doc;
        std::string good, error; // the last document the graph took
        std::vector<std::string> undo, redo;
        std::vector<std::filesystem::path> presets;
        int preset = -1;
        std::uint64_t dirty_at = 0;
        bool graph_changed = false; // more than the nodes' places, unsaved
        // The canvas: where it looks and how close, and the editor's share
        // of the window's height.
        float pan_x = 0.F, pan_y = 0.F, zoom = 1.F, share = 0.45F;
        int width = 0, height = 0;
        float mouse_x = 0.F, mouse_y = 0.F, press_x = 0.F, press_y = 0.F;
        int selected = -1, ramp_stop = 0;
        // A curve widget's channel (C R G B) and point, as its tabs and
        // clicks pick them; the box of the one being dragged on screen, and
        // whether the press added the point it drags.
        int curve_channel = 0, curve_point = 0;
        std::array<float, 4> curve_box{};
        bool curve_added = false;
        // B armed a box select for the next drag; what a grab or a drag
        // moves and where each started; the frame clicked; a cut's or a
        // reroute's path on screen.
        bool box_armed = false;
        std::vector<std::pair<std::string, std::array<float, 2>>> grab;
        std::string frame_pick;
        std::vector<std::array<float, 2>> trail;
        // The Add menu's search as typed, the result Enter adds, and
        // whether the next typed text is the key that opened the menu.
        std::string search;
        int search_pick = 0;
        bool search_swallow = false;
        // A press on a node already selected keeps the selection, so a
        // drag moves them all; released without a drag, it selects that
        // node alone.
        bool narrow = false;
        // Shift+click adds nodes to the selection, the active one
        // (`selected`) among them; Ctrl+G groups them.
        std::vector<std::size_t> picked;
        // The groups entered with Tab, outermost first: the canvas shows
        // the last one's nodes. Empty is the world's own.
        std::vector<std::string> path;
        Drag drag = Drag::none;
        // moved: the drag has gone past a click; detached: a link was taken
        // off an input; reverse: a link is drawn from an input; grabbing: a
        // node follows the mouse until a click (G, or one just added).
        bool moved = false, detached = false, reverse = false;
        bool grabbing = false;
        std::array<float, 2> start{}; // what the drag started from
        std::size_t link_from = 0;
        std::string link_output; // which of link_from's outputs
        // The parameter a field, swatch, picker, menu or drag is about.
        std::size_t node = 0;
        std::string key;
        int stop = -1;
        int axis = -1; // a vector field's component, or -1
        bool typing = false, fresh = false, typing_text = false;
        std::string entry;
        Menu menu = Menu::none;
        float menu_x = 0.F, menu_y = 0.F;
        int category = -1;
        bool picking = false;
        dcc::HsvEditor picker_color;
        float picker_x = 0.F, picker_y = 0.F;
        int channel = 0;
        // The tooltip: what the mouse rests on and since when; a press
        // hides it until the mouse moves to something else.
        std::string tip;
        std::uint32_t tip_since = 0;
        bool tip_hidden = false;
        dcc::json::Value *nodes();
        // The object holding the nodes on the canvas and their "layout":
        // the document, or the group entered.
        dcc::json::Value *scope();
        // Which graph the panel shows.
        NodeEditorKind kind = NodeEditorKind::world;
        int material = -1;
        std::uint64_t bake_at = 0; // when a full-size bake is due, or 0
        std::uint32_t bake_size = 1024;
    } node_editor;
    // The Shading workspace (viewport_node_editor.cpp), Blender's: Material
    // Preview over the active material's Shader Editor.
    bool shading_workspace = false;
    int shading_before = 0; // a Shade to go back to
    dcc::Vec3 shading_view_shift{};
    void shift_shading_view(float share);
    // The Material tab and the Principled BSDF are one set of values.
    [[nodiscard]] bool surface_driven(const std::string &label);
    void surface_take_material();
    // Material name to its surface graph, kept in <project>.shading.json;
    // which project they were read from; the textures bakes made.
    std::map<std::string, std::string> surface_docs;
    std::filesystem::path surface_docs_from;
    std::set<std::int32_t> surface_baked;
    std::optional<dcc::surface::Graph> surface_graph;
    [[nodiscard]] std::filesystem::path surface_docs_path() const;
    void read_surface_docs();
    void write_surface_docs();
    void enter_shading_workspace();
    void leave_shading_workspace();
    void toggle_flat_ui();
    void sync_shading_workspace();
    void load_surface_doc(int material);
    void bake_surface(std::uint32_t size);
    // The full-size bake, on its own thread so the UI keeps going; a new edit
    // cancels it. Previews are small, once a frame, sized to stay quick.
    struct SurfaceJob {
        std::future<dcc::surface::Bake> result;
        std::shared_ptr<std::atomic<bool>> cancel;
    } surface_job;
    std::uint32_t surface_preview_size = 256;
    bool surface_preview_due = false, surface_textures_stale = false;
    void start_surface_bake();
    void poll_surface_bake();
    void finish_surface_bake();
    void surface_baked_into(const std::vector<std::int32_t> &changed,
                            std::size_t textures_before);
    // The file the node editor edits: the world graph or the compositor.
    [[nodiscard]] std::filesystem::path node_editor_path() const;
    void switch_node_editor(NodeEditorKind kind);
    void toggle_node_editor();
    bool apply_node_doc();
    void remember_node_doc();
    void step_node_history(bool back);
    void flush_node_editor();
    void store_node_layout();
    void add_node(const std::string &type);
    void place_node(const std::string &base, dcc::json::Value node);
    void delete_node(bool reconnect = false);
    void grab_node();
    void restore_node_grab();
    void duplicate_nodes();
    void flag_nodes(const char *flag);
    void frame_node_selection();
    void finish_node_box(float x, float y);
    void finish_node_trail(bool reroute);
    void open_node_add_menu(float x, float y, bool from_key);
    void node_search_key(int key);
    void enter_node_group(bool in);
    void make_node_group();
    void ungroup_node();
    void load_node_preset(int index);
    void reset_node_field();
    void commit_node_entry();
    bool node_editor_key(int key, bool shift, bool ctrl);
    void node_typing_key(int key);
    void node_key(int key);
    bool node_editor_mouse(const SDL_Event &event, int width, int height);
    void node_press(float x, float y, int button);
    void press_node_item(const NodeItem &item);
    void detach_node_link(const NodeItem &item);
    void press_node_ramp(const NodeItem &bar);
    void edit_node_ramp(std::size_t n, bool add);
    void press_node_curve(const NodeItem &box);
    void delete_node_curve_point(const NodeItem &button);
    void drag_node_curve(float x, float y);
    void node_motion(float x, float y);
    void drag_node_value(float x);
    void set_node_picker(float x, float y);
    void node_release(float x, float y);
    void finish_node_link(float x, float y);
    bool connect_node_sockets(std::size_t from, std::string out,
                              std::size_t into, std::string key);
    bool node_popup_press(float x, float y);
    void choose_node_menu(int index);
    void node_bar_press(float x, float top);
    void draw_node_editor(int width, int height);
    void draw_node_bar(std::vector<UiVertex> &ui, float top, float width);
    // Sockets and fields on screen, so the agent can use them by real input.
    [[nodiscard]] std::string node_items_json();
    [[nodiscard]] std::string node_picker_json();
    // The world graph drawn per pixel behind Rendered shading
    // (viewport_sky.cpp), rebuilt whenever the graph is.
    struct WorldSky {
        std::shared_ptr<const dcc::world::Graph> graph;
        GLuint program = 0, bake = 0, vao = 0, perm = 0;
        std::vector<GLuint> baked;
        std::string error;
        // What the program was built from, and the values it reads.
        std::string source;
        std::vector<float> values, perm_data;
        // The marched image, redrawn only when the view or World changes:
        // small while it moves, larger once settled.
        GLuint fbo = 0, tex = 0, show = 0;
        std::array<int, 2> size{};
        std::uint64_t key = 0;
        bool settled = true;
    } world_sky;
    bool build_world_sky();
    void release_world_sky();
    void bind_world_sky(GLuint program);
    // The graph's panorama from the GPU; empty when it has no shader.
    // `camera`: as camera rays see it, not as it lights.
    std::vector<float> bake_world_sky(std::uint32_t width,
                                      std::uint32_t height,
                                      bool camera = false,
                                      const dcc::TraceCamera *view = nullptr);
    std::shared_ptr<const dcc::TraceEnvironment>
    camera_world_sky(const dcc::TraceCamera &camera, std::uint32_t width,
                     std::uint32_t height);
    void draw_world_sky(int width, int height, dcc::Vec3 eye,
                        dcc::Vec3 look_at, bool orthographic);
    void march_world_sky(std::array<int, 2> size, dcc::Vec3 eye,
                         dcc::Vec3 look_at, bool orthographic, int width,
                         int height);
    std::filesystem::path world_hdri;
    std::shared_ptr<const dcc::EnvironmentImage> world_image;
    float world_strength = 1.F;
    // Multiplies every material's subsurface radius (Render Settings).
    float subsurface_scale = 1.F;
    float world_rotation = 0.F;    // degrees about the vertical
    bool world_background = false; // traced images show the world behind
    std::uint64_t world_revision = 1;
    struct WorldCache {
        std::uint64_t revision{};
        std::uint32_t width{}, height{};
        bool camera{};
        std::shared_ptr<const std::vector<float>> rgb;
    };
    std::array<WorldCache, 4> world_cache{};
    Environment world_env{};
    std::array<float, 27> world_probe{};
    std::uint64_t world_env_built = 0;
    [[nodiscard]] WorldSource resolved_world() const;
    // The world as an equirect of width x height, or null for none.
    // `camera`: the world graph as camera rays see it, behind the scene,
    // which its Light Path can tell from the light it casts.
    [[nodiscard]] std::shared_ptr<const std::vector<float>>
    world_equirect(std::uint32_t width, std::uint32_t height,
                   bool camera = false);
    [[nodiscard]] dcc::Vec3 world_ambient() const;
    bool load_world_hdri(const std::filesystem::path &path);
    void sync_world_environment();
    [[nodiscard]] dcc::ProjectWorld project_world() const;
    void apply_project_world(const dcc::ProjectWorld &world,
                             const std::filesystem::path &project);
    static constexpr int kRenderSettingCount = dcc::kRenderSettingCount;
    dcc::RenderMenu render_menu;
    std::uint32_t render_samples = dcc::kDefaultRenderSamples;
    bool render_settings_key(SDL_Keycode key, bool shift);
    bool render_settings_mouse(const SDL_Event &event);
    void draw_render_settings(std::vector<UiVertex> &ui, int width,
                              int height);
    // What F12 renders through and at what size, as Blender's Output
    // properties: the camera (-2 the one being viewed through, else the first
    // in the scene, else the view; -1 the view; otherwise that camera
    // object), a size preset (0 the window) and a percentage of it.
    int render_camera = -2;
    int render_size = 2;
    int render_percent = 100;
    dcc::RenderPreferences render_preferences;
    dcc::ColorConfigInfo render_color_info;
    std::shared_ptr<const dcc::ColorProcessor> render_color_processor;
    std::filesystem::path render_preferences_file;
    std::filesystem::file_time_type render_preferences_stamp{};
    std::uint32_t render_preferences_checked{};
    std::string render_preferences_error;
    void watch_render_preferences();
    [[nodiscard]] std::string persist_viewport_preferences();
    [[nodiscard]] std::filesystem::path render_preferences_path() const;
    [[nodiscard]] std::string
    apply_render_preferences(const dcc::RenderPreferences &, bool persist);
    [[nodiscard]] std::string render_output_setting_label(int row) const;
    void adjust_render_output_setting(int row, int direction);
    // Which pass the render view shows, or the compositor's result.
    dcc::TracePass render_pass = dcc::TracePass::combined;
    bool render_composite = true;
    bool render_viewer{};
    int render_aov = -1;
    [[nodiscard]] bool render_passes_available() const;
    std::string render_viewer_node;
    // The compositor node the render shows because it is selected in the
    // editor under it, and which of its outputs; empty for none. Nothing is
    // added to the graph for it. `render_preview_seen` is the selection
    // last followed, so a pick from the Output menu holds until it changes.
    std::string render_preview_node, render_preview_seen;
    std::size_t render_preview_output = 0;
    void follow_compositor_selection();
    void preview_compositor_node(const std::string &name, std::size_t output);
    [[nodiscard]] std::vector<std::string>
    compositor_output_labels(const std::string &node);
    // The compositor editor opens under each F12 render until F4 hides it;
    // one F12 opened is closed with the render.
    bool render_compositor_shown = true, render_opened_compositor = false,
         render_view_opening = false;
    // Every compositor node's output, small, in one atlas: drawn above the
    // nodes while the editor is under the render.
    GLuint compositor_thumb_texture = 0;
    std::uint64_t compositor_thumb_uploaded = 0;
    std::vector<std::string> compositor_thumb_names;
    // The output last chosen for each node, which its preview then shows.
    std::map<std::string, std::size_t> compositor_thumb_outputs;
    std::uint32_t compositor_thumb_w = 0, compositor_thumb_h = 0,
                  compositor_thumb_cols = 1, compositor_thumb_rows = 1;
    bool collect_compositor_thumbs();
    [[nodiscard]] int render_output_mode() const;
    void sync_render_output();
    void save_compositor_outputs();
    // The compositor graph beside the project (<project>.compositor.json),
    // read again whenever the file changes while the render view is up;
    // what was wrong with it, when it would not parse.
    std::shared_ptr<const dcc::composite::Graph> composite_graph;
    std::string composite_error;
    std::filesystem::file_time_type composite_stamp{};
    std::uint32_t composite_checked = 0;
    [[nodiscard]] std::filesystem::path compositor_path() const;
    void watch_compositor();
    // A graph the compositor editor made: the render view shows it now.
    void
    adopt_composite_graph(std::shared_ptr<const dcc::composite::Graph> graph);
    void step_render_view(bool back);
    [[nodiscard]] std::vector<int> scene_camera_objects() const;
    [[nodiscard]] int resolved_render_camera() const;
    [[nodiscard]] std::array<int, 2> render_output_size() const;
    [[nodiscard]] dcc::TraceCamera render_trace_camera();
    // GPU tracing (src/gpu_path_trace.cpp), on by default and dropped for the
    // CPU tracer, with the reason kept, when this GL cannot run it. One tracer
    // serves the live view and one the F12 render.
    bool gpu_tracing = true;
    std::string gpu_error;
    bool gpu_textures_noted = false; // said once that textures were halved
    std::unique_ptr<formwright_gpu::GpuTracer> gpu_live_tracer;
    bool gpu_prewarmed = false; // the session's RTX pipeline build started
    std::unique_ptr<formwright_gpu::GpuTracer> gpu_render_tracer;
    // Resolves the live GPU film on the GPU (src/gpu_trace_resolve.cpp), so a
    // sample is shown without reading the film back. Not used for OIDN, which
    // runs on the CPU, or if its shaders fail to build.
    std::unique_ptr<formwright_gpu::GpuResolve> gpu_resolve;
    bool gpu_resolve_failed = false;
    bool gpu_live_resolve_dirty = false;
    GLuint gpu_live_texture = 0; // owned by gpu_resolve
    bool live_trace_on_gpu = false;
    [[nodiscard]] bool gpu_resolves_live();
    std::uint64_t gpu_live_built = 0;
    std::uint64_t gpu_render_built = 0;
    dcc::TraceCamera gpu_live_camera;
    dcc::TraceSettings gpu_live_settings;
    bool gpu_live_dirty = false;
    std::uint32_t gpu_live_posted_ticks = 0;
    // The film the live job last received from the GPU tracer, by its
    // sample count; kNoFilmPosted when it has none of this film. With the
    // GPU resolving the view itself, nothing is posted, so a switch to a
    // CPU denoiser after the film finished must post it once.
    static constexpr std::uint32_t kNoFilmPosted = ~0U;
    std::uint32_t gpu_live_posted_samples = kNoFilmPosted;
    std::uint32_t gpu_render_posted_ticks = 0;
    std::uint32_t gpu_render_started_ticks = 0;
    bool gpu_render_done = false;
    [[nodiscard]] bool
    ensure_gpu_tracer(std::unique_ptr<formwright_gpu::GpuTracer> &tracer);
    void drop_gpu_tracing(const std::string &reason);
    void advance_gpu_live(int width, int height);
    void advance_gpu_render();
    [[nodiscard]] dcc::TraceDisplay trace_display(bool viewport) const;
    [[nodiscard]] std::string render_setting_label(int row) const;
    void adjust_render_setting(int row, int direction);
    void open_render_settings();
    void publish_trace_display();
    [[nodiscard]] std::shared_ptr<TraceCapture> capture_trace_inputs();
    void capture_paint_maps(TraceCapture &capture);
    [[nodiscard]] dcc::TraceCamera trace_camera() const;
    // A camera's lens on `camera`: its depth of field, aperture shape and,
    // with a focus object, the distance to where that object is now.
    void apply_lens(dcc::TraceCamera &camera,
                    const dcc::PreviewCamera &shot) const;
    [[nodiscard]] std::uint64_t live_scene_key() const;
    [[nodiscard]] bool editing_in_progress() const;
    void sync_live_trace(int width, int height);
    void draw_live_trace(int width, int height);
};

} // namespace formwright_viewport
