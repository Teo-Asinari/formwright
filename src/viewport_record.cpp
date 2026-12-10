// Session recording (dcc/session_record.hpp): F10 starts and stops it.
//
// Strokes are not hooked where they begin and end -- a sculpt or paint
// stroke ends in dozens of places -- but seen from the outside, once a
// frame: the pointer events of the frame are buffered as they arrive, and
// when a stroke is found to have started, continued or finished, its share
// of them is taken. The brush and view are captured as the stroke starts,
// which is everything replay needs; where each sample landed on the model
// is left to the exporter, which recomputes it by replaying.
#include "viewport_app.hpp"

#include <chrono>
#include <ctime>
#include <iomanip>
#include <sstream>

namespace formwright_viewport {
namespace {

std::string timestamp_name() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &t);
#else
    localtime_r(&t, &local);
#endif
    std::ostringstream out;
    out << std::put_time(&local, "%Y-%m-%d_%H-%M-%S");
    return out.str();
}

std::string vec3_array(dcc::Vec3 v) {
    return "[" + dcc::rec::number(v.x) + "," + dcc::rec::number(v.y) + "," +
           dcc::rec::number(v.z) + "]";
}

} // namespace

std::filesystem::path Viewport::recording_dir() const {
    auto dir = paint_project_path;
    dir.replace_extension();
    dir += ".formwright-rec";
    return dir;
}

double Viewport::rec_now() const {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                         rec_start)
        .count();
}

std::string Viewport::rec_mode() const {
    if (sculpt_on)
        return surface_mode ? "sculpt_surface" : "sculpt_voxel";
    // A session kept open after leaving Paint is not Paint.
    if (paint.painting())
        return "paint";
    if (edit_mode)
        return "uv";
    return "object";
}

dcc::rec::Json Viewport::rec_camera() const {
    int w{}, h{};
    const_cast<Viewport *>(this)->drawable_size(w, h);
    dcc::rec::Json c;
    c.raw("target", vec3_array(target))
        .num("yaw", yaw)
        .num("pitch", pitch)
        .num("distance", distance)
        .boolean("ortho", ortho)
        .num("view_half", view_half)
        .nums("view", {static_cast<double>(w), static_cast<double>(h)});
    return c;
}

// Everything that shapes a stroke, so replay can use the brush it was made
// with and a dataset knows what was chosen.
dcc::rec::Json Viewport::rec_brush() const {
    dcc::rec::Json b;
    // The paint channels: which are armed, and each one's value.
    const auto channels = [this](dcc::rec::Json &out) {
        std::vector<double> armed, values;
        for (std::size_t c = 0; c < kChannelCount; ++c) {
            armed.push_back(channel_armed[c] ? 1.0 : 0.0);
            const auto &hsv = channel_hsv[c];
            values.insert(values.end(),
                          {hsv.h, hsv.s, hsv.v, channel_scalar[c]});
        }
        out.nums("armed", armed)
            .nums("channel_values", values); // h s v scalar, per channel
    };
    if (sculpt_on && surface_mode) {
        const auto &s = surface_brush;
        b.integer("mode", static_cast<int>(s.mode))
            .num("radius", s.radius)
            .num("strength", s.strength)
            .num("spacing", s.spacing)
            .integer("falloff", static_cast<int>(s.falloff))
            .boolean("invert", s.invert)
            .boolean("symmetry_x", s.symmetry_x)
            .boolean("symmetry_y", s.symmetry_y)
            .boolean("symmetry_z", s.symmetry_z)
            .boolean("auto_mask_topology", s.auto_mask_topology)
            .num("jitter", s.jitter)
            .num("random_rotation", s.random_rotation)
            .num("noise", s.noise)
            .num("noise_scale", s.noise_scale)
            .boolean("auto_mask_cavity", s.auto_mask_cavity)
            .boolean("auto_mask_cavity_invert", s.auto_mask_cavity_invert)
            .boolean("auto_mask_boundary", s.auto_mask_boundary)
            .boolean("auto_mask_front_faces", s.auto_mask_front_faces)
            .boolean("auto_mask_occlusion", s.auto_mask_occlusion)
            .num("pressure_gamma", s.pressure_gamma)
            .boolean("pressure_size", s.pressure_size);
    } else if (sculpt_on) {
        const auto &s = sculpt_brush;
        b.integer("mode", static_cast<int>(s.mode))
            .num("radius", s.radius)
            .num("strength", s.strength)
            .num("spacing", s.spacing)
            .integer("falloff", static_cast<int>(s.falloff))
            .boolean("invert", s.invert) // as the stroke applies it
            .boolean("symmetry_x", s.symmetry_x)
            .integer("tool", static_cast<int>(sculpt_tool))
            .integer("stroke_mode", static_cast<int>(sculpt_stroke_mode))
            .num("voxel_size", sculpt_voxel_size);
        // What the stroke paints: the Paint tool, and clay that carries
        // material. Picking a library material between strokes changes
        // only these, so without them a replay paints whatever is current.
        channels(b);
        const auto look = voxel_look();
        b.str("pattern", voxel_pattern_name())
            .num("pattern_size", look.pattern_size)
            .num("pattern_relief", look.pattern_relief)
            .boolean("pattern_height", look.pattern_height)
            .integer("detail", look.detail)
            .num("detail_depth", look.detail_depth)
            .num("detail_size", look.detail_size)
            .boolean("paint_clay", look.paint_clay)
            .boolean("paint_surface", look.paint_surface)
            .num("paint_depth", look.paint_depth)
            .boolean("relief_erase", look.relief_erase)
            .boolean("tube_subtract", look.tube_subtract)
            .boolean("tube_taper", look.tube_taper);
        // A picked material has loaded the library; its name is for
        // readers of the session, as replay goes by the channels.
        if (look.material_index >= 0 &&
            static_cast<std::size_t>(look.material_index) <
                brush_materials.size())
            b.str(
                "material",
                brush_materials[static_cast<std::size_t>(look.material_index)]
                    .name);
    } else {
        b.num("radius", brush_radius)
            .num("hardness", brush_hardness)
            .num("opacity", brush_opacity)
            .num("spacing", brush_spacing)
            .integer("channel", static_cast<std::int64_t>(paint_channel));
        channels(b);
        b.integer("layer", static_cast<std::int64_t>(paint.active_layer));
    }
    return b;
}

Viewport::VoxelLook Viewport::voxel_look() const {
    VoxelLook look;
    look.pattern = voxel_pattern;
    look.detail = voxel_detail;
    look.material_index = brush_material_index;
    look.pattern_size = voxel_pattern_size;
    look.pattern_relief = voxel_pattern_relief;
    look.detail_depth = voxel_detail_depth;
    look.detail_size = voxel_detail_size;
    look.paint_depth = voxel_paint_depth;
    look.pattern_height = voxel_pattern_height;
    look.paint_clay = voxel_paint_clay;
    look.paint_surface = voxel_paint_surface;
    look.relief_erase = voxel_relief_erase;
    look.tube_subtract = tube_subtract;
    look.tube_taper = tube_pressure_taper;
    return look;
}

void Viewport::set_voxel_look(const VoxelLook &look) {
    voxel_pattern = look.pattern;
    voxel_detail = look.detail;
    brush_material_index = look.material_index;
    voxel_pattern_size = look.pattern_size;
    voxel_pattern_relief = look.pattern_relief;
    voxel_detail_depth = look.detail_depth;
    voxel_detail_size = look.detail_size;
    voxel_paint_depth = look.paint_depth;
    voxel_pattern_height = look.pattern_height;
    voxel_paint_clay = look.paint_clay;
    voxel_paint_surface = look.paint_surface;
    voxel_relief_erase = look.relief_erase;
    tube_subtract = look.tube_subtract;
    tube_pressure_taper = look.tube_taper;
}

std::string Viewport::voxel_pattern_name() const {
    if (voxel_pattern <= 0)
        return {};
    const auto k = static_cast<std::size_t>(voxel_pattern) - 1;
    const auto library = material_library();
    if (k < library.size())
        return library[k].filename().string();
    const auto sets = texture_set_library();
    return k - library.size() < sets.size()
               ? sets[k - library.size()].filename().string()
               : std::string();
}

int Viewport::voxel_pattern_by_name(const std::string &name) const {
    if (name.empty())
        return 0;
    const auto library = material_library();
    for (std::size_t k = 0; k < library.size(); ++k)
        if (library[k].filename().string() == name)
            return static_cast<int>(k + 1);
    const auto sets = texture_set_library();
    for (std::size_t k = 0; k < sets.size(); ++k)
        if (sets[k].filename().string() == name)
            return static_cast<int>(library.size() + k + 1);
    return -1;
}

void Viewport::toggle_recording() {
    if (rec_log) {
        record_frame();
        const auto strokes = rec_strokes;
        try {
            rec_log->write(
                dcc::rec::Json().str("type", "end").num("t", rec_now()));
            const auto file = rec_log->close();
            say("Recording saved: " + std::to_string(strokes) +
                " stroke(s) in " + file.filename().string());
        } catch (const std::exception &e) {
            say_error(std::string("Recording kept uncompressed: ") + e.what());
        }
        rec_log.reset();
        return;
    }
    const auto dir = recording_dir();
    const auto name = "session-" + timestamp_name();
    try {
        // The state the session starts from, so every later state can be
        // rebuilt by replaying it. Sessions that start from the same state
        // share one.
        std::filesystem::create_directories(dir);
        const auto temp = dir / "snapshot.andcc.tmp";
        static_cast<void>(write_project(
            temp, "Recording: saving the starting state", false));
        std::ifstream in(temp, std::ios::binary);
        const std::vector<std::uint8_t> bytes{
            std::istreambuf_iterator<char>(in), {}};
        in.close();
        auto address = dcc::content_address(bytes);
        address.erase(0, address.find(':') + 1);
        const auto snapshot = dir / ("snapshot-" + address + ".andcc");
        if (std::filesystem::exists(snapshot))
            std::filesystem::remove(temp);
        else
            std::filesystem::rename(temp, snapshot);
        std::filesystem::remove(dir / "snapshot.andcc.tmp.bak");

        rec_log = std::make_unique<dcc::rec::SessionLog>(dir, name);
        rec_start = std::chrono::steady_clock::now();
        rec_strokes = 0;
        rec_stroke = false;
        rec_frame_samples.clear();
        rec_serial_seen = stroke_serial;
        rec_camera_last.clear();
        rec_mode_last.clear();
        rec_selection_last.clear();
        int w{}, h{};
        drawable_size(w, h);
        rec_log->write(
            dcc::rec::Json()
                .str("type", "session")
                .integer("schema", 1)
                .str("app", "formwright")
                .str("started", timestamp_name())
                .str("project", paint_project_path.filename().string())
                .str("snapshot", snapshot.filename().string())
                .num("ui_scale", ui_scale)
                .nums("view",
                      {static_cast<double>(w), static_cast<double>(h)}));
        record_frame();
        say("Recording to " + dir.filename().string() + "   F10 stops");
    } catch (const std::exception &e) {
        rec_log.reset();
        say_error(std::string("Cannot start recording: ") + e.what());
    }
}

// Every pointer event of the frame, whatever it turns out to be for.
void Viewport::record_input(const SDL_Event &event) {
    int x{}, y{};
    if (event.type == SDL_MOUSEMOTION) {
        x = formwright_sdl::motion_x(event);
        y = formwright_sdl::motion_y(event);
    } else if (event.type == SDL_MOUSEBUTTONDOWN ||
               event.type == SDL_MOUSEBUTTONUP) {
        x = formwright_sdl::button_x(event);
        y = formwright_sdl::button_y(event);
    } else {
        return;
    }
    int mx{}, my{};
    scale_mouse(x, y, mx, my);
    RecSample s{rec_now(),
                static_cast<float>(mx),
                static_cast<float>(my),
                1.F,
                0.F,
                0.F,
                event.type == SDL_MOUSEBUTTONDOWN,
                event.type == SDL_MOUSEBUTTONUP};
#if FORMWRIGHT_HAS_PEN
    if (tablet.pen) {
        s.pressure = tablet.pressure;
        s.tilt_x = tablet.tilt_x;
        s.tilt_y = tablet.tilt_y;
    }
#endif
    rec_frame_samples.push_back(s);
}

void Viewport::record_action(std::string_view what) {
    if (!rec_log)
        return;
    rec_log->write(dcc::rec::Json()
                       .str("type", "action")
                       .num("t", rec_now())
                       .str("action", what));
}

// Once a frame: strokes starting, running and finishing; the camera, mode and
// selection when they change.
void Viewport::record_frame() {
    if (!rec_log)
        return;
    const bool stroking = sculpt_stroke || stroke_active;
    // A stroke began this frame, whether or not it is still running: a tap or
    // a fast pen can start and finish between two looks.
    const bool began = stroke_serial != rec_serial_seen;
    rec_serial_seen = stroke_serial;
    std::size_t from = 0;
    if (rec_stroke && began) {
        // The last one ended and another began within the frame: the first
        // takes the samples up to its release.
        for (; from < rec_frame_samples.size(); ++from) {
            rec_samples.push_back(rec_frame_samples[from]);
            if (rec_frame_samples[from].release) {
                ++from;
                break;
            }
        }
        finish_recorded_stroke();
    }
    if (began || (stroking && !rec_stroke)) {
        rec_stroke = true;
        rec_stroke_kind = sculpt_on ? "sculpt" : "paint";
        rec_stroke_brush = rec_brush();
        rec_stroke_camera = rec_camera();
        rec_stroke_mode = rec_mode();
        const int object = sculpt_on ? sculpt_object : paint.object;
        rec_stroke_object =
            object >= 0 &&
                    static_cast<std::size_t>(object) < scene.objects.size()
                ? scene.objects[static_cast<std::size_t>(object)].name
                : std::string();
        rec_samples.clear();
        // From the press that began it, when that press is in this frame.
        for (std::size_t i = from; i < rec_frame_samples.size(); ++i)
            if (rec_frame_samples[i].press) {
                from = i;
                break;
            }
        rec_stroke_t0 = from < rec_frame_samples.size()
                            ? rec_frame_samples[from].t
                            : rec_now();
    }
    if (rec_stroke) {
        for (std::size_t i = from; i < rec_frame_samples.size(); ++i) {
            rec_samples.push_back(rec_frame_samples[i]);
            if (rec_frame_samples[i].release)
                break;
        }
        if (!stroking)
            finish_recorded_stroke();
    }
    rec_frame_samples.clear();
    if (!stroking)
        record_view_changes();
}

void Viewport::finish_recorded_stroke() {
    std::string samples = "[";
    for (std::size_t i = 0; i < rec_samples.size(); ++i) {
        const auto &s = rec_samples[i];
        if (i)
            samples += ',';
        samples += "[" + dcc::rec::number(s.t - rec_stroke_t0) + "," +
                   dcc::rec::number(s.x) + "," + dcc::rec::number(s.y) + "," +
                   dcc::rec::number(s.pressure) + "," +
                   dcc::rec::number(s.tilt_x) + "," +
                   dcc::rec::number(s.tilt_y) + "]";
    }
    samples += "]";
    const double end = rec_samples.empty() ? rec_now() : rec_samples.back().t;
    rec_log->write(dcc::rec::Json()
                       .str("type", "stroke")
                       .num("t", rec_stroke_t0)
                       .num("duration", end - rec_stroke_t0)
                       .str("kind", rec_stroke_kind)
                       .str("mode", rec_stroke_mode)
                       .str("object", rec_stroke_object)
                       .object("brush", rec_stroke_brush)
                       .object("camera", rec_stroke_camera)
                       .raw("samples", samples));
    rec_stroke = false;
    rec_samples.clear();
    ++rec_strokes;
}

// Where the sculptor looks between strokes, at most ten times a second, and
// the mode and selection when they change.
void Viewport::record_view_changes() {
    const auto camera = rec_camera();
    const double now = rec_now();
    if (camera.text() != rec_camera_last && now - rec_camera_t >= 0.1) {
        rec_camera_last = camera.text();
        rec_camera_t = now;
        rec_log->write(dcc::rec::Json()
                           .str("type", "camera")
                           .num("t", now)
                           .object("camera", camera));
    }
    if (const auto mode = rec_mode(); mode != rec_mode_last) {
        rec_mode_last = mode;
        rec_log->write(dcc::rec::Json()
                           .str("type", "mode")
                           .num("t", now)
                           .str("mode", mode));
    }
    if (selected_objects != rec_selection_last) {
        rec_selection_last = selected_objects;
        std::vector<double> ids;
        for (const int o : selected_objects)
            ids.push_back(o);
        rec_log->write(dcc::rec::Json()
                           .str("type", "select")
                           .num("t", now)
                           .nums("objects", ids));
    }
}

} // namespace formwright_viewport
