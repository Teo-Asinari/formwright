// Replaying a recorded session (src/viewport_record.cpp): Shift+F10 at the
// recorded pace, Ctrl+Shift+F10 eight times faster, Esc stops.
//
// A stroke is not re-applied from its samples by calling brush code: each
// sample is pushed as an ordinary mouse event, preceded by an event that sets
// the pen's pressure and tilt, so the stroke goes through exactly the path a
// hand's did -- picking, spacing, pressure curves, undo. Before each stroke
// the view and brush it was made with are put back; the sculptor's own are
// restored when the replay ends. Strokes made in another mode or on another
// object are skipped: replay does not switch modes.
#include "viewport_app.hpp"

#include <algorithm>
#include <chrono>

namespace formwright_viewport {
namespace {

double seconds_now() {
    return std::chrono::duration<double>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

} // namespace

// The clock replay paces strokes by: wall time, or, while the agent records
// at a fixed rate, the recording's own time, so each saved frame moves a
// stroke on by the same step however long the frame took to draw.
double Viewport::replay_clock() const {
    return frame_capture && capture_fps > 0.0 ? capture_clock : seconds_now();
}

std::string Viewport::replay_object_name() const {
    const int object = sculpt_on ? sculpt_object : paint.object;
    return object >= 0 &&
                   static_cast<std::size_t>(object) < scene.objects.size()
               ? scene.objects[static_cast<std::size_t>(object)].name
               : std::string();
}

void Viewport::start_replay(bool fast) {
    if (replay)
        return;
    welcome_open = false;
    if (rec_log) {
        say_error("Stop recording (F10) before replaying");
        return;
    }
    // FORMWRIGHT_REPLAY names a session without the dialog, for scripted runs.
    const char *scripted = SDL_getenv("FORMWRIGHT_REPLAY");
    const auto path = scripted != nullptr
                          ? std::filesystem::path(scripted)
                          : ask_for_session_file(recording_dir());
    if (path.empty())
        return;
    auto r = std::make_unique<Replay>();
    try {
        for (const auto &line : dcc::rec::read_session_lines(path)) {
            auto event = dcc::rec::parse(line);
            if (event["type"].str() != "stroke")
                continue;
            ReplayStroke s;
            s.t = event["t"].num();
            s.duration = event["duration"].num();
            s.mode = event["mode"].str();
            s.object = event["object"].str();
            s.brush = event["brush"];
            s.camera = event["camera"];
            const auto &samples = event["samples"];
            for (std::size_t i = 0; i < samples.size(); ++i) {
                const auto &p = samples[i];
                s.samples.push_back({static_cast<float>(p[0].num()),
                                     static_cast<float>(p[1].num()),
                                     static_cast<float>(p[2].num()),
                                     static_cast<float>(p[3].num(1.0)),
                                     static_cast<float>(p[4].num()),
                                     static_cast<float>(p[5].num())});
            }
            if (s.samples.size() >= 2)
                r->strokes.push_back(std::move(s));
        }
    } catch (const std::exception &e) {
        say_error(std::string("Cannot read the session: ") + e.what());
        return;
    }
    if (r->strokes.empty()) {
        say_error(path.filename().string() + " has no strokes to replay");
        return;
    }
    begin_replay(std::move(r), fast ? 8.0 : 1.0, path.filename().string());
}

void Viewport::begin_replay(std::unique_ptr<Replay> r, double speed,
                            const std::string &from) {
    r->speed = speed;
    r->phase_start = replay_clock();
    r->saved_target = target;
    r->saved_yaw = yaw;
    r->saved_pitch = pitch;
    r->saved_distance = distance;
    r->saved_ortho = ortho;
    r->saved_view_half = view_half;
    r->saved_surface_brush = surface_brush;
    r->saved_sculpt_brush = sculpt_brush;
    r->saved_sculpt_invert = sculpt_invert;
    r->saved_sculpt_tool = sculpt_tool;
    r->saved_sculpt_stroke_mode = sculpt_stroke_mode;
    r->saved_brush_radius = brush_radius;
    r->saved_brush_hardness = brush_hardness;
    r->saved_brush_opacity = brush_opacity;
    r->saved_brush_spacing = brush_spacing;
    r->saved_paint_channel = paint_channel;
    r->saved_channel_armed = channel_armed;
    r->saved_channel_hsv = channel_hsv;
    r->saved_channel_scalar = channel_scalar;
    r->saved_voxel_look = voxel_look();
    if (replay_pen_event == 0)
        replay_pen_event = SDL_RegisterEvents(1);
    // Scripted strokes while frames are captured are a demo being filmed:
    // neither this note nor the REPLAY badge goes in the footage.
    if (!(r->by_agent && frame_capture))
        say("Replaying " + std::to_string(r->strokes.size()) +
            " stroke(s) from " + from +
            (speed > 1.0 ? " at " + dcc::rec::number(speed) + "x" : "") +
            "   Esc stops");
    replay = std::move(r);
}

void Viewport::stop_replay(const std::string &why) {
    if (!replay)
        return;
    auto &r = *replay;
    // A stroke cut off mid-way still ends, where it had got to.
    if (r.phase == Replay::Phase::pushing && r.sample > 0) {
        const auto &s = r.strokes[r.next];
        const auto &last = s.samples[r.sample - 1];
        const auto [x, y] = replay_window_point(s, last[1], last[2]);
        formwright_sdl::push_replay_mouse(window, SDL_MOUSEBUTTONUP, x, y);
    }
    target = r.saved_target;
    yaw = r.saved_yaw;
    pitch = r.saved_pitch;
    distance = r.saved_distance;
    ortho = r.saved_ortho;
    view_half = r.saved_view_half;
    surface_brush = r.saved_surface_brush;
    sculpt_brush = r.saved_sculpt_brush;
    sculpt_invert = r.saved_sculpt_invert;
    sculpt_tool = r.saved_sculpt_tool;
    sculpt_stroke_mode = r.saved_sculpt_stroke_mode;
    brush_radius = r.saved_brush_radius;
    brush_hardness = r.saved_brush_hardness;
    brush_opacity = r.saved_brush_opacity;
    brush_spacing = r.saved_brush_spacing;
    paint_channel = r.saved_paint_channel;
    channel_armed = r.saved_channel_armed;
    channel_hsv = r.saved_channel_hsv;
    channel_scalar = r.saved_channel_scalar;
    set_voxel_look(r.saved_voxel_look);
    sync_clay_material();
#if FORMWRIGHT_HAS_PEN
    tablet = {};
#endif
    std::string note = why + ": " + std::to_string(r.replayed) + " of " +
                       std::to_string(r.strokes.size()) +
                       " stroke(s) replayed";
    if (r.skipped > 0)
        note += ", " + std::to_string(r.skipped) +
                " skipped (made in another mode or on another object)";
    if (r.missing_patterns > 0)
        note += ", " + std::to_string(r.missing_patterns) +
                " with a pattern this library lacks (painted with the "
                "current one)";
    const bool scripted = r.by_agent;
    replay.reset();
    // A scripted stroke while frames are being captured is a demo being
    // filmed: the agent still reads the note, the footage does not show it.
    if (scripted && frame_capture) {
        agent_log.push_back(note);
        if (agent_log.size() > 20)
            agent_log.pop_front();
        return;
    }
    say(note);
}

// A recorded point, in the logical view it was made in, as a window position
// in this one.
std::pair<float, float> Viewport::replay_window_point(const ReplayStroke &s,
                                                      float x, float y) {
    int lw{}, lh{}, ww{}, wh{};
    drawable_size(lw, lh);
    SDL_GetWindowSize(window, &ww, &wh);
    const float rec_w = static_cast<float>(s.camera["view"][0].num(lw));
    const float rec_h = static_cast<float>(s.camera["view"][1].num(lh));
    const float lx = x * static_cast<float>(lw) / std::max(rec_w, 1.F);
    const float ly = y * static_cast<float>(lh) / std::max(rec_h, 1.F);
    return {lx * static_cast<float>(ww) / static_cast<float>(lw),
            ly * static_cast<float>(wh) / static_cast<float>(lh)};
}

void Viewport::apply_replay_stroke(const ReplayStroke &s) {
    const auto &c = s.camera;
    target = {static_cast<float>(c["target"][0].num()),
              static_cast<float>(c["target"][1].num()),
              static_cast<float>(c["target"][2].num())};
    yaw = static_cast<float>(c["yaw"].num(yaw));
    pitch = static_cast<float>(c["pitch"].num(pitch));
    distance = static_cast<float>(c["distance"].num(distance));
    ortho = c["ortho"].yes(ortho);
    view_half = static_cast<float>(c["view_half"].num(view_half));
    const auto &b = s.brush;
    const auto f = [&](const char *key, float fallback) {
        return static_cast<float>(b[key].num(fallback));
    };
    // The paint channels, where the stroke recorded them; a key it lacks
    // leaves the current value.
    const auto channels = [&] {
        for (std::size_t ch = 0; ch < kChannelCount; ++ch) {
            channel_armed[ch] =
                b["armed"][ch].num(channel_armed[ch] ? 1.0 : 0.0) != 0.0;
            const auto &v = b["channel_values"];
            channel_hsv[ch] = {
                static_cast<float>(v[ch * 4].num(channel_hsv[ch].h)),
                static_cast<float>(v[ch * 4 + 1].num(channel_hsv[ch].s)),
                static_cast<float>(v[ch * 4 + 2].num(channel_hsv[ch].v))};
            channel_scalar[ch] =
                static_cast<float>(v[ch * 4 + 3].num(channel_scalar[ch]));
        }
    };
    if (s.mode == "sculpt_surface") {
        auto &sb = surface_brush;
        sb.mode = static_cast<dcc::SurfaceBrushMode>(
            static_cast<int>(b["mode"].num(static_cast<int>(sb.mode))));
        sb.radius = f("radius", sb.radius);
        sb.strength = f("strength", sb.strength);
        sb.spacing = f("spacing", sb.spacing);
        sb.falloff = static_cast<dcc::SculptFalloff>(
            static_cast<int>(b["falloff"].num(static_cast<int>(sb.falloff))));
        // Stroke start sets the inversion from Ctrl, which replay supplies.
        replay_ctrl = b["invert"].yes(false);
        sb.symmetry_x = b["symmetry_x"].yes(sb.symmetry_x);
        sb.symmetry_y = b["symmetry_y"].yes(sb.symmetry_y);
        sb.symmetry_z = b["symmetry_z"].yes(sb.symmetry_z);
        sb.auto_mask_topology =
            b["auto_mask_topology"].yes(sb.auto_mask_topology);
        sb.jitter = f("jitter", 0.F);
        sb.random_rotation = f("random_rotation", 0.F);
        sb.noise = f("noise", 0.F);
        sb.noise_scale = f("noise_scale", 0.5F);
        sb.auto_mask_cavity = b["auto_mask_cavity"].yes(false);
        sb.auto_mask_cavity_invert = b["auto_mask_cavity_invert"].yes(false);
        sb.auto_mask_boundary = b["auto_mask_boundary"].yes(false);
        sb.auto_mask_front_faces = b["auto_mask_front_faces"].yes(false);
        sb.auto_mask_occlusion = b["auto_mask_occlusion"].yes(false);
        sb.pressure_gamma = f("pressure_gamma", sb.pressure_gamma);
        sb.pressure_size = b["pressure_size"].yes(sb.pressure_size);
        sculpt_invert = false;
    } else if (s.mode == "sculpt_voxel") {
        auto &vb = sculpt_brush;
        vb.mode = static_cast<dcc::SculptBrushMode>(
            static_cast<int>(b["mode"].num(static_cast<int>(vb.mode))));
        vb.radius = f("radius", vb.radius);
        vb.strength = f("strength", vb.strength);
        vb.spacing = f("spacing", vb.spacing);
        vb.falloff = static_cast<dcc::SculptFalloff>(
            static_cast<int>(b["falloff"].num(static_cast<int>(vb.falloff))));
        // Stroke start computes invert = sculpt_invert != Ctrl; with the V
        // toggle off, the recorded inversion is what Ctrl must say.
        replay_ctrl = b["invert"].yes(false);
        vb.symmetry_x = b["symmetry_x"].yes(vb.symmetry_x);
        sculpt_tool = static_cast<SculptTool>(
            static_cast<int>(b["tool"].num(static_cast<int>(sculpt_tool))));
        sculpt_stroke_mode = static_cast<SculptStroke>(static_cast<int>(
            b["stroke_mode"].num(static_cast<int>(sculpt_stroke_mode))));
        sculpt_invert = false;
        // What it paints and the tube's switches. Sessions recorded before
        // these were kept lack them, and paint with the current material.
        channels();
        auto look = voxel_look();
        if (b.has("pattern")) {
            const int pattern = voxel_pattern_by_name(b["pattern"].str());
            if (pattern >= 0)
                look.pattern = pattern;
            else if (replay)
                ++replay->missing_patterns; // kept: the current pattern
        }
        look.pattern_size = f("pattern_size", look.pattern_size);
        look.pattern_relief = f("pattern_relief", look.pattern_relief);
        look.pattern_height = b["pattern_height"].yes(look.pattern_height);
        look.detail = static_cast<int>(b["detail"].num(look.detail));
        look.detail_depth = f("detail_depth", look.detail_depth);
        look.detail_size = f("detail_size", look.detail_size);
        look.paint_clay = b["paint_clay"].yes(look.paint_clay);
        look.paint_surface = b["paint_surface"].yes(look.paint_surface);
        look.paint_depth = f("paint_depth", look.paint_depth);
        look.relief_erase = b["relief_erase"].yes(look.relief_erase);
        look.tube_subtract = b["tube_subtract"].yes(look.tube_subtract);
        look.tube_taper = b["tube_taper"].yes(look.tube_taper);
        if (b.has("material")) {
            look.material_index = -1;
            for (std::size_t k = 0; k < brush_materials.size(); ++k)
                if (brush_materials[k].name == b["material"].str())
                    look.material_index = static_cast<int>(k);
        }
        set_voxel_look(look);
        sync_clay_material();
    } else if (s.mode == "paint") {
        brush_radius = f("radius", brush_radius);
        brush_hardness = f("hardness", brush_hardness);
        brush_opacity = f("opacity", brush_opacity);
        brush_spacing = f("spacing", brush_spacing);
        paint_channel =
            std::min<std::size_t>(static_cast<std::size_t>(b["channel"].num(
                                      static_cast<double>(paint_channel))),
                                  kChannelCount - 1);
        channels();
        const auto layer = static_cast<std::size_t>(
            b["layer"].num(static_cast<double>(paint.active_layer)));
        if (layer < paint.layers.size())
            paint.active_layer = layer;
    }
}

// Once a frame, before the frame's events are read.
void Viewport::replay_frame() {
    if (!replay)
        return;
    auto &r = *replay;
    const double now = replay_clock();
    for (int guard = 0; guard < 1000; ++guard) {
        if (r.next >= r.strokes.size()) {
            if (!sculpt_stroke && !stroke_active)
                stop_replay("Replay finished");
            return;
        }
        const auto &s = r.strokes[r.next];
        if (r.phase == Replay::Phase::between) {
            if (s.mode != rec_mode() || s.object != replay_object_name()) {
                ++r.skipped;
                ++r.next;
                continue;
            }
            // The pause the sculptor took, at the replay's speed, capped so an
            // idle minute in the session does not stall it.
            const double gap =
                std::clamp(s.t - r.last_end, 0.0, 2.0) / r.speed;
            if (now - r.phase_start < gap)
                return;
            apply_replay_stroke(s);
            r.phase = Replay::Phase::pushing;
            r.phase_start = now;
            r.sample = 0;
        }
        if (r.phase == Replay::Phase::pushing) {
            const double elapsed = (now - r.phase_start) * r.speed;
            while (r.sample < s.samples.size() &&
                   s.samples[r.sample][0] <= elapsed) {
                const auto &p = s.samples[r.sample];
                replay_pen.push_back({p[3], p[4], p[5]});
                SDL_Event pen{};
                pen.type = replay_pen_event;
                SDL_PushEvent(&pen);
                const auto [x, y] = replay_window_point(s, p[1], p[2]);
                const auto type = r.sample == 0 ? SDL_MOUSEBUTTONDOWN
                                  : r.sample + 1 == s.samples.size()
                                      ? SDL_MOUSEBUTTONUP
                                      : SDL_MOUSEMOTION;
                formwright_sdl::push_replay_mouse(window, type, x, y);
                ++r.sample;
            }
            if (r.sample < s.samples.size())
                return;
            r.phase = Replay::Phase::finishing;
            return; // the events are read this frame; the stroke ends with
                    // them
        }
        if (r.phase == Replay::Phase::finishing) {
            if (sculpt_stroke || stroke_active)
                return;
            ++r.replayed;
            r.last_end = s.t + s.duration;
            ++r.next;
            r.phase = Replay::Phase::between;
            r.phase_start = now;
        }
    }
}

// A replayed sample's pen state, just ahead of its mouse event.
void Viewport::apply_replay_pen() {
    if (replay_pen.empty())
        return;
    const auto pen = replay_pen.front();
    replay_pen.pop_front();
#if FORMWRIGHT_HAS_PEN
    // A mouse sample reads as full pressure and no tilt: the pen state stays
    // off so the brush treats it as the mouse it was.
    const bool is_pen = pen[0] < 0.999F || pen[1] != 0.F || pen[2] != 0.F;
    tablet.pen = is_pen;
    tablet.pressure = pen[0];
    tablet.tilt_x = pen[1];
    tablet.tilt_y = pen[2];
#else
    static_cast<void>(pen);
#endif
}

} // namespace formwright_viewport
