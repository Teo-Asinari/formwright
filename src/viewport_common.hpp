// Types, constants and helpers shared by the viewport's source files.
#pragma once
#include "dcc/layer_filter.hpp"
#include "dcc/material_graph.hpp"
#include "dcc/smart_material.hpp"

#include "dcc/brush_stroke.hpp"
#include "dcc/color_picker.hpp"
#include "dcc/core.hpp"
#include "dcc/evaluation_graph.hpp"
#include "dcc/fill_projection.hpp"
#include "dcc/ibl.hpp"
#include "dcc/obj_io.hpp"
#include "dcc/opengl_tile_storage.hpp"
#include "dcc/paint_composite_shader.hpp"
#include "dcc/paint_undo.hpp"
#include "dcc/paint_visibility.hpp"
#include "dcc/preview_io.hpp"
#include "dcc/primitives.hpp"
#include "dcc/project.hpp"
#include "dcc/realtime_render.hpp"
#include "dcc/remesh_cost.hpp"
#include "dcc/scene_bridge.hpp"
#include "dcc/scene_load.hpp"
#include "dcc/sculpt_session.hpp"
#include "dcc/sculpt_shapes.hpp"
#include "dcc/sculpt_tuning.hpp"
#include "dcc/surface_sculpt.hpp"
#include "dcc/texture_paint.hpp"
#include "dcc/uv_overlay_style.hpp"
#include "dcc/viewport_input.hpp"
#include "dcc/viewport_stats.hpp"
#include "ui_font.hpp"
#include <filesystem>
#include <fstream>

#include "pen_input.hpp"
#include "sdl_compat.hpp"
#include <GL/glew.h>
#if defined(_WIN32)
#include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
// The Win32 headers below need <windows.h> first; this line keeps
// include sorting from moving them above it.
#include <commdlg.h>
#include <dwmapi.h>
#include <dxgi1_4.h>
#include <psapi.h>
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
#ifndef DWMWA_CAPTION_COLOR
#define DWMWA_CAPTION_COLOR 35
#endif
#ifndef DWMWA_TEXT_COLOR
#define DWMWA_TEXT_COLOR 36
#endif
#else
#include <unistd.h>
#endif

namespace formwright_viewport {

// The release channel this build is ("EXPERIMENTAL 3fa000c"), or empty for
// a stable one; shown in the window title and at the head of the status bar
// so the two installed builds cannot be mistaken for each other. Defined in
// src/build_label.cpp, the only file the label's definition reaches.
extern const char *const kBuildLabel;
using namespace dcc::viewport_stats;
#if defined(_WIN32)
// The native Windows pen path: WM_POINTER messages, forwarded by SDL2.
void update_windows_tablet(const SDL_Event &event,
                           formwright_sdl::TabletState &state);
#endif
// The default look, set with the user in Lookdev on 2026-10-20: near-black
// canvas, neutral grey surfaces, light ink, a blue accent for UI focus, red
// for selected rows and a pale gold outline round selected objects.
// The palette below is mutable: the live theme (viewport_theme.hpp) writes
// it, so every panel follows theme.json. These are the defaults.
struct Rgb {
    float r, g, b;
};
constexpr Rgb rgb8(int r, int g, int b) {
    return {static_cast<float>(r) / 255.F, static_cast<float>(g) / 255.F,
            static_cast<float>(b) / 255.F};
}
constexpr Rgb overlay_rgb(dcc::UvOverlayRole role) {
    const auto style = dcc::uv_overlay_style(role);
    return rgb8(style.r, style.g, style.b);
}
inline Rgb kCanvas = rgb8(10, 10, 10);
inline Rgb kSurface = rgb8(17, 17, 17);
inline Rgb kElevated = rgb8(26, 26, 26);
inline Rgb kHighlight = rgb8(42, 42, 42);
inline Rgb kZebra = rgb8(26, 26, 26);
inline Rgb kBorder = rgb8(40, 40, 40);
inline Rgb kFg = rgb8(225, 225, 225);
inline Rgb kFgSecondary = rgb8(200, 200, 200);
inline Rgb kMuted = rgb8(135, 135, 135);
inline Rgb kAccent = rgb8(122, 162, 247);
inline Rgb kDanger = rgb8(247, 148, 167); // errors only
inline Rgb kCaution = rgb8(240, 184, 92);
// Blender's eight collection colours.
inline constexpr Rgb kCollectionTags[8]{
    rgb8(226, 96, 90),   rgb8(226, 158, 80), rgb8(224, 208, 96),
    rgb8(112, 192, 106), rgb8(96, 156, 222), rgb8(146, 110, 218),
    rgb8(208, 110, 180), rgb8(160, 116, 84)};
inline Rgb kVoxelGood = rgb8(92, 214, 178); // a remesh voxel of a good size
// The seam anchor handle. Green reads as "this end is fixed" the way it does
// in the Blender tool, and it is the one hue the island palette never lands on
// hard enough to be confused with a colored island.
inline Rgb kSuccess = rgb8(64, 224, 92);
// Selected rows in lists. Deliberately not the blue accent: the accent
// marks UI focus, and an object being selected is a different statement.
inline Rgb kSelection = rgb8(255, 64, 64);
// The viewport's selection outline (the theme's outline colour by default).
constexpr auto kSelectionOutline = rgb8(242, 218, 144);
// Overlay ink for lines drawn ON the surface. The mesh under them is lit and
// usually pale -- the default solid shade is near-white -- so a light grey
// line is invisible exactly where it matters. Ink is dark on purpose: it is
// read against the model, not against the viewport background.
inline Rgb kOverlayInk = rgb8(16, 16, 18);
// Over the near-black canvas the finest lines were #242424 at a fifth
// opacity, #101010 on screen: the floor near the camera read as empty, and
// zooming moved the band where any grid showed. These keep every level
// visible, the major ones brighter.
inline Rgb kGridMinor = rgb8(74, 74, 74);
// Logical pixels between the finest grid lines before they fade out. 12
// read as too busy, and was physical pixels, so twice as dense on a 4K panel.
inline float kGridLinePixels = 16.F;
// Panel look, also written by the theme: rounded corners are scaled by
// kCornerScale; a frosted panel (UI mode 2) shows the blurred scene darkened
// by kPanelDim, under its own colour at its alpha times kPanelOpacity.
inline float kCornerScale = 0.825F;
inline float kPanelDim = 0.775F;
inline float kPanelOpacity = 1.05F;
// Liquid glass for frosted panels (UI mode 2 becomes mode 4 when `on`):
// written by the theme, read by ui_round_rect for the quad's shadow margin
// and by the UI shader through uniforms.
struct GlassLook {
    float on{1.F};
    float frost{3.F}; // 0 clear .. 3 fully frosted
    // The backdrop blur's spread: 1 is the original, 4 four times as wide.
    // Frosted and liquid panels both read it.
    float blur{1.F};
    float refraction{12.F}; // pixels of bend at the rim
    float thickness{60.5F}; // how far in from the rim the bending reaches
    float dispersion{0.F};
    float adapt{0.6F}; // darkening over bright backgrounds, for legibility
    float glint{0.225F}, glint_size{2.F};
    float rim{0.F}, bevel{0.67F};
    float shadow{0.7F}, shadow_size{19.4F};
};
inline GlassLook kGlass{};
// Flat panels: solid dark grey with nothing of the view behind them, in place
// of frosted and liquid glass. The default, except in the public edition,
// which starts frosted (load_flat_ui); View > Liquid Glass Interface
// switches it, and the choice outlives the session.
inline bool kFlatUi = true;
// A frosted panel's colour as a flat one: the theme's near-black greys lifted
// to dark grey, keeping which is lighter than which, and what is tinted.
[[nodiscard]] inline float flat_ui_tone(float c) { return 0.15F + c * 0.6F; }
[[nodiscard]] inline float flat_ui_alpha(float a) {
    return a >= 0.45F ? 1.F : a;
}

// GPU timing runs only while something shows it (Lookdev's metrics):
// query objects cost little, but a driver may make the CPU wait for the
// GPU when one is reused before its result is in.
inline bool kGpuTiming = false;

// GPU timestamps at named points of a frame, read some frames later (the
// queries rotate through kSets sets), giving the time between consecutive
// marks without waiting on the GPU. A set still in flight is skipped rather
// than reused. Unlike GL_TIME_ELAPSED these may sit inside another timer's
// span.
class GpuMarks {
  public:
    static constexpr std::size_t kMarks = 8;
    static constexpr std::size_t kSets = 4;
    void mark(std::size_t at) {
        if (!kGpuTiming || skip_)
            return;
        if (sets_[0][0] == 0)
            for (auto &set : sets_)
                glGenQueries(static_cast<GLsizei>(kMarks), set.data());
        auto &set = sets_[frame_ % kSets];
        if (at == 0 && pending_[frame_ % kSets]) {
            // Its last results are not in yet: measure nothing this frame.
            skip_ = true;
            return;
        }
        glQueryCounter(set[at], GL_TIMESTAMP);
        used_[frame_ % kSets][at] = true;
    }
    // Call once a frame, after the last mark.
    void finish() {
        if (!kGpuTiming)
            return;
        if (!skip_)
            pending_[frame_ % kSets] = true;
        skip_ = false;
        ++frame_;
        // Read whichever sets have landed, oldest first.
        for (std::size_t k = 0; k < kSets; ++k) {
            const auto set = (frame_ + k) % kSets;
            if (pending_[set])
                read(set);
        }
    }
    // Milliseconds from mark i to mark i + 1.
    [[nodiscard]] float span(std::size_t i) const { return span_ms_[i]; }

  private:
    void read(std::size_t set) {
        GLuint64 stamp[kMarks]{};
        bool have[kMarks]{};
        for (std::size_t i = 0; i < kMarks; ++i) {
            if (!used_[set][i])
                continue;
            GLint ready = 0;
            glGetQueryObjectiv(sets_[set][i], GL_QUERY_RESULT_AVAILABLE,
                               &ready);
            if (ready == 0)
                return;
        }
        for (std::size_t i = 0; i < kMarks; ++i) {
            if (!used_[set][i])
                continue;
            glGetQueryObjectui64v(sets_[set][i], GL_QUERY_RESULT, &stamp[i]);
            have[i] = true;
        }
        for (std::size_t i = 0; i + 1 < kMarks; ++i)
            span_ms_[i] =
                have[i] && have[i + 1]
                    ? static_cast<float>(
                          static_cast<double>(stamp[i + 1] - stamp[i]) * 1e-6)
                    : 0.F;
        used_[set] = {};
        pending_[set] = false;
    }
    std::array<std::array<GLuint, kMarks>, kSets> sets_{};
    std::array<std::array<bool, kMarks>, kSets> used_{};
    std::array<bool, kSets> pending_{};
    std::array<float, kMarks> span_ms_{};
    std::uint32_t frame_ = 0;
    bool skip_ = false;
};

// GPU time of a stretch of one frame, from GL_TIME_ELAPSED queries read some
// frames later, so measuring never waits for the GPU: a query still in
// flight is left alone and that frame goes unmeasured.
class GpuTimer {
  public:
    static constexpr std::size_t kQueries = 4;
    void begin() {
        active_ = false;
        if (!kGpuTiming)
            return;
        if (queries_[0] == 0)
            glGenQueries(static_cast<GLsizei>(kQueries), queries_);
        poll();
        const auto slot = frame_ % kQueries;
        if (pending_[slot])
            return;
        glBeginQuery(GL_TIME_ELAPSED, queries_[slot]);
        active_ = true;
    }
    void end() {
        if (!active_)
            return;
        glEndQuery(GL_TIME_ELAPSED);
        pending_[frame_ % kQueries] = true;
        ++frame_;
        active_ = false;
    }
    [[nodiscard]] float ms() const { return ms_; }

  private:
    // Takes every result that has landed, without waiting for any.
    void poll() {
        for (std::size_t k = 0; k < kQueries; ++k) {
            const auto slot = (frame_ + k) % kQueries;
            if (!pending_[slot])
                continue;
            GLint ready = 0;
            glGetQueryObjectiv(queries_[slot], GL_QUERY_RESULT_AVAILABLE,
                               &ready);
            if (ready == 0)
                continue;
            GLuint64 ns = 0;
            glGetQueryObjectui64v(queries_[slot], GL_QUERY_RESULT, &ns);
            ms_ = static_cast<float>(static_cast<double>(ns) * 1e-6);
            pending_[slot] = false;
        }
    }
    GLuint queries_[kQueries]{};
    bool pending_[kQueries]{};
    std::uint32_t frame_ = 0;
    bool active_ = false;
    float ms_ = 0.F;
};
inline Rgb kGridMajor = rgb8(104, 104, 104);
inline Rgb kAxisX = rgb8(247, 118, 142); // Blender +X / viewport +X
inline Rgb kAxisY = rgb8(158, 206, 106); // Blender +Y / viewport -Z
inline Rgb kAxisZ = rgb8(91, 140, 255);  // Blender +Z / viewport +Y

inline float dot(dcc::Vec3 a, dcc::Vec3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
struct IslandLook {
    float hue_start, hue_span, saturation, value;
    float shade_step; // darkening of every second and third island
};
Rgb uv_island_color(std::uint32_t island, const IslandLook &look);
inline dcc::Vec3 add(dcc::Vec3 a, dcc::Vec3 b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
inline dcc::Vec3 sub(dcc::Vec3 a, dcc::Vec3 b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
inline dcc::Vec3 scale(dcc::Vec3 a, float s) {
    return {a.x * s, a.y * s, a.z * s};
}
inline dcc::Vec3 cross(dcc::Vec3 a, dcc::Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
inline dcc::Vec3 normalize(dcc::Vec3 a) {
    const float n = std::sqrt(dot(a, a));
    return n > 1e-8F ? dcc::Vec3{a.x / n, a.y / n, a.z / n}
                     : dcc::Vec3{1, 0, 0};
}

// Formwright stores and renders Y-up; everything it shows or takes as an axis
// is Blender's Z-up frame, where a point (x, y, z) here is (x, -z, y), as the
// .blend import maps it. Axis indices that cross the UI are shown ones.
// 0 - v rather than -v, so a zero never reads as -0.
inline dcc::Vec3 shown_from_stored(dcc::Vec3 v) {
    return {v.x, 0.F - v.z, v.y};
}
inline dcc::Vec3 stored_from_shown(dcc::Vec3 v) {
    return {v.x, v.z, 0.F - v.y};
}
// For a mirror or a scale, where the sign does not matter: swaps Y and Z,
// and is its own inverse.
inline int stored_axis(int axis) {
    return axis == 1 ? 2 : axis == 2 ? 1 : axis;
}
// The shown name of a stored axis.
inline char shown_axis_name(int stored) { return "XZY"[stored]; }
// A shown axis as a stored direction.
inline dcc::Vec3 shown_axis_direction(int axis) {
    return stored_from_shown(
        {axis == 0 ? 1.F : 0.F, axis == 1 ? 1.F : 0.F, axis == 2 ? 1.F : 0.F});
}

// Column-major 4x4, matching the layout glUniformMatrix4fv expects with
// transpose = GL_FALSE. m[c * 4 + r] is column c, row r.
struct Mat4 {
    std::array<float, 16> m{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
};

inline std::vector<dcc::PreviewLight>
viewport_lights(const dcc::PreviewScene &scene, bool render_visibility,
                std::span<const Mat4> models, std::span<const char> deleted) {
    std::vector<std::array<float, 16>> packed;
    packed.reserve(models.size());
    for (const auto &model : models)
        packed.push_back(model.m);
    return dcc::realtime_scene_lights(scene, render_visibility, packed,
                                      deleted);
}
// A model's own shown X, Y and Z axes as unit world directions; a collapsed
// axis falls back to the world's.
inline std::array<dcc::Vec3, 3> shown_frame(const Mat4 &model) {
    const auto &m = model.m;
    std::array<dcc::Vec3, 3> column{};
    for (std::size_t a = 0; a < 3; ++a)
        column[a] = {m[a * 4], m[a * 4 + 1], m[a * 4 + 2]};
    // Shown Y is stored -Z, shown Z is stored Y.
    const std::array<dcc::Vec3, 3> shown{column[0], scale(column[2], -1.F),
                                         column[1]};
    std::array<dcc::Vec3, 3> out{};
    for (std::size_t a = 0; a < 3; ++a)
        out[a] = dot(shown[a], shown[a]) > 1e-20F
                     ? normalize(shown[a])
                     : shown_axis_direction(static_cast<int>(a));
    return out;
}
// A unit direction at right angles to `axis`.
inline dcc::Vec3 perpendicular_to(dcc::Vec3 axis) {
    const dcc::Vec3 reference = std::abs(axis.y) < 0.9F
                                    ? dcc::Vec3{0.F, 1.F, 0.F}
                                    : dcc::Vec3{1.F, 0.F, 0.F};
    return normalize(cross(reference, axis));
}
inline Mat4 mat4_multiply(const Mat4 &a, const Mat4 &b) {
    Mat4 out;
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) {
            float sum = 0.F;
            for (int k = 0; k < 4; ++k)
                sum += a.m[static_cast<std::size_t>(k * 4 + r)] *
                       b.m[static_cast<std::size_t>(c * 4 + k)];
            out.m[static_cast<std::size_t>(c * 4 + r)] = sum;
        }
    return out;
}
// Blender-style local transform about a pivot: translate(pivot) * R(xyz) *
// scale * translate(-pivot), then the object's own translation.
inline Mat4 local_matrix(const dcc::Transform &transform, dcc::Vec3 pivot) {
    const float cx = std::cos(transform.rotation.x),
                sx = std::sin(transform.rotation.x);
    const float cy = std::cos(transform.rotation.y),
                sy = std::sin(transform.rotation.y);
    const float cz = std::cos(transform.rotation.z),
                sz = std::sin(transform.rotation.z);
    // R = Rz * Ry * Rx, the XYZ Euler order dcc::Transform documents.
    const float r00 = cz * cy, r01 = cz * sy * sx - sz * cx,
                r02 = cz * sy * cx + sz * sx;
    const float r10 = sz * cy, r11 = sz * sy * sx + cz * cx,
                r12 = sz * sy * cx - cz * sx;
    const float r20 = -sy, r21 = cy * sx, r22 = cy * cx;
    const auto &s = transform.scale;
    Mat4 out;
    out.m[0] = r00 * s.x;
    out.m[1] = r10 * s.x;
    out.m[2] = r20 * s.x;
    out.m[3] = 0.F;
    out.m[4] = r01 * s.y;
    out.m[5] = r11 * s.y;
    out.m[6] = r21 * s.y;
    out.m[7] = 0.F;
    out.m[8] = r02 * s.z;
    out.m[9] = r12 * s.z;
    out.m[10] = r22 * s.z;
    out.m[11] = 0.F;
    // Position the pivot back where it started, then apply the translation.
    out.m[12] =
        pivot.x -
        (out.m[0] * pivot.x + out.m[4] * pivot.y + out.m[8] * pivot.z) +
        transform.translation.x;
    out.m[13] =
        pivot.y -
        (out.m[1] * pivot.x + out.m[5] * pivot.y + out.m[9] * pivot.z) +
        transform.translation.y;
    out.m[14] =
        pivot.z -
        (out.m[2] * pivot.x + out.m[6] * pivot.y + out.m[10] * pivot.z) +
        transform.translation.z;
    out.m[15] = 1.F;
    return out;
}
inline bool is_identity(const dcc::Transform &transform) {
    return transform.translation == dcc::Vec3{} &&
           transform.rotation == dcc::Vec3{} &&
           transform.scale == dcc::Vec3{1.F, 1.F, 1.F};
}
// Whether a model turns the mesh inside out (negative scale on an odd number
// of axes), which reverses its triangles' winding on screen.
inline bool mirrors_winding(const Mat4 &model) {
    const float a = model.m[0], b = model.m[4], c = model.m[8];
    const float d = model.m[1], e = model.m[5], f = model.m[9];
    const float g = model.m[2], h = model.m[6], i = model.m[10];
    return a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g) <
           0.F;
}
// Inverse transpose of the upper 3x3, so normals survive non-uniform scale.
inline std::array<float, 9> normal_matrix_of(const Mat4 &model) {
    const float a = model.m[0], b = model.m[4], c = model.m[8];
    const float d = model.m[1], e = model.m[5], f = model.m[9];
    const float g = model.m[2], h = model.m[6], i = model.m[10];
    const float det =
        a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (std::fabs(det) < 1e-12F)
        return {a, d, g, b, e, h, c, f, i};
    const float inv = 1.F / det;
    // (M^-1)^T, written directly in column-major order.
    return {
        (e * i - f * h) * inv, (c * h - b * i) * inv, (b * f - c * e) * inv,
        (f * g - d * i) * inv, (a * i - c * g) * inv, (c * d - a * f) * inv,
        (d * h - e * g) * inv, (b * g - a * h) * inv, (a * e - b * d) * inv};
}
GLuint shader(GLenum type, const char *source);
GLuint link_program(const char *vs_src, const char *fs_src, bool mesh_attribs);

// Material channels the mesh shader samples. Replacing the per-draw scalar
// uniforms with textures is what lets a paint session bind its own render
// target into a slot: the shader cannot tell a painted channel from an
// imported one, so a stroke lights correctly with no upload and no sync.
constexpr std::size_t kChannelCount = 10;
constexpr std::size_t kChBase = 0, kChRoughness = 1, kChMetallic = 2,
                      kChNormal = 3, kChHeight = 4, kChEmissive = 5,
                      kChSubsurface = 6, kChEmissionStrength = 7,
                      kChSubsurfaceRadius = 8, kChSubsurfaceScale = 9;
// Emissive and Subsurface are groups, as in Blender's Principled BSDF and
// Impasto: the emission colour and strength; the subsurface weight, radius
// and scale. The subchannels come last so the first seven keep the indices
// saved projects and exports use.
constexpr std::size_t kCoreChannelCount = 7;
// A paint target holds its channels in pages of at most seven, one
// framebuffer each: seven channels and a layer's mask are the eight colour
// attachments every GL 3.3 driver allows one draw. Page 0 is the core seven
// (plus the mask), page 1 the subchannels. Shaders are written for seven
// slots; a page fills the slots it has and leaves the rest disarmed.
constexpr std::size_t kPageChannels = 7;
constexpr std::size_t kPageCount =
    (kChannelCount + kPageChannels - 1) / kPageChannels;
constexpr std::size_t page_first(std::size_t page) {
    return page * kPageChannels;
}
constexpr std::size_t page_size(std::size_t page) {
    return page_first(page) + kPageChannels <= kChannelCount
               ? kPageChannels
               : kChannelCount - page_first(page);
}
// The colour attachment a layer's mask hangs on, after page 0's channels.
constexpr std::size_t kMaskAttachment = kPageChannels;
// Short forms for the paint HUD's channel table, where the long names push
// the value column off the panel.
constexpr const char *kChannelShort[kChannelCount]{
    "Base",  "Rough", "Metal",     "Normal",  "Height",
    "Emiss", "SSS",   "Emiss str", "SSS rad", "SSS scl"};
constexpr const char *kChannelNames[kChannelCount]{"Base Color",
                                                   "Roughness",
                                                   "Metallic",
                                                   "Normal",
                                                   "Height",
                                                   "Emissive",
                                                   "Subsurface",
                                                   "Emission Strength",
                                                   "Subsurface Radius",
                                                   "Subsurface Scale"};
constexpr const char *kChannelUniforms[kChannelCount]{"base_color_map",
                                                      "roughness_map",
                                                      "metallic_map",
                                                      "normal_map",
                                                      "height_map",
                                                      "emissive_map",
                                                      "subsurface_map",
                                                      "emission_strength_map",
                                                      "subsurface_radius_map",
                                                      "subsurface_scale_map"};
// The order channels are listed in: each group's members together.
constexpr std::size_t kChannelOrder[kChannelCount]{kChBase,
                                                   kChRoughness,
                                                   kChMetallic,
                                                   kChNormal,
                                                   kChHeight,
                                                   kChEmissive,
                                                   kChEmissionStrength,
                                                   kChSubsurface,
                                                   kChSubsurfaceRadius,
                                                   kChSubsurfaceScale};
// The digit that picks a channel (Shift with it arms): 1-7, then 8 9 0.
inline std::string channel_key_name(std::size_t c) {
    return std::to_string((c + 1) % 10);
}
// 1 Emission, 2 Subsurface, 0 a channel of its own.
constexpr int channel_group(std::size_t c) {
    return c == kChEmissive || c == kChEmissionStrength ? 1
           : c == kChSubsurface || c == kChSubsurfaceRadius ||
                   c == kChSubsurfaceScale
               ? 2
               : 0;
}
// The channel a subchannel belongs under (Emissive, Subsurface); itself for
// a core channel.
constexpr std::size_t channel_group_head(std::size_t c) {
    return channel_group(c) == 1 ? 5 : channel_group(c) == 2 ? 6 : c;
}
// Painted values are stored 0..1; these scale them to what the renderers
// use: emission strength up to 10, subsurface scale up to 1 scene unit.
constexpr float kEmissionStrengthRange = 10.F;
constexpr float kSubsurfaceScaleRange = 1.F;
// The palette icon a channel shows: a subchannel shares its group's.
constexpr std::size_t channel_icon_index(std::size_t c) {
    return c == kChEmissionStrength ? kChEmissive
           : c >= kCoreChannelCount ? kChSubsurface
                                    : c;
}
using ChannelSet = std::array<GLuint, kChannelCount>;
// GL_TEXTURE0 is a GLenum, so the arithmetic has to be explicit under
// -Wsign-conversion.
inline GLenum texture_unit(GLint index) {
    return static_cast<GLenum>(GL_TEXTURE0 + index);
}
// Texture units past the channels. GL 3.3 guarantees at least 16.
constexpr GLint kUnitBrdfLut = 7, kUnitEnvironment = 8, kUnitShadow = 9;
constexpr GLint kUnitGridCache = 10;
// The surface detail patterns' array texture (dcc/detail_maps.hpp), past
// the subchannels.
constexpr GLint kUnitDetailMaps = 27;
// Custom surface relief's table and tiles (dcc::ReliefPack), buffer
// textures.
constexpr GLint kUnitReliefTable = 28, kUnitReliefTiles = 29;
// The paint freeze map, which the painted object shades frozen areas from.
constexpr GLint kUnitPaintFreeze = 30;
// The mesh program's unit for a channel: the core seven on 0..6, the
// subchannels past every other unit it reads.
constexpr GLint channel_texture_unit(std::size_t c) {
    return c < kCoreChannelCount
               ? static_cast<GLint>(c)
               : 24 + static_cast<GLint>(c - kCoreChannelCount);
}

GLuint mesh_program();

// The floor (backdrop false) or the axis views' far-plane backdrop.
GLuint grid_program(bool backdrop);
GLuint grid_cached_program();

GLuint ui_program();

GLuint blur_program();
const char *glass_card_fragment_default();
// Throws std::runtime_error with the compiler's log on a bad fragment.
GLuint glass_card_program(const char *fragment);

// Like make_color_target, plus a depth buffer. The mask pass needs real depth:
// without it a selected object hidden behind another would still be outlined.
void make_mask_target(GLuint &fbo, GLuint &tex, GLuint &depth, int w, int h);

void make_color_target(GLuint &fbo, GLuint &tex, int w, int h);

#include "font_atlas_layout.inc"
#include "icons_layout.inc"
// The logo this build shows in the window icon and the splash: builds from
// main carry the red, struck-through one so they read as experimental at a
// glance.
inline const IconRect kBrandLogo =
    kBuildLabel[0] != '\0' ? kIcon_LOGO_EXPERIMENTAL : kIcon_LOGO;
// The atlas pixels and glyph tables are defined once, in viewport_assets.cpp.
extern const FontGlyph kFontGlyphs[95];
extern const FontGlyph kMonoGlyphs[95];
extern const unsigned char kFontAtlas[];
// The icon atlas as tight RGBA, kIconAtlasW x kIconAtlasH. Decoded from the
// embedded PNG on first use and kept for the life of the process.
const unsigned char *icon_atlas_pixels();
// The symmetry axes a voxel brush is mirroring on, as the readout and the
// toast both name them: "X", "XZ", "XYZ", or "off". One spelling, so the
// message after a key press and the panel row can never disagree.
// Mirrors are stored on formwright' Y-up axes and named on the shown Z-up
// ones: stored Y is shown Z, stored Z shown Y.
inline std::string shown_mirrors(bool x, bool y, bool z) {
    std::string axes;
    if (x)
        axes += 'X';
    if (z)
        axes += 'Y';
    if (y)
        axes += 'Z';
    return axes;
}
inline std::string symmetry_names(const dcc::SculptBrush &brush) {
    const auto axes =
        shown_mirrors(brush.symmetry_x, brush.symmetry_y, brush.symmetry_z);
    return axes.empty() ? std::string("off") : axes + " on";
}

// What colour a voxel brush reads as: the carving ones in the danger colour,
// the ones that work toward a target rather than along the normal in the
// accent, the building ones plain. Shared by the reticle that lies on the
// surface and the flat ring the UI draws when nothing is under the pointer --
// which disagreed over whether crease carves until they were the same list.
// The switch is exhaustive so a new mode has to say which it is.
inline Rgb sculpt_brush_tint(dcc::SculptBrushMode mode) {
    switch (mode) {
    case dcc::SculptBrushMode::subtract:
    case dcc::SculptBrushMode::crease:
    case dcc::SculptBrushMode::scrape:
        return kDanger;
    case dcc::SculptBrushMode::smooth:
    case dcc::SculptBrushMode::flatten:
    case dcc::SculptBrushMode::pinch:
        return kAccent;
    case dcc::SculptBrushMode::add:
    case dcc::SculptBrushMode::inflate:
    case dcc::SculptBrushMode::clay_add:
    case dcc::SculptBrushMode::clay_strips:
    case dcc::SculptBrushMode::fill:
    case dcc::SculptBrushMode::height_stamp:
        break;
    }
    return kFg;
}

// Brush material spheres in the preview atlas: pixels each, per atlas row.
inline constexpr int kBrushPreviewPixels = 128;
inline constexpr std::size_t kBrushPreviewColumns = 8;

struct UiVertex {
    float x, y, u, v, r, g, b, a, m;
    // Liquid-glass panels (mode 4, or 5 without edge sheen/shadow):
    // half width, half height, corner
    // radius and the shadow margin the quad was grown by; (u, v) is then the
    // offset from the panel's centre.
    float sx{0.F}, sy{0.F}, sr{0.F}, ss{0.F};
};
inline void ui_image(std::vector<UiVertex> &verts, float x, float y, float w,
                     float h, float alpha = 1.F) {
    const UiVertex q[6] = {
        {x, y, 0, 0, 1, 1, 1, alpha, 3},
        {x + w, y, 1, 0, 1, 1, 1, alpha, 3},
        {x + w, y + h, 1, 1, 1, 1, 1, alpha, 3},
        {x, y, 0, 0, 1, 1, 1, alpha, 3},
        {x + w, y + h, 1, 1, 1, 1, 1, alpha, 3},
        {x, y + h, 0, 1, 1, 1, 1, alpha, 3},
    };
    verts.insert(verts.end(), q, q + 6);
}
// A frosted panel as one liquid-glass quad (UI mode 4), grown by the
// shadow's reach and carrying its own shape so the shader can find the rim.
inline constexpr float kRaisedUiGlass = 6.F;
inline constexpr float kGlassRightEdge = 7.F;
inline constexpr float kGlassLeftEdge = 8.F;
void ui_glass_quad(std::vector<UiVertex> &verts, float x, float y, float w,
                   float h, float radius, float r, float g, float b, float a,
                   float mode = 5.F);
inline void ui_rect(std::vector<UiVertex> &verts, float x, float y, float w,
                    float h, float r, float g, float b, float a,
                    float mode = 0.F) {
    if (kFlatUi && mode > 1.5F && mode < 2.5F) {
        r = flat_ui_tone(r);
        g = flat_ui_tone(g);
        b = flat_ui_tone(b);
        a = flat_ui_alpha(a);
        mode = 0.F;
    }
    // Frosted (mode 2) means liquid glass while it is on, square-cornered
    // here: the outliner, its footer and the status bar.
    if (mode > 1.5F && mode < 2.5F && kGlass.on > 0.5F && w > 2.F && h > 2.F) {
        ui_glass_quad(verts, x, y, w, h, 0.F, r, g, b, a);
        return;
    }
    const float u = 0.5F / static_cast<float>(kUiAtlasSize);
    const float v = 0.5F / static_cast<float>(kUiAtlasSize);
    const UiVertex q[6] = {
        {x, y, u, v, r, g, b, a, mode},
        {x + w, y, u, v, r, g, b, a, mode},
        {x + w, y + h, u, v, r, g, b, a, mode},
        {x, y, u, v, r, g, b, a, mode},
        {x + w, y + h, u, v, r, g, b, a, mode},
        {x, y + h, u, v, r, g, b, a, mode},
    };
    verts.insert(verts.end(), q, q + 6);
}
// A quad whose four corners each carry their own colour. The UI shader already
// interpolates the vertex colour, so the picker's gradients cost no texture
// and no extra pass.
inline void ui_grad_quad(std::vector<UiVertex> &verts, float x, float y,
                         float w, float h, Rgb top_left, Rgb top_right,
                         Rgb bottom_right, Rgb bottom_left, float a = 1.F) {
    const float u = 0.5F / static_cast<float>(kUiAtlasSize);
    const float v = 0.5F / static_cast<float>(kUiAtlasSize);
    const auto corner = [&](float px, float py, Rgb c) {
        return UiVertex{px, py, u, v, c.r, c.g, c.b, a, 0.F};
    };
    const UiVertex q[6] = {
        corner(x, y, top_left),
        corner(x + w, y, top_right),
        corner(x + w, y + h, bottom_right),
        corner(x, y, top_left),
        corner(x + w, y + h, bottom_right),
        corner(x, y + h, bottom_left),
    };
    verts.insert(verts.end(), q, q + 6);
}
void ui_round_rect(std::vector<UiVertex> &verts, float x, float y, float w,
                   float h, float radius, float r, float g, float b, float a,
                   float mode = 0.F);
// A solid dark card with a fine rim: the welcome and tutorial panels
// (src/viewport_onboarding.cpp).
void ui_card(std::vector<UiVertex> &verts, float x, float y, float w, float h,
             float radius);
// A flat colour in a rounded box whose edges the UI shader antialiases
// (UI mode 9), for marks too small for ui_round_rect's stepped corners.
void ui_soft_round_rect(std::vector<UiVertex> &verts, float x, float y,
                        float w, float h, float radius, Rgb tint, float alpha);
// A remesh voxel size's colour, in the panel and the view.
inline const Rgb &remesh_advice_ink(dcc::RemeshAdvice advice) {
    switch (advice) {
    case dcc::RemeshAdvice::good:
        return kVoxelGood;
    case dcc::RemeshAdvice::coarse:
    case dcc::RemeshAdvice::fine:
        return kCaution;
    default:
        return kDanger;
    }
}
// An on/off switch: off is grey with the knob at the left, on is blue with the
// knob at the right.
inline void ui_switch(std::vector<UiVertex> &verts, float x, float y, float w,
                      float h, bool on, bool enabled = true) {
    const float alpha = enabled ? 1.F : 0.45F;
    const auto &track = on ? kAccent : kMuted;
    ui_round_rect(verts, x, y, w, h, h * 0.5F, track.r, track.g, track.b,
                  on ? alpha : alpha * 0.45F);
    const float inset = std::max(1.5F, h * 0.1F), knob = h - 2.F * inset;
    ui_round_rect(verts, on ? x + w - inset - knob : x + inset, y + inset,
                  knob, knob, knob * 0.5F, 1.F, 1.F, 1.F, alpha);
}
inline void ui_line(std::vector<UiVertex> &verts, float x0, float y0, float x1,
                    float y1, float thickness, float r, float g, float b,
                    float a = 1.F) {
    const float u = 0.5F / static_cast<float>(kUiAtlasSize);
    const float v = 0.5F / static_cast<float>(kUiAtlasSize);
    const float dx = x1 - x0, dy = y1 - y0;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len < 1e-4F)
        return;
    const float px = -dy / len * thickness * 0.5F;
    const float py = dx / len * thickness * 0.5F;
    const UiVertex q[6] = {
        {x0 + px, y0 + py, u, v, r, g, b, a, 0},
        {x0 - px, y0 - py, u, v, r, g, b, a, 0},
        {x1 - px, y1 - py, u, v, r, g, b, a, 0},
        {x0 + px, y0 + py, u, v, r, g, b, a, 0},
        {x1 - px, y1 - py, u, v, r, g, b, a, 0},
        {x1 + px, y1 + py, u, v, r, g, b, a, 0},
    };
    verts.insert(verts.end(), q, q + 6);
}
inline void ui_triangle(std::vector<UiVertex> &verts, float x0, float y0,
                        float x1, float y1, float x2, float y2, Rgb tint,
                        float alpha) {
    const float u = 0.5F / static_cast<float>(kUiAtlasSize);
    const float v = 0.5F / static_cast<float>(kUiAtlasSize);
    verts.push_back({x0, y0, u, v, tint.r, tint.g, tint.b, alpha, 0.F});
    verts.push_back({x1, y1, u, v, tint.r, tint.g, tint.b, alpha, 0.F});
    verts.push_back({x2, y2, u, v, tint.r, tint.g, tint.b, alpha, 0.F});
}
void ui_ring(std::vector<UiVertex> &verts, float cx, float cy, float radius,
             float thickness, Rgb tint, float alpha = 1.F);
void ui_chevron_left(std::vector<UiVertex> &verts, float cx, float cy,
                     Rgb tint);
void ui_chevron(std::vector<UiVertex> &verts, float cx, float cy, bool down,
                Rgb tint);
inline void ui_icon(std::vector<UiVertex> &verts, float x, float y, float s,
                    IconRect ic, Rgb tint, float a = 1.F) {
    const float tw = static_cast<float>(kIconAtlasW),
                th = static_cast<float>(kIconAtlasH);
    const float u0 = static_cast<float>(ic.x) / tw,
                v0 = static_cast<float>(ic.y) / th;
    const float u1 = static_cast<float>(ic.x + ic.w) / tw,
                v1 = static_cast<float>(ic.y + ic.h) / th;
    const UiVertex q[6] = {
        {x, y, u0, v0, tint.r, tint.g, tint.b, a, 1},
        {x + s, y, u1, v0, tint.r, tint.g, tint.b, a, 1},
        {x + s, y + s, u1, v1, tint.r, tint.g, tint.b, a, 1},
        {x, y, u0, v0, tint.r, tint.g, tint.b, a, 1},
        {x + s, y + s, u1, v1, tint.r, tint.g, tint.b, a, 1},
        {x, y + s, u0, v1, tint.r, tint.g, tint.b, a, 1},
    };
    verts.insert(verts.end(), q, q + 6);
}
inline const FontGlyph &font_glyph(unsigned char ch,
                                   const FontGlyph *table = kFontGlyphs) {
    if (ch < 32 || ch > 126)
        ch = '?';
    return table[ch - 32];
}
// Logical width, from the same FreeType advances ui_text draws with.
inline float text_width(std::string_view text, float scale = 1.F,
                        const FontGlyph *table = kFontGlyphs) {
    float width = 0;
    for (char raw : text)
        width += ui_glyph_advance(static_cast<unsigned char>(raw), scale,
                                  table == kMonoGlyphs);
    return width;
}
#if defined(_WIN32)
IDXGIAdapter3 *open_gpu_adapter();
void query_gpu_memory(IDXGIAdapter3 *adapter, std::uint64_t &used,
                      std::uint64_t &budget);
#endif
// The line top that centres a line of text at `scale` on `centre`: the
// line box is the font's ascent and descent, and centring it puts the
// capitals in the middle too.
inline float text_top_centred(float centre, float scale = 1.F) {
    return centre - static_cast<float>(kFontLine) * 0.5F * scale;
}
void ui_text(std::vector<UiVertex> &verts, float x, float line_top,
             std::string_view text, float r, float g, float b, float a = 1.F,
             float scale = 1.F, const FontGlyph *table = kFontGlyphs);
std::string ascii_lower(std::string_view s);
std::string clip_text(std::string_view s, float max_px, float scale = 1.F,
                      const FontGlyph *table = kFontGlyphs);
// A section's title in a panel or shelf: sentence case, quiet, one look
// everywhere. `step` > 0 puts the step's number in a small round badge
// ahead of it, for panels worked top to bottom (Bake, Retopo). Returns the
// height used.
float ui_section_title(std::vector<UiVertex> &verts, float x, float y, float w,
                       std::string_view text, int step = 0);
// Text broken on spaces into lines no wider than `max_px`; a word longer
// than that keeps a line to itself.
std::vector<std::string> wrap_text(std::string_view text, float max_px,
                                   float scale);
GLuint upload_font_atlas();
GLuint upload_icon_atlas();
GLuint upload_splash_texture(int &width, int &height);
// The folder holding the running executable, or empty if it cannot be told.
std::filesystem::path executable_directory();

struct ObjectFrame {
    dcc::Vec3 center{};
    float radius{0.35F};
    dcc::Vec3 lo{}; // world-space AABB of the object's baked geometry
    dcc::Vec3 hi{};
    bool has_bounds{}; // false for empties and other geometry-less nodes
};
std::vector<ObjectFrame> compute_object_frames(const dcc::PreviewScene &scene);

// Per-object geometry and texture footprint.
//
// The exporter writes each draw's vertices as one contiguous block, so a
// draw's vertex span is exactly [min_index, max_index] over its own indices.
// Textures are shared between draws: each object counts every distinct texture
// it samples, so the per-object column deliberately sums to more than the
// scene total. `shared_ram` and `shared_vram` record how much is shared, and
// the memory breakdown reports the deduplicated scene totals.
//
// RAM is the geometry plus the CPU copy of each texture (a texture is kept in
// memory as well as on the GPU). VRAM is the same geometry plus each texture
// as the GPU holds it: `texture_vram[t]`, measured from the driver, or
// width x height x 4 where it was not measured.
struct ObjectMemory {
    std::uint64_t ram{};  // own geometry and textures' CPU copies
    std::uint64_t vram{}; // own geometry on the GPU, plus its textures
    std::uint64_t shared_ram{}, shared_vram{}; // what others also reference
    std::uint64_t total_ram{};                 // rolled up through children
    std::uint64_t total_vram{};
    std::uint64_t triangles{};
    std::uint64_t total_triangles{};
};
std::vector<ObjectMemory>
compute_object_memory(const dcc::PreviewScene &scene,
                      const std::vector<std::uint64_t> &texture_vram = {});

// The M panel's breakdown: where the process's RAM and the GPU memory it
// uses go, line by line, against what the system measures. Whatever the
// lines do not explain is a line of its own, so the column always adds up.
struct MemoryLine {
    std::string name;
    std::uint64_t bytes{};
    std::string detail; // what it is, or how it was counted
    bool heading{};     // a group's total; the lines under it make it up
};
struct MemoryReport {
    std::vector<MemoryLine> ram, vram;
    // What the system says, or 0 where it cannot be told.
    std::uint64_t ram_measured{}, vram_measured{};
    std::uint64_t ram_listed{}, vram_listed{};
    std::uint64_t at{}; // ticks when it was taken
};

// Unlit world-space lines for transform gizmos and bounding boxes. Alpha lets
// the guide fade behind geometry without a second depth pass.
GLuint overlay_program(bool points = false);
GLuint uv_overlay_program(bool points = false);
// The atlas view's own program. The packed triangles and the island borders
// are uploaded when the unwrap changes and drawn from their own buffers, so
// panning and zooming cost nothing per frame and a dense mesh does not push
// one UI triangle per mesh triangle through the UI batch.
GLuint uv_atlas_program(bool points = false);
GLuint uv_atlas_line_program();

// Moller-Trumbore, two-sided: a seam pick has to work on a surface seen from
// its back face just as well as its front. `distance` is the hit's parameter
// along `direction`, which must be normalized for it to mean world units.
inline bool ray_hits_triangle(dcc::Vec3 origin, dcc::Vec3 direction,
                              dcc::Vec3 a, dcc::Vec3 b, dcc::Vec3 c,
                              float &distance) {
    const auto ab = sub(b, a), ac = sub(c, a);
    const auto p = cross(direction, ac);
    const float det = dot(ab, p);
    if (std::fabs(det) < 1e-9F)
        return false;
    const float inv = 1.F / det;
    const auto to_origin = sub(origin, a);
    const float u = dot(to_origin, p) * inv;
    if (u < -1e-6F || u > 1.F + 1e-6F)
        return false;
    const auto q = cross(to_origin, ab);
    const float v = dot(direction, q) * inv;
    if (v < -1e-6F || u + v > 1.F + 1e-6F)
        return false;
    const float t = dot(ac, q) * inv;
    if (t <= 1e-6F)
        return false;
    distance = t;
    return true;
}

struct OverlayVertex {
    float x, y, z, r, g, b, a;
};
// The UV overlay's cached vertex (uv_overlay_program): a point in world
// space, a border's other end or a fill's first corner, and a border
// corner's signed half width in pixels (0 for fills and dots). For fills
// and dots `a` is the shortest edge nearby, negative when selected.
struct UvOverlayVertex {
    float x, y, z, r, g, b, a;
    float ox, oy, oz;
    float side;
};
// A translucent round cone, including spherical end caps. Only its visible
// side is emitted so an overlay without depth testing does not blend its
// rear faces through its front. A zero-length span previews a sphere.
void overlay_tube_ghost(std::vector<OverlayVertex> &out, dcc::Vec3 from,
                        float from_radius, dcc::Vec3 to, float to_radius,
                        dcc::Vec3 eye, Rgb tint);
inline void overlay_line(std::vector<OverlayVertex> &out, dcc::Vec3 a,
                         dcc::Vec3 b, Rgb tint, float alpha = 1.F) {
    out.push_back({a.x, a.y, a.z, tint.r, tint.g, tint.b, alpha});
    out.push_back({b.x, b.y, b.z, tint.r, tint.g, tint.b, alpha});
}
// A line as a camera-facing ribbon. GL_LINES is one pixel wide on a core
// profile -- glLineWidth beyond 1.0 is not required to be supported, and on
// the common desktop drivers it is not -- so anything that has to read as a
// deliberate mark is built from triangles instead. `half_a`/`half_b` are half
// the wanted width in world units at each end, which the caller derives from
// that end's depth so the ribbon holds a constant width in pixels.
void overlay_ribbon(std::vector<OverlayVertex> &out, dcc::Vec3 a, dcc::Vec3 b,
                    dcc::Vec3 eye, float half_a, float half_b, Rgb tint,
                    float alpha);
// A screen-facing square handle: what marks the anchor and the vertex under
// the pointer, so a seam path has visible ends rather than two invisible ones.
// `half` is half the side in world units at that depth, again so the handle is
// a fixed number of pixels across at any zoom.
void overlay_square(std::vector<OverlayVertex> &out, dcc::Vec3 center,
                    dcc::Vec3 right, dcc::Vec3 up, float half, Rgb tint,
                    float alpha);
// Twelve edges of an axis-aligned box, optionally transformed by `model`.
void overlay_box(std::vector<OverlayVertex> &out, dcc::Vec3 lo, dcc::Vec3 hi,
                 Rgb tint, float alpha, const Mat4 *model = nullptr);

struct GridVertex {
    float x, y, z, r, g, b;
};
std::vector<GridVertex> make_xy_plane_grid(float extent);

#if defined(_WIN32)
void apply_dark_win32_frame(HWND hwnd);
#endif
// Put the window in front once startup has finished. Created hidden, it
// misses the focus Windows grants a new process, and a later ShowWindow
// does not take it back.
void raise_viewport_window(SDL_Window *window);

GLuint upload_texture(const dcc::PreviewTexture &tex);

// ---------------------------------------------------------------------------
// Real-time PBR and GPU paint resources
// ---------------------------------------------------------------------------

inline std::uint8_t to_byte(float value) {
    return static_cast<std::uint8_t>(
        std::lround(std::clamp(value, 0.F, 1.F) * 255.F));
}
inline std::uint32_t pack_rgba(std::uint8_t r, std::uint8_t g, std::uint8_t b,
                               std::uint8_t a) {
    return (static_cast<std::uint32_t>(r) << 24) |
           (static_cast<std::uint32_t>(g) << 16) |
           (static_cast<std::uint32_t>(b) << 8) |
           static_cast<std::uint32_t>(a);
}
// Every draw needs a texture in every channel slot. A scene with thousands of
// untextured draws must not allocate thousands of textures, so constants are
// shared by value: an imported scene typically collapses to a handful.
class ConstantTextures {
  public:
    GLuint get(std::uint32_t packed) {
        const auto found = cache_.find(packed);
        if (found != cache_.end())
            return found->second;
        const std::uint8_t texel[4]{
            static_cast<std::uint8_t>((packed >> 24) & 0xFFU),
            static_cast<std::uint8_t>((packed >> 16) & 0xFFU),
            static_cast<std::uint8_t>((packed >> 8) & 0xFFU),
            static_cast<std::uint8_t>(packed & 0xFFU)};
        GLuint id{};
        glGenTextures(1, &id);
        glBindTexture(GL_TEXTURE_2D, id);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, texel);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        cache_.emplace(packed, id);
        return id;
    }
    void release() {
        for (auto &entry : cache_)
            glDeleteTextures(1, &entry.second);
        cache_.clear();
    }
    [[nodiscard]] std::size_t size() const { return cache_.size(); }
    [[nodiscard]] const std::map<std::uint32_t, GLuint> &all() const {
        return cache_;
    }

  private:
    std::map<std::uint32_t, GLuint> cache_;
};

// The environment is generated, never loaded: shipping an .hdr would put a
// large binary in the repo for something an analytic sky covers.
constexpr std::uint32_t kEnvWidth = 256, kEnvHeight = 128, kEnvMips = 6;
constexpr std::uint32_t kBrdfLutSize = 64, kBrdfLutSamples = 256;

struct Environment {
    GLuint map{}; // prefiltered equirect chain, roughness = mip / (mips - 1)
    GLuint brdf_lut{}; // split-sum scale and bias for F0
    int mip_count{};
    dcc::Sh9 probe{}; // diffuse irradiance, evaluated in the shader
};

Environment build_environment();
void upload_environment(Environment &env, std::vector<float> base);
std::array<std::uint32_t, 2> environment_size();

// Depth-only pass from the strongest directional light.
GLuint shadow_program();

constexpr int kShadowResolution = 2048;
void make_shadow_target(GLuint &fbo, GLuint &tex, int size);

// Positive linear view-space depth of the front surface, the value
// formwright_visible_surface expects, cleared to dcc::kPaintClearDepth.
// The selection outline, in two passes. Pass one fills a mask: every visible
// draw writes depth so the selected object is occluded exactly as it is on
// screen, but only a selected draw writes 1 into red. Pass two is a
// screen-space edge find over that mask.
//
// A scaled-hull outline -- the other usual approach -- was rejected: pushing
// vertices along their normals makes the band's width depend on the object's
// shape, it breaks on anything concave, and it cannot draw the internal
// silhouette a torus seen face-on has. Blender's is a mask edge, and so is
// this.
GLuint outline_mask_program();

GLuint outline_program();

GLuint paint_depth_program();
GLuint stencil_overlay_program();

// Seeds one paint target from the draw's authored content, so entering paint
// mode never wipes a material.
GLuint channel_seed_program();
GLuint triplanar_fill_program();

// The dab pass, following the Impasto design: rasterise in UV space so every
// covered fragment is one texel, and let each fragment project its own world
// position for the screen-space brush test. No ray casting, no picking buffer.
//
// One pass stamps a whole batch of dabs. Drawing the mesh once per dab made a
// brisk drag rasterise the object's entire UV space tens of times a frame, and
// on a million-triangle object that is the whole cost of painting. Sequential
// premultiplied "over" of dabs sharing one colour is exactly one "over" whose
// alpha is 1 - prod(1 - a_i), so the batch is not an approximation: it lands
// the same pixels the old loop did. dcc::batch_coverage is its CPU twin.
//
// `coverage_only` compiles the same predicate into a single R8 output: that is
// how the undo path learns which tiles a batch reaches, instead of projecting
// every triangle on the CPU. Sharing the source is what makes the two agree.
GLuint paint_dab_program(bool coverage_only);

// Max-reduces an R8 coverage texture by `factor` in each axis. Two of these
// turn the full-resolution dab footprint into one texel per undo tile: the
// reduction is a maximum, so a single touched texel keeps its tile, which a
// mipmap average would quantise straight back to zero at 8 bits.
GLuint coverage_reduce_program();
GLuint paint_screen_uv_program();
GLuint paint_fill_program();
// Paint tools. Paint lays the brush values down; the others rework what the
// layer already holds, or fill a whole UV island.
enum class PaintTool : std::uint8_t {
    paint,
    blur,
    sharpen,
    smudge,
    clone,
    fill,
    // Takes the selected layer's paint away in the armed channels, so the
    // layers below show through. A rework tool: the shader's tool 6.
    erase,
    count
};
constexpr const char *kPaintToolNames[]{
    "paint", "blur", "sharpen", "smudge", "clone", "fill bucket", "erase"};

// Flattens the visible layer stack into the channel targets the mesh shader
// samples. Layer textures hold premultiplied alpha, so one multiply by the
// layer's alpha is the whole per-layer term and the blend mode lives entirely
// in the fixed-function blend equation.
//
// The composite the mesh shader samples. The shaders live in a header because
// the GPU test pins the gutter rules -- occupied islands untouched, at most
// two texels of borrowing, premultiplied alpha preserved -- and a copy here
// would drift out from under them.
GLuint layer_composite_program();
// Which atlas texels the object actually occupies, rasterised straight in UV
// space. This is the input the gutter needs and the one thing the composite
// cannot derive for itself: an empty texel and a texel painted black are the
// same colour.
GLuint uv_mask_program();

// A paint session owns one render target per channel for one object. The
// targets bind into the same slots the mesh shader already samples, which is
// what makes a stroke show up in the lit preview with no CPU round-trip.
// Painting lands in the active layer; the session targets are the composite of
// the visible stack, matching dcc::PbrMaterialDocument::composite for the
// flat, unmasked, ungrouped subset the viewport exposes.
constexpr int kPaintResolution = 2048;
constexpr int kPaintResolutions[3]{1024, 2048, 4096};
struct PaintLayer {
    // A layer has a mask when it has a stack. The textures can outlive the
    // stack -- undoing Ctrl+M keeps them, dormant, for redo -- and are then
    // read by nothing.
    [[nodiscard]] bool has_mask() const {
        return mask != 0 && mask_stack.has_value();
    }
    // Unique within the session and never reused, so an undo record names
    // this layer wherever the stack has moved it (dcc::LayerOrder).
    std::uint32_t id{};
    std::string name;
    bool visible{true};
    float opacity{1.F};
    dcc::LayerBlend blend{dcc::LayerBlend::normal};
    // Page 0's framebuffer (the core channels and the mask) and page 1's
    // (the subchannels); page_fbo picks one.
    GLuint fbo{};
    GLuint fbo_extra{};
    ChannelSet tex{};
    std::array<bool, kChannelCount> authored{};
    // The layer mask as a stack of effects (dcc::MaskStack). `mask` is the
    // flattened result the composite samples, gray in red; `mask_paint` is
    // what the stack's paint effects read -- premultiplied, alpha the painted
    // coverage -- hung on the layer FBO as attachment kMaskAttachment so a dab
    // reaches it through the same framebuffer. Both 0 for no mask.
    GLuint mask{};
    GLuint mask_paint{};
    bool mask_enabled{true};
    std::optional<dcc::MaskStack> mask_stack;
    // One texture per effect: a generator's rendered mask, 0 otherwise.
    // Rebuilt when the stack or the bake changes.
    std::vector<GLuint> effect_cache;
    std::uint64_t effect_bake{};
    bool effect_dirty{true};
    // Anchor effects read other layers; set when those may have changed, it
    // re-renders just the anchors' entries of effect_cache.
    bool anchor_dirty{true};
    // A fill layer: the material graph its channels were rendered from, the
    // name it was picked by, its repeats, and how it is laid on the mesh.
    std::string fill;
    std::string fill_name;
    float fill_scale{1.F};
    dcc::FillProjection fill_projection{dcc::FillProjection::uv};
    float fill_sharpness{dcc::kDefaultTriplanarSharpness};
    // Set when undo hands the layer back an earlier fill: its channels are
    // stale until the viewport renders the graph again.
    bool fill_dirty{};
    // A filter layer: no texels of its own, it changes the stack below in the
    // channels `authored` marks. Its textures exist but are never read.
    std::optional<dcc::LayerFilter> filter;
    // The layer a high-poly bake writes its normal and height into.
    bool baked_details{};
    // A folder (dcc/layer_folders.hpp): no texels, no mask; its visibility
    // and opacity pass to the layers it holds. `parent` is the id of the
    // folder holding this layer, 0 at the top level.
    bool folder{};
    std::uint32_t parent{};
    // Per channel: does the layer contribute it, and how much (0..1, times
    // its opacity). Off keeps the influence for when it is switched back on.
    std::array<bool, kChannelCount> channel_on{true, true, true, true, true,
                                               true, true, true, true, true};
    std::array<float, kChannelCount> influence{1.F, 1.F, 1.F, 1.F, 1.F,
                                               1.F, 1.F, 1.F, 1.F, 1.F};
    [[nodiscard]] float channel_weight(std::size_t c) const {
        return c < kChannelCount && channel_on[c] ? influence[c] : 0.F;
    }
    // Fills and filters own their channels; strokes only reach their mask.
    [[nodiscard]] bool procedural() const {
        return !fill.empty() || filter.has_value() || folder;
    }
};
// "base_color" or "Base Color" -> "Base color": underscores to spaces and
// only the first word capitalised, the UI's sentence case.
inline std::string sentence_case_name(std::string_view name) {
    std::string out(name);
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (out[i] == '_')
            out[i] = ' ';
        else if (i > 0 && out[i] >= 'A' && out[i] <= 'Z')
            out[i] = static_cast<char>(out[i] - 'A' + 'a');
    }
    if (!out.empty() && out[0] >= 'a' && out[0] <= 'z')
        out[0] = static_cast<char>(out[0] - 'a' + 'A');
    return out;
}
// The channels a layer holds, Impasto's way: a letter for each of B R M N H,
// then "E(n)" and "SS(n)" for how many of the emission and subsurface
// channels it holds -- "BR E(2) SS(1)". `gap` goes between the letters.
inline std::string layer_channel_letters(const PaintLayer &layer,
                                         const char *gap = "") {
    static constexpr char kLetters[] = "BRMNH";
    std::string out;
    if (layer.folder)
        return out;
    for (std::size_t c = 0; c < 5; ++c)
        if (layer.authored[c]) {
            if (!out.empty())
                out += gap;
            out += kLetters[c];
        }
    int counts[3]{};
    for (std::size_t c = 0; c < kChannelCount; ++c)
        if (layer.authored[c])
            ++counts[channel_group(c)];
    for (const auto &[group, label] :
         {std::pair{1, "E("}, std::pair{2, "SS("}})
        if (counts[group] > 0) {
            if (!out.empty())
                out += ' ';
            out += label + std::to_string(counts[group]) + ')';
        }
    return out;
}
// Undo tile keys address a layer's channels and then its mask.
constexpr std::size_t kMaskSlot = kChannelCount;
constexpr std::size_t kLayerSlots = kChannelCount + 1;
// Reducing the full-resolution dab footprint to one texel per undo tile takes
// two max passes: `resolution` -> `resolution / 8` -> `resolution / 128`. Both
// factors divide every supported resolution exactly.
constexpr int kCoverageFirstFactor = 8;
constexpr int kCoverageSecondFactor =
    static_cast<int>(dcc::kPaintUndoTileSize) / kCoverageFirstFactor;
// --- island-border skirt ----------------------------------------------------
// Texel-centre rasterisation drops the half-texel band along every UV island
// edge: no fragment, no paint, and bilinear sampling on the mesh then drags
// the unpainted value across the cut as a hard line. The projective dab pass
// is blind at the same places for a second reason -- a fold rolling away from
// the camera fails formwright_visible_surface on its far side, so a stroke over
// an edge paints the face it can see and leaves the other bare. One band of
// quads hugging each island border answers both, because a skirt fragment
// carries a world position on that border's own 3D run, which is on the
// visible surface exactly when the fold is.
//
// It reuses paint_dab_program verbatim: the dab vertex shader reads only
// a_position and a_uv, so a skirt vertex is the same pair.
//
// The band reaches kPaintSkirtGutterTexels outward, enough for the bilinear
// footprint of an unmipped paint texture, and kPaintSkirtInsetTexels inward so
// float error in the offset cannot open a gap against the mesh pass. That
// inward overlap is only safe because of the stencil in submit_batches: the
// blend is a premultiplied "over", so a texel covered twice lands at
// 1-(1-f)^2 instead of f -- a bright line along every island edge, which is
// worse than the seam it set out to fix.
constexpr float kPaintSkirtGutterTexels = 2.F;
constexpr float kPaintSkirtInsetTexels = 0.5F;
struct SkirtVertex {
    dcc::Vec3 position{};
    float u{}, v{};
    // The border vertex's own normal, for the tri-planar fill; the dab pass
    // reads no normal.
    dcc::Vec3 normal{};
};
// What a click while picking freeze regions selects: the UV island, the
// material slot (the object's draw) or the face set under the pointer.
enum class PaintFreezeBy : std::uint8_t {
    uv_island,
    material,
    face_set,
    count
};
struct PaintFreezeRegion {
    PaintFreezeBy by{};
    std::uint32_t id{};
    auto operator<=>(const PaintFreezeRegion &) const = default;
};
[[nodiscard]] constexpr const char *paint_freeze_by_name(PaintFreezeBy by) {
    return by == PaintFreezeBy::material   ? "material"
           : by == PaintFreezeBy::face_set ? "face set"
                                           : "UV island";
}
struct PaintSession {
    int object{-1};
    int resolution{kPaintResolution};
    GLuint fbo{};
    GLuint fbo_extra{};
    ChannelSet tex{};
    // Where the coverage pass rasterises, and the two-step reduction to a tile
    // mask small enough to read back without noticing.
    GLuint coverage_fbo{}, coverage_tex{};
    GLuint reduce_fbo[2]{}, reduce_tex[2]{};
    int coverage_resolution{};
    // The border skirt, and the stencil that keeps it from blending twice.
    // Both are sized in texels, so both are rebuilt when the resolution moves;
    // the skirt also follows the painted object and the mesh itself.
    GLuint skirt_vao{}, skirt_vbo{};
    GLsizei skirt_vertices{};
    int skirt_object{-1}, skirt_resolution{};
    std::uint64_t skirt_revision{};
    GLuint stencil_rb{};
    int stencil_resolution{};
    // UV coverage for the composite's gutter. Rebuilt on the same triggers as
    // the skirt, plus the skirt itself: the band the skirt paints is occupied
    // atlas too, and padding over it would undo the seam fix.
    GLuint uv_mask_fbo{}, uv_mask_tex{};
    int uv_mask_object{-1}, uv_mask_resolution{};
    std::uint64_t uv_mask_revision{};
    bool uv_mask_skirt{}, uv_mask_ready{};
    // The second composite set the layer stack ping-pongs through: each
    // layer reads what is below it from one set and writes the other.
    GLuint scratch_fbo{};
    GLuint scratch_fbo_extra{};
    // A spatial filter's row and column pass targets (ensure_filter_blur).
    GLuint blur_fbo{};
    std::array<GLuint, 2> blur_tex{};
    int blur_resolution{};
    ChannelSet scratch_tex{};
    int scratch_resolution{};
    // The composite of every shown layer below the active one, as the last
    // full composite left it (composite_paint_layers). While a stroke paints
    // the active layer, a partial composite starts there instead of blending
    // the whole stack again. `below_key` is what it was built from; it is
    // used only while that still matches.
    GLuint below_fbo{};
    GLuint below_fbo_extra{};
    ChannelSet below_tex{};
    int below_resolution{};
    std::vector<std::uint64_t> below_key;
    std::vector<PaintLayer> layers;
    std::size_t active_layer{};
    // Deleted layers some undo record can still bring back, textures and
    // all. Viewport::collect_removed_layers frees the rest.
    std::vector<PaintLayer> removed;
    std::uint32_t next_layer_id{};
    // The history position anchors were last evaluated at: anything that
    // changes a layer is a record, so a new position is what re-runs them.
    std::array<std::uint64_t, 3> anchor_mark{};
    bool composite_dirty{true};
    // Strokes land on the active layer's mask rather than its channels, in
    // white (reveal) or black (hide).
    bool mask_target{};
    bool mask_white{true};
    // Mesh maps baked for the painted object, fed to fill layers and mask
    // generators; empty until the first Ctrl+G, stale when the mesh moves.
    std::map<std::string, dcc::GraphImage> bake;
    std::uint64_t bake_revision{}, bake_transform_revision{},
        bake_generation{};
    int bake_resolution{};
    int bake_object{-1};
    // The high-poly source the bake casts against: another object in the
    // scene, or -1 for the painted object itself. `bake_source_used` is what
    // the current bake was made with.
    int bake_source{-1};
    int bake_source_used{-2};
    std::size_t generator{};
    // Ctrl+Shift+I: the next click on the object picks an ID mask region.
    bool id_picking{};
    // The freeze: regions of the painted object no stroke or bucket fill
    // reaches, whichever layer or mask is being painted. It is held as the
    // regions picked (Ctrl+Alt+I) and an invert flag (Ctrl+Alt+M), and
    // rasterised in UV space into `freeze_tex` (1 frozen) when the regions,
    // the mesh or the resolution change. Not saved with the project.
    std::vector<PaintFreezeRegion> freeze_regions;
    bool freeze_invert{};
    bool freeze_on{true};
    bool freeze_picking{};
    PaintFreezeBy freeze_by{PaintFreezeBy::uv_island};
    GLuint freeze_fbo{}, freeze_tex{};
    bool freeze_dirty{true};
    int freeze_resolution{};
    std::uint64_t freeze_revision{};
    // The UV islands of the painted object's triangles, in draw order, for
    // picking and rasterising island regions; rebuilt when the mesh moves.
    std::vector<std::uint32_t> freeze_islands;
    std::uint64_t freeze_islands_revision{~0ULL};
    // Whether strokes are held back right now: on, and anything frozen.
    [[nodiscard]] bool freezing() const {
        return freeze_on && (freeze_invert || !freeze_regions.empty());
    }
    // The brush being off does not mean the paint is gone. `active()` says the
    // session owns textures the mesh shader is sampling; `brush_on` says the
    // pointer is a brush right now. Leaving paint mode used to destroy the
    // session, which silently threw away every unsaved stroke.
    bool brush_on{true};
    // A Game-Ready Copy's Base seed, kept with its stack (PaintedTextureSet
    // ::seed): the copy's own maps as Paint first seeded from them.
    std::vector<dcc::PaintedChannel> seed;
    [[nodiscard]] bool active() const { return object >= 0 && fbo != 0; }
    [[nodiscard]] bool painting() const { return active() && brush_on; }
    [[nodiscard]] PaintLayer *layer() {
        return active_layer < layers.size() ? &layers[active_layer] : nullptr;
    }
    // The stack's layer or a removed one, by id.
    [[nodiscard]] PaintLayer *find_layer(std::uint32_t id) {
        for (auto *pool : {&layers, &removed})
            for (auto &layer : *pool)
                if (layer.id == id)
                    return &layer;
        return nullptr;
    }
};
void destroy_paint_layer(PaintLayer &layer);
void destroy_paint_coverage(PaintSession &session);
void destroy_paint_skirt(PaintSession &session);
void destroy_paint_uv_mask(PaintSession &session);
void destroy_paint_stencil(PaintSession &session);
void destroy_paint_freeze(PaintSession &session);
// The freeze's programs: triangles in UV space in one flat value, and the
// pass that turns the picked and occupied coverage into the freeze map.
GLuint paint_freeze_raster_program();
GLuint paint_freeze_finish_program();
// The composite's second target set, rebuilt when the resolution moves.
bool ensure_paint_scratch(PaintSession &session);
// The below-active composite cache's set, at the session's resolution.
bool ensure_paint_below(PaintSession &session);
bool ensure_filter_blur(PaintSession &session);
void destroy_filter_blur(PaintSession &session);
GLuint filter_blur_program();
GLuint filter_spatial_program();
// Gives a layer mask targets of the session's size: a white flattened mask
// and a transparent paint texture on attachment kMaskAttachment.
bool make_layer_mask(PaintLayer &layer, int size);
// Flattens a mask stack: one pass over up to kMaskEffectLimit effects.
constexpr std::size_t kMaskEffectLimit = 8;
GLuint mask_combine_program();
GLuint anchor_program();
void destroy_paint_session(PaintSession &session);
// Runs the driver on this thread for the next `frames` swaps (see
// gl_hold_serial in viewport_gl.cpp); gl_serial_tick counts a swap.
void gl_hold_serial(int frames);
void gl_serial_tick();
// One R8 render target plus its reduction chain, rebuilt only when the session
// resolution changes. R8 keeps the full-resolution buffer at a quarter of one
// channel; the readback at the end of the chain is a few hundred bytes.
bool make_coverage_target(GLuint &fbo, GLuint &tex, int size);
bool ensure_paint_coverage(PaintSession &session);
// A DEPTH24_STENCIL8 renderbuffer shared by every layer FBO -- they are all
// the session resolution, and only one of them is ever the dab target at a
// time.
bool ensure_paint_stencil(PaintSession &session);
// Two triangles per island border edge, spanning the band from half a texel
// inside the border to kPaintSkirtGutterTexels outside it. Both corners at a
// given end of the edge carry that end's 3D position, so a fragment at
// parameter t along the band interpolates to p0 + t*(p1-p0): a point on the
// border's own 3D run, which is what makes the screen-space brush test and the
// depth test mean the right thing there.
bool build_paint_skirt(PaintSession &session, const dcc::PreviewScene &scene,
                       int object, std::uint64_t revision);
// Rasterise the object's UV layout, and the skirt's band with it, into a
// one-channel mask. Everything the two paint passes can reach counts as
// occupied; what is left is the empty atlas the composite's gutter fills, so
// the gutter can never pull a texel back over painted work. Position is
// irrelevant here -- the mask shader emits a_uv as clip space, so the model
// matrix and the camera do not enter into it.
// One object's triangle indices, gathered across its draws.
std::vector<std::uint32_t> object_indices(const dcc::PreviewScene &scene,
                                          int object);
// The mesh's UVs, as the seam derivations want them.
std::vector<dcc::SeamVertex>
scene_seam_vertices(const dcc::PreviewScene &scene);
// How much of the unit square the unwrap covers, sampled at texel centres the
// way the GPU mask is, so the two agree. Deliberately on the CPU and at a
// fixed grid: the question is asked about an unwrap, and an unwrap is worth
// checking before there is any paint session to own an atlas. Overlapping
// islands count once, and anything outside 0..1 is not counted at all -- both
// are what "wasted texture" means here.
constexpr int kUvCoverageGrid = 512;
float uv_atlas_coverage(const dcc::PreviewScene &scene,
                        std::span<const std::uint32_t> indices,
                        std::vector<std::uint8_t> *grid_out);
// A point through an object's edit transform, so an overlay derived from the
// baked world-space geometry still lands on the mesh after it is moved.
inline dcc::Vec3 mat4_point(const Mat4 &model, dcc::Vec3 p) {
    const auto &m = model.m;
    return {m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12],
            m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
            m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]};
}
inline dcc::Vec3 mat4_vector(const Mat4 &model, dcc::Vec3 p) {
    const auto &m = model.m;
    return {m[0] * p.x + m[4] * p.y + m[8] * p.z,
            m[1] * p.x + m[5] * p.y + m[9] * p.z,
            m[2] * p.x + m[6] * p.y + m[10] * p.z};
}
// The sculpted object's origin and axes, which symmetry mirrors about, as
// Blender does: its world origin, and its axis directions made orthonormal
// (scale does not move a mirror plane through the origin; shear is dropped).
inline dcc::SymmetryFrame symmetry_frame_of(const Mat4 &model) {
    const auto &m = model.m;
    const auto unit = [](dcc::Vec3 v) {
        const float l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
        return l > 0.F ? dcc::Vec3{v.x / l, v.y / l, v.z / l} : dcc::Vec3{};
    };
    const auto dot = [](dcc::Vec3 a, dcc::Vec3 b) {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    };
    const auto less = [&](dcc::Vec3 a, dcc::Vec3 b) {
        const float d = dot(a, b);
        return dcc::Vec3{a.x - b.x * d, a.y - b.y * d, a.z - b.z * d};
    };
    dcc::SymmetryFrame frame;
    const auto x = unit({m[0], m[1], m[2]});
    const auto y = unit(less({m[4], m[5], m[6]}, x));
    const dcc::Vec3 z{x.y * y.z - x.z * y.y, x.z * y.x - x.x * y.z,
                      x.x * y.y - x.y * y.x};
    if (dot(x, x) < .5F || dot(y, y) < .5F)
        return frame; // degenerate: the world frame
    frame.origin = {m[12], m[13], m[14]};
    frame.axes = {x, y, z};
    return frame;
}
// A rigid frame as the matrix that carries its coordinates into the world.
inline Mat4 frame_matrix(const dcc::SymmetryFrame &frame) {
    Mat4 out;
    for (std::size_t c = 0; c < 3; ++c) {
        out.m[c * 4] = frame.axes[c].x;
        out.m[c * 4 + 1] = frame.axes[c].y;
        out.m[c * 4 + 2] = frame.axes[c].z;
        out.m[c * 4 + 3] = 0.F;
    }
    out.m[12] = frame.origin.x;
    out.m[13] = frame.origin.y;
    out.m[14] = frame.origin.z;
    out.m[15] = 1.F;
    return out;
}
// A world mesh in a frame's own coordinates, and back.
inline dcc::Mesh mesh_into_frame(dcc::Mesh mesh,
                                 const dcc::SymmetryFrame &frame) {
    for (auto &vertex : mesh.vertices) {
        vertex.position = frame.local_point(vertex.position);
        vertex.normal = frame.local_vector(vertex.normal);
    }
    return mesh;
}
inline dcc::Mesh mesh_out_of_frame(dcc::Mesh mesh,
                                   const dcc::SymmetryFrame &frame) {
    for (auto &vertex : mesh.vertices) {
        vertex.position = frame.world_point(vertex.position);
        vertex.normal = frame.world_vector(vertex.normal);
    }
    return mesh;
}
inline Mat4 inverse_affine(const Mat4 &model) {
    const float a = model.m[0], b = model.m[4], c = model.m[8];
    const float d = model.m[1], e = model.m[5], f = model.m[9];
    const float g = model.m[2], h = model.m[6], i = model.m[10];
    const float det =
        a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (std::fabs(det) < 1e-12F)
        return Mat4{};
    const float inv = 1.F / det;
    Mat4 out;
    out.m[0] = (e * i - f * h) * inv;
    out.m[1] = (f * g - d * i) * inv;
    out.m[2] = (d * h - e * g) * inv;
    out.m[4] = (c * h - b * i) * inv;
    out.m[5] = (a * i - c * g) * inv;
    out.m[6] = (b * g - a * h) * inv;
    out.m[8] = (b * f - c * e) * inv;
    out.m[9] = (c * d - a * f) * inv;
    out.m[10] = (a * e - b * d) * inv;
    out.m[12] = -(out.m[0] * model.m[12] + out.m[4] * model.m[13] +
                  out.m[8] * model.m[14]);
    out.m[13] = -(out.m[1] * model.m[12] + out.m[5] * model.m[13] +
                  out.m[9] * model.m[14]);
    out.m[14] = -(out.m[2] * model.m[12] + out.m[6] * model.m[13] +
                  out.m[10] * model.m[14]);
    return out;
}
bool build_paint_uv_mask(PaintSession &session, const dcc::PreviewScene &scene,
                         int object, std::uint64_t revision, bool skirt_ready,
                         GLuint mask_pipe, GLuint mesh_vao);
// One channel target: RGBA8, wrapped and filtered like the authored maps it
// substitutes for.
GLuint make_paint_channel_texture(int size, bool wide = false);
// Normal and height carry 16 bits a component: at 8, a height ramp across
// a 2K atlas steps every eight texels and the lighting shows each step.
// Emission strength and subsurface scale are wide too: 0..1 spans a long
// range for them, and 8 bits would step visibly.
constexpr bool channel_is_wide(std::size_t channel) {
    return channel == kChNormal || channel == kChHeight ||
           channel == kChEmissionStrength || channel == kChSubsurfaceScale;
}
// A new layer starts fully transparent, so the stack below it shows through
// until something is painted.
// `lazy` makes base colour only; ensure_layer_channels adds the others when
// something first writes them (FORMWRIGHT_PAINT_EAGER_CHANNELS makes every
// layer whole, the reference that is checked against).
bool make_paint_layer(PaintLayer &layer, std::string name, int size,
                      bool lazy = false);
// Channels a layer has not been given yet read as transparent zero, which is
// what a fresh, cleared texture holds: until a write needs one, it costs no
// memory. `channels` is a bit per channel; each missing one is made, cleared
// and attached, and the layer's framebuffers rebuilt. False on failure.
bool ensure_layer_channels(PaintLayer &layer, std::uint32_t channels,
                           int size);
inline constexpr std::uint32_t kAllChannels = (1U << kChannelCount) - 1U;
// The draw buffers of a layer's page, with GL_NONE where a channel has no
// texture yet: GL 3.3 counts a draw buffer naming an empty attachment as an
// incomplete framebuffer.
void layer_draw_buffers(const PaintLayer &layer, std::size_t page);
// A channel's texture to sample, or a 1x1 transparent one in its place.
GLuint layer_texture(const PaintLayer &layer, std::size_t channel);
// Draw buffers for a page's channels: attachment i for slot i.
void page_draw_buffers(std::size_t page);
// A framebuffer with `page`'s channels of `tex` attached and drawn to,
// cleared to transparent when `clear`; 0 if incomplete. Leaves it bound.
GLuint make_page_fbo(const ChannelSet &tex, std::size_t page, bool clear);
// A target's framebuffer for a page.
inline GLuint page_fbo(GLuint core, GLuint extra, std::size_t page) {
    return page == 0 ? core : extra;
}

// A layer's procedural parameters -- blend, opacity, fill graph and repeats,
// mask stack -- as one opaque string for the undo history. Texels are not in
// it: a fill layer's channels and every mask are re-derived from these.
[[nodiscard]] std::string layer_procedural_state(const PaintLayer &layer);
// Puts the parameters back and marks what has to be re-derived. Throws,
// leaving the layer untouched, on a malformed state.
void apply_layer_procedural_state(PaintLayer &layer, const std::string &state);
// The stack's shape as an undo state, and putting one back: layers it lists
// come out of `removed` if they were deleted, and layers it does not list go
// into it. Throws, changing nothing, if it lists a layer that is gone.
[[nodiscard]] dcc::LayerOrder current_layer_order(const PaintSession &session);
void apply_layer_order(PaintSession &session, const dcc::LayerOrder &order);

// Tile storage for the undo history. A key's channel field is
// layer id * kLayerSlots + slot, slot being a channel or kMaskSlot, so a
// record restores the layer it was painted on even after the active layer
// changes or the stack is rearranged.
class GlPaintTileBackend final : public dcc::TilePaintBackend {
  public:
    explicit GlPaintTileBackend(PaintSession &session) : session_(&session) {}
    [[nodiscard]] static bool wide(const dcc::TileKey &key) {
        const std::size_t slot = key.channel % kLayerSlots;
        return slot != kMaskSlot && channel_is_wide(slot);
    }
    [[nodiscard]] std::size_t
    snapshot_byte_size(const dcc::TileKey &key) const override {
        return static_cast<std::size_t>(key.width) * key.height *
               (wide(key) ? 8U : 4U);
    }
    [[nodiscard]] dcc::TileSnapshot
    capture_tile(const dcc::TileKey &key) override {
        dcc::TileSnapshot out(snapshot_byte_size(key));
        const auto *layer = resolve(key);
        if (layer == nullptr)
            return out;
        // The mask hangs on page 0's framebuffer; a channel on its page's.
        const std::size_t slot = key.channel % kLayerSlots;
        // A channel never written has no texture yet: its texels are zero.
        if (slot != kMaskSlot && layer->tex[slot] == 0)
            return out;
        const std::size_t page = slot == kMaskSlot ? 0 : slot / kPageChannels;
        glBindFramebuffer(GL_READ_FRAMEBUFFER,
                          page_fbo(layer->fbo, layer->fbo_extra, page));
        glReadBuffer(static_cast<GLenum>(
            GL_COLOR_ATTACHMENT0 +
            (slot == kMaskSlot ? kMaskAttachment : slot % kPageChannels)));
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(static_cast<GLint>(key.x), static_cast<GLint>(key.y),
                     static_cast<GLsizei>(key.width),
                     static_cast<GLsizei>(key.height), GL_RGBA,
                     wide(key) ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE,
                     out.data());
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        return out;
    }
    // Adjacent tiles on one channel row become a single rectangular read. A
    // stroke's first flush names hundreds of tiles, and glReadPixels is a
    // round-trip each time; coalescing the runs is what keeps that flush off
    // the frame budget on a fragmented atlas.
    // One batch, read through a pixel buffer and collected at once: a single
    // wait for every run instead of one stalled read per run.
    [[nodiscard]] std::vector<dcc::TileSnapshot>
    capture_tiles(std::span<const dcc::TileKey> keys) override {
        return finish_capture(begin_capture(keys));
    }
    // The reads go into a pixel buffer behind a fence, queued after the work
    // already submitted and before the next dab, so they hold the texels as
    // they stood here -- and the stroke does not wait for them.
    [[nodiscard]] std::uint64_t
    begin_capture(std::span<const dcc::TileKey> keys) override;
    [[nodiscard]] std::vector<dcc::TileSnapshot>
    finish_capture(std::uint64_t ticket) override;
    void drop_capture(std::uint64_t ticket) noexcept override;
    [[nodiscard]] bool capture_ready(std::uint64_t ticket) override;
    void restore_tile(const dcc::TileKey &key,
                      const dcc::TileSnapshot &snapshot) override {
        auto *layer = session_->find_layer(
            static_cast<std::uint32_t>(key.channel / kLayerSlots));
        if (layer == nullptr || snapshot.size() != snapshot_byte_size(key))
            return;
        const std::size_t slot = key.channel % kLayerSlots;
        // Zeros into a channel that has no texture leave it as it reads;
        // anything else needs the texture made first.
        if (slot != kMaskSlot && layer->tex[slot] == 0) {
            if (std::ranges::all_of(snapshot,
                                    [](std::uint8_t b) { return b == 0; }))
                return;
            if (!ensure_layer_channels(*layer, 1U << slot,
                                       session_->resolution))
                return;
        }
        glBindTexture(GL_TEXTURE_2D, slot == kMaskSlot ? layer->mask_paint
                                                       : layer->tex[slot]);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexSubImage2D(
            GL_TEXTURE_2D, 0, static_cast<GLint>(key.x),
            static_cast<GLint>(key.y), static_cast<GLsizei>(key.width),
            static_cast<GLsizei>(key.height), GL_RGBA,
            wide(key) ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE, snapshot.data());
    }

    // A state's target is the layer index.
    // A state's target is a layer id, or the stack's order.
    void restore_state(std::uint32_t target,
                       const std::string &state) override {
        if (target == dcc::kLayerOrderTarget) {
            apply_layer_order(*session_, dcc::decode_layer_order(state));
        } else {
            auto *layer = session_->find_layer(target);
            if (layer == nullptr)
                throw std::out_of_range("undo names a layer that is gone");
            apply_layer_procedural_state(*layer, state);
        }
        session_->composite_dirty = true;
    }

  private:
    [[nodiscard]] const PaintLayer *resolve(const dcc::TileKey &key) const {
        return session_->find_layer(
            static_cast<std::uint32_t>(key.channel / kLayerSlots));
    }
    struct Capture {
        GLuint pbo{};
        GLsync fence{};
        std::size_t keys{};
        struct Run {
            dcc::TileKey rect;
            std::size_t offset{}, bpp{};
            bool read{};
            std::vector<std::size_t> members;
        };
        std::vector<Run> runs;
        std::vector<dcc::TileKey> key_list;
    };
    PaintSession *session_{};
    std::map<std::uint64_t, Capture> captures_;
    std::uint64_t next_capture_{1};
};

void make_paint_depth_target(GLuint &fbo, GLuint &color, GLuint &depth, int w,
                             int h);
// Eight swatches. Colour channels take the RGB directly; scalar channels take
// the ramp position, so one key covers "pick a colour" and "pick a value".
constexpr Rgb kPaintSwatches[8]{rgb8(230, 230, 230), rgb8(24, 24, 26),
                                rgb8(196, 68, 62),   rgb8(214, 148, 58),
                                rgb8(120, 176, 96),  rgb8(86, 138, 214),
                                rgb8(158, 108, 196), rgb8(150, 120, 92)};
constexpr std::size_t kPaintSwatchCount = 8;
// A colour wheel means nothing for roughness, metallic or height, so those
// channels carry a plain 0..1 scalar and only base colour and emissive carry a
// hue.
// Subsurface radius is a colour too: a reach per red, green and blue.
constexpr bool channel_is_color(std::size_t channel) {
    return channel == kChBase || channel == kChEmissive ||
           channel == kChSubsurfaceRadius;
}
constexpr float swatch_ramp(std::size_t swatch) {
    return static_cast<float>(swatch) /
           static_cast<float>(kPaintSwatchCount - 1);
}
Rgb channel_paint_rgb(std::size_t channel, dcc::ColorHsv hsv, float scalar);
// The saturation/value square is exactly v * lerp(white, hue, s), which is
// bilinear -- but two triangles are Gouraud, not bilinear, so the square is
// tiled finely enough that the diagonal seam falls below a display step.
void ui_sv_square(std::vector<UiVertex> &verts, float x, float y, float size,
                  Rgb hue);
// Hue runs top to bottom. Adjacent primaries are one linear ramp apart in RGB,
// so six segments are the whole strip, exactly.
void ui_hue_strip(std::vector<UiVertex> &verts, float x, float y, float w,
                  float h);
// Everything that makes the depth prepass a lie. It stores view-space depth
// for occlusion rejection, so the moment the camera or the object moves the
// brush would either paint through geometry or refuse to paint at all.
// Comparing the whole state catches every mover -- orbit, pan, zoom, the
// numpad views, the ortho toggle, framing -- including ones added later.
struct PaintDepthKey {
    float yaw{}, pitch{}, distance{}, target_x{}, target_y{}, target_z{};
    bool ortho{};
    std::uint64_t transform_revision{};
    float view_half{};
    float ortho_half{};
    float shift_x{}, shift_y{};
    bool operator==(const PaintDepthKey &) const = default;
};
// Where the picker's boxes are. The draw and the hit test read the same
// numbers, or a click lands somewhere other than where the eye aimed it.
inline constexpr float kPickerWidth = 262.F;
struct PickerLayout {
    bool color{};
    float x{}, y{}, w{}, h{};
    float square_x{}, square_y{}, square_size{};
    float hue_x{}, hue_w{};
    float track_x{}, track_y{}, track_w{}, track_h{};
    float swatch_x{}, swatch_y{}, swatch_w{}, swatch_h{}, swatch_gap{};
    float field_y{}, hint_y{};
    // Colour channels: hue, saturation and value as three rows under the
    // square, each a slider and its number. Row k's top is hsv_y + k *
    // hsv_pitch.
    float hsv_y{}, hsv_row_h{}, hsv_pitch{};
    float hsv_label_x{}, hsv_slider_x{}, hsv_slider_w{}, hsv_value_x{},
        hsv_value_w{};
};
struct MarkedUvEdge {
    std::array<std::int64_t, 6> value{};
    auto operator<=>(const MarkedUvEdge &) const = default;
};
// For the sets that ask "does this mesh have this edge" once per derivation,
// where the ordered set's log factor is paid a million times on a dense mesh.
struct MarkedUvEdgeHash {
    std::size_t operator()(const MarkedUvEdge &key) const noexcept {
        std::uint64_t hash = 1469598103934665603ULL;
        for (const auto part : key.value) {
            hash ^= static_cast<std::uint64_t>(part);
            hash *= 1099511628211ULL;
        }
        return static_cast<std::size_t>(hash);
    }
};
MarkedUvEdge marked_uv_edge(dcc::Vec3 a, dcc::Vec3 b);
// `left_edge` is the first free column -- the outliner pushes it right -- and
// `bottom_edge` is the lower edge of the picker slot. The picker lives above
// the paint readout on the left, where a left-handed user can reach it without
// crossing the canvas.
PickerLayout picker_layout(std::size_t channel, float viewport_width,
                           float bottom_edge, float left_edge);

// Native file-open dialog. SDL2 has none, so this is the one place the
// viewport reaches for the platform: GetOpenFileNameW on Windows, zenity on
// Linux. An empty result means the user cancelled or no chooser is installed,
// which is never an error -- drag-and-drop and the command line still work.
std::filesystem::path ask_for_scene_file();
std::filesystem::path
ask_for_save_project_file(const std::filesystem::path &suggested);
std::filesystem::path
ask_for_save_gltf_file(const std::filesystem::path &suggested);
// A save dialog for an .obj; FORMWRIGHT_EXPORT_OBJ answers it for scripts.
std::filesystem::path
ask_for_save_obj_file(const std::filesystem::path &suggested);
std::filesystem::path ask_for_image_file();
std::filesystem::path ask_for_folder(const char *title);
// A material graph's or smart material's thumbnail (viewport_browser.cpp):
// `size` pixels square, RGBA8, bottom row first, from the disk cache when
// the file is unchanged. `name` takes the file's own name for it.
std::vector<std::uint8_t>
material_thumbnail_rgba(const std::filesystem::path &path, bool smart,
                        int size, std::string &name);
// A file beside the crash log (%LOCALAPPDATA%\Formwright, ~/.config/formwright)
// where a setting outlives the session.
std::filesystem::path user_settings_path(const char *name);
// A world environment: Radiance .hdr, or a PNG/JPEG panorama.
std::filesystem::path ask_for_environment_file();
std::filesystem::path ask_for_color_config_file();
std::filesystem::path ask_for_session_file(const std::filesystem::path &dir);

} // namespace formwright_viewport
