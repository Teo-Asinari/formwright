// Viewport helpers that need no viewport state: UI drawing, overlays,
// object bounds and memory, UV coverage, platform glue.
#include "viewport_common.hpp"
#include <algorithm>
#if defined(_WIN32)
#include <shobjidl.h>
#endif

namespace formwright_viewport {

#if defined(_WIN32)
// The native Windows pen path: WM_POINTER messages, forwarded by SDL2.
void update_windows_tablet(const SDL_Event &event,
                           formwright_sdl::TabletState &state) {
    if (event.type != SDL_SYSWMEVENT || event.syswm.msg == nullptr ||
        event.syswm.msg->subsystem != SDL_SYSWM_WINDOWS)
        return;
    const UINT message = event.syswm.msg->msg.win.msg;
    if (message != WM_POINTERDOWN && message != WM_POINTERUPDATE &&
        message != WM_POINTERUP && message != WM_POINTERLEAVE &&
        message != WM_POINTERCAPTURECHANGED)
        return;
    const auto wparam = event.syswm.msg->msg.win.wParam;
    const auto pointer_id = GET_POINTERID_WPARAM(wparam);
    POINTER_INPUT_TYPE type{};
    if (!GetPointerType(pointer_id, &type) || type != PT_PEN) {
        // A pen that has gone can no longer be asked what it is, and contact
        // must not outlive it: the mouse's strokes read this state too.
        if (message == WM_POINTERLEAVE || message == WM_POINTERCAPTURECHANGED)
            state.pen = false;
        return;
    }
    POINTER_PEN_INFO pen{};
    if (GetPointerPenInfo(pointer_id, &pen)) {
        // A hovering pen sends updates too, at zero pressure. Only contact
        // counts: taking a hover for it left every later mouse stroke at
        // pressure zero, which moves nothing.
        state.pen = message != WM_POINTERUP && message != WM_POINTERLEAVE &&
                    message != WM_POINTERCAPTURECHANGED &&
                    IS_POINTER_INCONTACT_WPARAM(wparam);
        state.pressure =
            std::clamp(static_cast<float>(pen.pressure) / 1024.F, 0.F, 1.F);
        state.tilt_x = static_cast<float>(pen.tiltX) / 90.F;
        state.tilt_y = static_cast<float>(pen.tiltY) / 90.F;
    }
}
#endif
// One family rather than the whole wheel: hues across `hue_span` degrees
// from `hue_start`, spread by the golden ratio, with three steps of
// lightness so neighbours still part. The theme sets the family; kept in
// step with island_tint in uv_atlas_program.
Rgb uv_island_color(std::uint32_t island, const IslandLook &look) {
    constexpr float golden = 0.61803398875F;
    const float h =
        dcc::uv_island_hue(
            look.hue_start +
            look.hue_span *
                std::fmod(static_cast<float>(island) * golden, 1.F)) /
        360.F;
    const float s = look.saturation,
                v = look.value -
                    look.shade_step * static_cast<float>(island % 3U);
    const float x = v * s * (1.F - std::fabs(std::fmod(h * 6.F, 2.F) - 1.F));
    const float m = v * (1.F - s);
    const int sector = static_cast<int>(h * 6.F);
    switch (sector % 6) {
    case 0:
        return {v, x + m, m};
    case 1:
        return {x + m, v, m};
    case 2:
        return {m, v, x + m};
    case 3:
        return {m, x + m, v};
    case 4:
        return {x + m, m, v};
    default:
        return {v, m, x + m};
    }
}
void ui_glass_quad(std::vector<UiVertex> &verts, float x, float y, float w,
                   float h, float radius, float r, float g, float b, float a,
                   float mode) {
    if (kFlatUi) {
        ui_round_rect(verts, x, y, w, h, radius, flat_ui_tone(r),
                      flat_ui_tone(g), flat_ui_tone(b), flat_ui_alpha(a), 0.F);
        return;
    }
    if (kGlass.on <= 0.5F) {
        ui_rect(verts, x, y, w, h, r, g, b, a, 2.F);
        return;
    }
    const float m = (mode < 4.5F || mode > 6.5F) && kGlass.shadow > 0.F
                        ? kGlass.shadow_size
                        : 0.F;
    const float hx = w * 0.5F, hy = h * 0.5F;
    const float cx = x + hx, cy = y + hy;
    const auto corner = [&](float sx, float sy) {
        const float ox = sx * (hx + m), oy = sy * (hy + m);
        return UiVertex{cx + ox, cy + oy, ox, oy, r,      g, b,
                        a,       mode,    hx, hy, radius, m};
    };
    const UiVertex q[6] = {corner(-1.F, -1.F), corner(1.F, -1.F),
                           corner(1.F, 1.F),   corner(-1.F, -1.F),
                           corner(1.F, 1.F),   corner(-1.F, 1.F)};
    verts.insert(verts.end(), q, q + 6);
}
void ui_soft_round_rect(std::vector<UiVertex> &verts, float x, float y,
                        float w, float h, float radius, Rgb tint,
                        float alpha) {
    // A pixel past the box on every side, so the antialiased edge is drawn.
    constexpr float kMode = 9.F, kMargin = 1.F;
    const float hx = w * 0.5F, hy = h * 0.5F;
    const float cx = x + hx, cy = y + hy;
    const float r = std::min(radius, std::min(hx, hy));
    const auto corner = [&](float sx, float sy) {
        const float ox = sx * (hx + kMargin), oy = sy * (hy + kMargin);
        return UiVertex{cx + ox, cy + oy, ox, oy, tint.r, tint.g, tint.b,
                        alpha,   kMode,   hx, hy, r,      kMargin};
    };
    const UiVertex q[6] = {corner(-1.F, -1.F), corner(1.F, -1.F),
                           corner(1.F, 1.F),   corner(-1.F, -1.F),
                           corner(1.F, 1.F),   corner(-1.F, 1.F)};
    verts.insert(verts.end(), q, q + 6);
}
void ui_round_rect(std::vector<UiVertex> &verts, float x, float y, float w,
                   float h, float radius, float r, float g, float b, float a,
                   float mode) {
    const bool raised = mode == kRaisedUiGlass;
    if (raised) {
        mode = 2.F;
        // Keep floating glass corners visibly curved at normal UI scale.
        radius = std::max(radius, std::min(12.F, std::min(w, h) * 0.25F));
    }
    if (kFlatUi && mode > 1.5F && mode < 2.5F) {
        r = flat_ui_tone(r);
        g = flat_ui_tone(g);
        b = flat_ui_tone(b);
        a = flat_ui_alpha(a);
        mode = 0.F;
    }
    radius = std::min(radius * kCornerScale, std::min(w, h) * 0.5F);
    if (mode > 1.5F && mode < 2.5F && kGlass.on > 0.5F && w > 2.F && h > 2.F) {
        ui_glass_quad(verts, x, y, w, h, radius, r, g, b, a,
                      raised ? 4.F : 5.F);
        return;
    }
    if (radius < 1.F) {
        ui_rect(verts, x, y, w, h, r, g, b, a, mode);
        return;
    }
    ui_rect(verts, x + radius, y, w - 2.F * radius, h, r, g, b, a, mode);
    ui_rect(verts, x, y + radius, radius, h - 2.F * radius, r, g, b, a, mode);
    ui_rect(verts, x + w - radius, y + radius, radius, h - 2.F * radius, r, g,
            b, a, mode);
    const float u = 0.5F / static_cast<float>(kUiAtlasSize);
    const float v = 0.5F / static_cast<float>(kUiAtlasSize);
    auto corner = [&](float ox, float oy, float a0, float a1) {
        constexpr int kSeg = 8;
        for (int i = 0; i < kSeg; ++i) {
            const float t0 = a0 + (a1 - a0) * static_cast<float>(i) /
                                      static_cast<float>(kSeg);
            const float t1 = a0 + (a1 - a0) * static_cast<float>(i + 1) /
                                      static_cast<float>(kSeg);
            const UiVertex tri[3] = {
                {ox, oy, u, v, r, g, b, a, mode},
                {ox + radius * std::cos(t0), oy + radius * std::sin(t0), u, v,
                 r, g, b, a, mode},
                {ox + radius * std::cos(t1), oy + radius * std::sin(t1), u, v,
                 r, g, b, a, mode},
            };
            verts.insert(verts.end(), tri, tri + 3);
        }
    };
    const float pi = 3.14159265F;
    corner(x + radius, y + radius, pi, pi * 1.5F);
    corner(x + w - radius, y + radius, pi * 1.5F, pi * 2.F);
    corner(x + w - radius, y + h - radius, 0.F, pi * 0.5F);
    corner(x + radius, y + h - radius, pi * 0.5F, pi);
}
void ui_ring(std::vector<UiVertex> &verts, float cx, float cy, float radius,
             float thickness, Rgb tint, float alpha) {
    constexpr int kSeg = 48;
    constexpr float kTau = 6.2831853F;
    for (int i = 0; i < kSeg; ++i) {
        const float t0 =
            kTau * static_cast<float>(i) / static_cast<float>(kSeg);
        const float t1 =
            kTau * static_cast<float>(i + 1) / static_cast<float>(kSeg);
        ui_line(verts, cx + radius * std::cos(t0), cy + radius * std::sin(t0),
                cx + radius * std::cos(t1), cy + radius * std::sin(t1),
                thickness, tint.r, tint.g, tint.b, alpha);
    }
}
void ui_chevron_left(std::vector<UiVertex> &verts, float cx, float cy,
                     Rgb tint) {
    const float arm = 4.8F;
    const float t = 1.55F;
    ui_line(verts, cx + 2.2F, cy - arm, cx - 2.8F, cy, t, tint.r, tint.g,
            tint.b);
    ui_line(verts, cx + 2.2F, cy + arm, cx - 2.8F, cy, t, tint.r, tint.g,
            tint.b);
}
void ui_chevron(std::vector<UiVertex> &verts, float cx, float cy, bool down,
                Rgb tint) {
    const float arm = 4.8F;
    const float t = 1.55F;
    if (down) {
        ui_line(verts, cx - arm, cy - 2.2F, cx, cy + 2.8F, t, tint.r, tint.g,
                tint.b);
        ui_line(verts, cx + arm, cy - 2.2F, cx, cy + 2.8F, t, tint.r, tint.g,
                tint.b);
    } else {
        ui_line(verts, cx - 2.2F, cy - arm, cx + 2.8F, cy, t, tint.r, tint.g,
                tint.b);
        ui_line(verts, cx - 2.2F, cy + arm, cx + 2.8F, cy, t, tint.r, tint.g,
                tint.b);
    }
}
#if defined(_WIN32)
IDXGIAdapter3 *open_gpu_adapter() {
    IDXGIFactory1 *factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1),
                                  reinterpret_cast<void **>(&factory))) ||
        factory == nullptr)
        return nullptr;
    IDXGIAdapter3 *found = nullptr;
    for (UINT i = 0; found == nullptr; ++i) {
        IDXGIAdapter1 *adapter1 = nullptr;
        const HRESULT hr = factory->EnumAdapters1(i, &adapter1);
        if (hr == DXGI_ERROR_NOT_FOUND)
            break;
        if (FAILED(hr) || adapter1 == nullptr)
            continue;
        DXGI_ADAPTER_DESC1 desc{};
        adapter1->GetDesc1(&desc);
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
            adapter1->QueryInterface(__uuidof(IDXGIAdapter3),
                                     reinterpret_cast<void **>(&found));
        }
        adapter1->Release();
    }
    factory->Release();
    return found;
}
void query_gpu_memory(IDXGIAdapter3 *adapter, std::uint64_t &used,
                      std::uint64_t &budget) {
    used = 0;
    budget = 0;
    if (adapter != nullptr) {
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (SUCCEEDED(adapter->QueryVideoMemoryInfo(
                0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
            used = info.CurrentUsage;
            budget = info.Budget;
        }
    }
    if (used == 0 && glewIsSupported("GL_NVX_gpu_memory_info")) {
        GLint total_kb = 0, avail_kb = 0;
        glGetIntegerv(GL_GPU_MEMORY_INFO_DEDICATED_VIDMEM_NVX, &total_kb);
        glGetIntegerv(GL_GPU_MEMORY_INFO_CURRENT_AVAILABLE_VIDMEM_NVX,
                      &avail_kb);
        if (total_kb > 0) {
            budget = static_cast<std::uint64_t>(total_kb) * 1024ull;
            const GLint used_kb =
                total_kb > avail_kb ? total_kb - avail_kb : 0;
            used = static_cast<std::uint64_t>(used_kb) * 1024ull;
        }
    }
}
#endif
void ui_text(std::vector<UiVertex> &verts, float x, float line_top,
             std::string_view text, float r, float g, float b, float a,
             float scale, const FontGlyph *table) {
    const bool mono = table == kMonoGlyphs;
    ui_text_quads(verts, x, line_top, text, r, g, b, a, scale, mono,
                  static_cast<float>(mono ? kMonoAscent : kFontAscent));
}
std::string ascii_lower(std::string_view s) {
    std::string o(s);
    for (char &c : o)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return o;
}
std::string clip_text(std::string_view s, float max_px, float scale,
                      const FontGlyph *table) {
    if (text_width(s, scale, table) <= max_px)
        return std::string(s);
    const float ellipsis = text_width("..", scale, table);
    std::string out;
    float width = 0;
    for (char raw : s) {
        const unsigned char ch = static_cast<unsigned char>(raw);
        const float adv = ui_glyph_advance(ch, scale, table == kMonoGlyphs);
        if (width + adv + ellipsis > max_px)
            break;
        out.push_back(static_cast<char>(ch));
        width += adv;
    }
    out += "..";
    return out;
}
std::vector<std::string> wrap_text(std::string_view text, float max_px,
                                   float scale) {
    std::vector<std::string> lines;
    std::string line;
    std::size_t at = 0;
    while (at < text.size()) {
        const auto space = text.find(' ', at);
        const auto word = text.substr(
            at, space == std::string_view::npos ? space : space - at);
        std::string candidate =
            line.empty() ? std::string(word) : line + " " + std::string(word);
        if (!line.empty() && text_width(candidate, scale) > max_px) {
            lines.push_back(line);
            line = std::string(word);
        } else {
            line = std::move(candidate);
        }
        if (space == std::string_view::npos)
            break;
        at = space + 1;
    }
    if (!line.empty())
        lines.push_back(line);
    return lines;
}
std::vector<ObjectFrame>
compute_object_frames(const dcc::PreviewScene &scene) {
    const auto n = scene.objects.size();
    std::vector<dcc::Vec3> lo(n, {1e30F, 1e30F, 1e30F}),
        hi(n, {-1e30F, -1e30F, -1e30F});
    std::vector<char> any(n, 0);
    for (std::size_t oi = 0; oi < n; ++oi) {
        const auto &object = scene.objects[oi];
        const auto last = object.first_draw + object.draw_count;
        for (std::uint32_t di = object.first_draw; di < last; ++di) {
            const auto &draw = scene.draws[di];
            for (std::uint32_t i = 0; i < draw.index_count; ++i) {
                const auto index =
                    scene.indices[static_cast<std::size_t>(draw.first_index) +
                                  i];
                const auto &p = scene.vertices[index].position;
                lo[oi].x = std::min(lo[oi].x, p.x);
                lo[oi].y = std::min(lo[oi].y, p.y);
                lo[oi].z = std::min(lo[oi].z, p.z);
                hi[oi].x = std::max(hi[oi].x, p.x);
                hi[oi].y = std::max(hi[oi].y, p.y);
                hi[oi].z = std::max(hi[oi].z, p.z);
                any[oi] = 1;
            }
        }
    }
    std::vector<int> depth(n, 0);
    int max_depth = 0;
    for (std::size_t i = 0; i < n; ++i) {
        int d = 0;
        for (auto p = scene.objects[i].parent; p >= 0;
             p = scene.objects[static_cast<std::size_t>(p)].parent)
            ++d;
        depth[i] = d;
        max_depth = std::max(max_depth, d);
    }
    for (int d = max_depth; d > 0; --d) {
        for (std::size_t i = 0; i < n; ++i) {
            if (depth[i] != d || !any[i])
                continue;
            const auto parent = scene.objects[i].parent;
            if (parent < 0)
                continue;
            const auto p = static_cast<std::size_t>(parent);
            if (any[p]) {
                lo[p].x = std::min(lo[p].x, lo[i].x);
                lo[p].y = std::min(lo[p].y, lo[i].y);
                lo[p].z = std::min(lo[p].z, lo[i].z);
                hi[p].x = std::max(hi[p].x, hi[i].x);
                hi[p].y = std::max(hi[p].y, hi[i].y);
                hi[p].z = std::max(hi[p].z, hi[i].z);
            } else {
                lo[p] = lo[i];
                hi[p] = hi[i];
                any[p] = 1;
            }
        }
    }
    std::vector<ObjectFrame> frames(n);
    for (std::size_t i = 0; i < n; ++i) {
        if (!any[i])
            continue;
        frames[i].center = scale(add(lo[i], hi[i]), 0.5F);
        const auto extent = sub(hi[i], lo[i]);
        frames[i].radius =
            std::max(0.05F, std::sqrt(dot(extent, extent)) * 0.5F);
        frames[i].lo = lo[i];
        frames[i].hi = hi[i];
        frames[i].has_bounds = true;
    }
    return frames;
}
namespace {
// An object's own geometry (its draws' vertex spans and indices), and the
// distinct textures its draws sample in any channel.
struct OwnMemory {
    std::uint64_t geometry{}, triangles{};
    std::vector<std::int32_t> textures;
};

OwnMemory own_memory(const dcc::PreviewScene &scene,
                     const dcc::PreviewObject &object) {
    OwnMemory own;
    const auto last = object.first_draw + object.draw_count;
    for (std::uint32_t di = object.first_draw;
         di < last && di < scene.draws.size(); ++di) {
        const auto &draw = scene.draws[di];
        // Every channel's map, not only base colour: roughness, normal and
        // the rest are as large.
        for (const auto tex : draw.textures)
            if (tex >= 0 &&
                static_cast<std::size_t>(tex) < scene.textures.size() &&
                std::ranges::find(own.textures, tex) == own.textures.end())
                own.textures.push_back(tex);
        if (draw.index_count == 0)
            continue;
        std::uint32_t lo = 0xFFFFFFFFU, hi = 0;
        for (std::uint32_t k = 0; k < draw.index_count; ++k) {
            const auto index =
                scene.indices[static_cast<std::size_t>(draw.first_index) + k];
            lo = std::min(lo, index);
            hi = std::max(hi, index);
        }
        const std::uint64_t verts =
            lo <= hi ? static_cast<std::uint64_t>(hi - lo) + 1ULL : 0ULL;
        own.geometry += verts * sizeof(dcc::PreviewVertex) +
                        static_cast<std::uint64_t>(draw.index_count) *
                            sizeof(std::uint32_t);
        own.triangles += draw.index_count / 3;
    }
    return own;
}
} // namespace

// A row counts its geometry and each texture it samples once; a collection
// counts its subtree's geometry and each texture anywhere in it once, so the
// top row agrees with the scene's total. The geometry is resident in the
// shared VBO/EBO as well, so it counts on both sides.
std::vector<ObjectMemory>
compute_object_memory(const dcc::PreviewScene &scene,
                      const std::vector<std::uint64_t> &texture_vram) {
    const auto n = scene.objects.size();
    const auto t_count = scene.textures.size();
    std::vector<std::uint64_t> gpu(t_count), cpu(t_count);
    for (std::size_t t = 0; t < t_count; ++t) {
        const auto &tex = scene.textures[t];
        gpu[t] = t < texture_vram.size()
                     ? texture_vram[t]
                     : static_cast<std::uint64_t>(tex.width) * tex.height * 4U;
        cpu[t] = tex.rgba.capacity();
    }
    std::vector<OwnMemory> own(n);
    std::vector<int> users(t_count, 0);
    for (std::size_t i = 0; i < n; ++i) {
        own[i] = own_memory(scene, scene.objects[i]);
        for (const auto tex : own[i].textures)
            ++users[static_cast<std::size_t>(tex)];
    }
    std::vector<ObjectMemory> memory(n);
    // Which textures each row's subtree samples.
    std::vector<std::vector<bool>> subtree(n, std::vector<bool>(t_count));
    for (std::size_t i = 0; i < n; ++i) {
        auto &m = memory[i];
        m.ram = m.vram = own[i].geometry;
        m.triangles = own[i].triangles;
        for (const auto tex : own[i].textures) {
            const auto t = static_cast<std::size_t>(tex);
            m.ram += cpu[t];
            m.vram += gpu[t];
            if (users[t] > 1) {
                m.shared_ram += cpu[t];
                m.shared_vram += gpu[t];
            }
        }
        // This object and each of its ancestors, guarded against a loop.
        auto at = static_cast<std::int32_t>(i);
        for (int depth = 0; at >= 0 && depth < 64; ++depth) {
            const auto up = static_cast<std::size_t>(at);
            memory[up].total_ram += own[i].geometry;
            memory[up].total_vram += own[i].geometry;
            memory[up].total_triangles += own[i].triangles;
            for (const auto tex : own[i].textures)
                subtree[up][static_cast<std::size_t>(tex)] = true;
            at = scene.objects[up].parent;
        }
    }
    for (std::size_t i = 0; i < n; ++i)
        for (std::size_t t = 0; t < t_count; ++t)
            if (subtree[i][t]) {
                memory[i].total_ram += cpu[t];
                memory[i].total_vram += gpu[t];
            }
    return memory;
}
// A line as a camera-facing ribbon. GL_LINES is one pixel wide on a core
// profile -- glLineWidth beyond 1.0 is not required to be supported, and on
// the common desktop drivers it is not -- so anything that has to read as a
// deliberate mark is built from triangles instead. `half_a`/`half_b` are half
// the wanted width in world units at each end, which the caller derives from
// that end's depth so the ribbon holds a constant width in pixels.
void overlay_tube_ghost(std::vector<OverlayVertex> &out, dcc::Vec3 from,
                        float from_radius, dcc::Vec3 to, float to_radius,
                        dcc::Vec3 eye, Rgb tint) {
    const auto span = sub(to, from);
    const float length = std::sqrt(dot(span, span));
    if (!(from_radius > 0.F) || !(to_radius > 0.F))
        return;
    // A contained end sphere reduces the envelope to the larger sphere.
    float slope = 0.F;
    dcc::Vec3 axis{0.F, 0.F, 1.F};
    if (length > std::abs(to_radius - from_radius)) {
        axis = scale(span, 1.F / length);
        slope = (to_radius - from_radius) / length;
    } else {
        if (to_radius > from_radius) {
            from = to;
            from_radius = to_radius;
        }
        to = from;
        to_radius = from_radius;
    }
    const auto reference = std::abs(axis.x) < 0.9F ? dcc::Vec3{1.F, 0.F, 0.F}
                                                   : dcc::Vec3{0.F, 1.F, 0.F};
    const auto u = normalize(cross(axis, reference));
    const auto v = cross(axis, u);
    const float tangent = std::acos(-slope);
    constexpr int sides = 32, cap_steps = 8;
    struct Ring {
        dcc::Vec3 center;
        float radius;
    };
    std::array<Ring, 2 * (cap_steps + 1)> profile;
    for (int i = 0; i <= cap_steps; ++i) {
        const float t = static_cast<float>(i) / cap_steps;
        const float a = 3.14159265F + (tangent - 3.14159265F) * t;
        const float b = tangent * (1.F - t);
        profile[static_cast<std::size_t>(i)] = {
            add(from, scale(axis, from_radius * std::cos(a))),
            from_radius * std::sin(a)};
        profile[static_cast<std::size_t>(cap_steps + 1 + i)] = {
            add(to, scale(axis, to_radius * std::cos(b))),
            to_radius * std::sin(b)};
    }
    const auto vertex = [&](const Ring &ring, int side) {
        const float a = 6.2831853F * static_cast<float>(side) / sides;
        return add(ring.center, add(scale(u, ring.radius * std::cos(a)),
                                    scale(v, ring.radius * std::sin(a))));
    };
    const auto triangle = [&](dcc::Vec3 a, dcc::Vec3 b, dcc::Vec3 c) {
        const auto n = cross(sub(b, a), sub(c, a));
        if (!(dot(n, sub(eye, a)) > 0.F))
            return;
        const float light =
            std::max(0.F, dot(normalize(n), normalize(sub(eye, a))));
        const float shade = 0.55F + 0.45F * light;
        for (const auto p : {a, b, c})
            out.push_back({p.x, p.y, p.z, tint.r * shade, tint.g * shade,
                           tint.b * shade, 0.26F});
    };
    for (std::size_t i = 1; i < profile.size(); ++i)
        for (int side = 0; side < sides; ++side) {
            const auto a = vertex(profile[i - 1], side);
            const auto b = vertex(profile[i - 1], side + 1);
            const auto c = vertex(profile[i], side);
            const auto d = vertex(profile[i], side + 1);
            triangle(a, b, c);
            triangle(b, d, c);
        }
}

void overlay_ribbon(std::vector<OverlayVertex> &out, dcc::Vec3 a, dcc::Vec3 b,
                    dcc::Vec3 eye, float half_a, float half_b, Rgb tint,
                    float alpha) {
    const auto along = sub(b, a);
    if (!(dot(along, along) > 1e-14F))
        return;
    const auto offset_at = [&](dcc::Vec3 p, float half) {
        // Perpendicular to the segment and to the view, i.e. the ribbon turns
        // to face the camera. Degenerate only when looking straight down the
        // segment, where it is a dot on screen and any perpendicular will do.
        auto side = cross(along, sub(eye, p));
        float length = std::sqrt(dot(side, side));
        if (!(length > 1e-9F)) {
            side = cross(along, dcc::Vec3{0.F, 1.F, 0.F});
            length = std::sqrt(dot(side, side));
        }
        if (!(length > 1e-9F)) {
            side = cross(along, dcc::Vec3{1.F, 0.F, 0.F});
            length = std::sqrt(dot(side, side));
        }
        return length > 1e-9F ? scale(side, half / length) : dcc::Vec3{};
    };
    const auto oa = offset_at(a, half_a), ob = offset_at(b, half_b);
    const dcc::Vec3 quad[4]{sub(a, oa), add(a, oa), add(b, ob), sub(b, ob)};
    for (const int i : {0, 1, 2, 0, 2, 3}) {
        const auto &p = quad[static_cast<std::size_t>(i)];
        out.push_back({p.x, p.y, p.z, tint.r, tint.g, tint.b, alpha});
    }
}
// A screen-facing square handle: what marks the anchor and the vertex under
// the pointer, so a seam path has visible ends rather than two invisible ones.
// `half` is half the side in world units at that depth, again so the handle is
// a fixed number of pixels across at any zoom.
void overlay_square(std::vector<OverlayVertex> &out, dcc::Vec3 center,
                    dcc::Vec3 right, dcc::Vec3 up, float half, Rgb tint,
                    float alpha) {
    const auto rx = scale(right, half), uy = scale(up, half);
    const dcc::Vec3 quad[4]{sub(sub(center, rx), uy), sub(add(center, rx), uy),
                            add(add(center, rx), uy),
                            add(sub(center, rx), uy)};
    for (const int i : {0, 1, 2, 0, 2, 3}) {
        const auto &p = quad[static_cast<std::size_t>(i)];
        out.push_back({p.x, p.y, p.z, tint.r, tint.g, tint.b, alpha});
    }
}
// Twelve edges of an axis-aligned box, optionally transformed by `model`.
void overlay_box(std::vector<OverlayVertex> &out, dcc::Vec3 lo, dcc::Vec3 hi,
                 Rgb tint, float alpha, const Mat4 *model) {
    auto place = [&](float x, float y, float z) {
        dcc::Vec3 p{x, y, z};
        if (model == nullptr)
            return p;
        const auto &m = model->m;
        return dcc::Vec3{m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12],
                         m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
                         m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]};
    };
    const dcc::Vec3 corner[8]{
        place(lo.x, lo.y, lo.z), place(hi.x, lo.y, lo.z),
        place(hi.x, hi.y, lo.z), place(lo.x, hi.y, lo.z),
        place(lo.x, lo.y, hi.z), place(hi.x, lo.y, hi.z),
        place(hi.x, hi.y, hi.z), place(lo.x, hi.y, hi.z)};
    constexpr int edge[12][2]{{0, 1}, {1, 2}, {2, 3}, {3, 0}, {4, 5}, {5, 6},
                              {6, 7}, {7, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    for (const auto &e : edge)
        overlay_line(out, corner[e[0]], corner[e[1]], tint, alpha);
}
std::vector<GridVertex> make_xy_plane_grid(float extent) {
    const float e = extent;
    return {
        {-e, 0, -e, 0, 0, 0}, {e, 0, -e, 0, 0, 0},  {-e, 0, e, 0, 0, 0},
        {e, 0, e, 0, 0, 0},   {-e, -e, 0, 0, 0, 0}, {e, -e, 0, 0, 0, 0},
        {-e, e, 0, 0, 0, 0},  {e, e, 0, 0, 0, 0},   {0, -e, -e, 0, 0, 0},
        {0, e, -e, 0, 0, 0},  {0, -e, e, 0, 0, 0},  {0, e, e, 0, 0, 0},
    };
}
#if defined(_WIN32)
void apply_dark_win32_frame(HWND hwnd) {
    if (hwnd == nullptr)
        return;
    BOOL dark = TRUE;
    if (FAILED(DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE,
                                     &dark, sizeof(dark)))) {
        constexpr DWORD kImmersiveDarkModeOld = 19;
        DwmSetWindowAttribute(hwnd, kImmersiveDarkModeOld, &dark,
                              sizeof(dark));
    }
    const COLORREF caption = RGB(17, 17, 17);
    const COLORREF border = RGB(31, 34, 40);
    const COLORREF text = RGB(225, 225, 225);
    DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &caption,
                          sizeof(caption));
    DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &border, sizeof(border));
    DwmSetWindowAttribute(hwnd, DWMWA_TEXT_COLOR, &text, sizeof(text));
}

void raise_win32_window(HWND hwnd) {
    if (hwnd == nullptr)
        return;
    HWND foreground = GetForegroundWindow();
    DWORD foreground_thread = 0;
    DWORD this_thread = GetCurrentThreadId();
    if (foreground != nullptr)
        foreground_thread = GetWindowThreadProcessId(foreground, nullptr);
    const bool foreign =
        foreground_thread != 0 && foreground_thread != this_thread;
    const bool attached =
        foreign && AttachThreadInput(this_thread, foreground_thread, TRUE);
    ShowWindow(hwnd, SW_SHOW);
    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);
    SetFocus(hwnd);
    if (attached)
        AttachThreadInput(this_thread, foreground_thread, FALSE);
}
#endif

void raise_viewport_window(SDL_Window *window) {
    if (window == nullptr)
        return;
#if defined(_WIN32)
    SDL_SysWMinfo info{};
    SDL_VERSION(&info.version);
    if (SDL_GetWindowWMInfo(window, &info) == SDL_TRUE &&
        info.subsystem == SDL_SYSWM_WINDOWS &&
        info.info.win.window != nullptr) {
        raise_win32_window(info.info.win.window);
        return;
    }
#endif
    SDL_RaiseWindow(window);
}

// Rasterise the object's UV layout, and the skirt's band with it, into a
// one-channel mask. Everything the two paint passes can reach counts as
// occupied; what is left is the empty atlas the composite's gutter fills, so
// the gutter can never pull a texel back over painted work. Position is
// irrelevant here -- the mask shader emits a_uv as clip space, so the model
// matrix and the camera do not enter into it.
// One object's triangle indices, gathered across its draws.
std::vector<std::uint32_t> object_indices(const dcc::PreviewScene &scene,
                                          int object) {
    std::vector<std::uint32_t> indices;
    if (object < 0 || static_cast<std::size_t>(object) >= scene.objects.size())
        return indices;
    const auto &node = scene.objects[static_cast<std::size_t>(object)];
    const auto last = std::min<std::size_t>(
        static_cast<std::size_t>(node.first_draw) + node.draw_count,
        scene.draws.size());
    for (std::size_t di = node.first_draw; di < last; ++di) {
        const auto &draw = scene.draws[di];
        const auto first =
            std::min<std::size_t>(draw.first_index, scene.indices.size());
        const auto count = std::min<std::size_t>(draw.index_count,
                                                 scene.indices.size() - first);
        indices.insert(indices.end(),
                       scene.indices.begin() +
                           static_cast<std::ptrdiff_t>(first),
                       scene.indices.begin() +
                           static_cast<std::ptrdiff_t>(first + count));
    }
    return indices;
}
// The mesh's UVs, as the seam derivations want them.
std::vector<dcc::SeamVertex>
scene_seam_vertices(const dcc::PreviewScene &scene) {
    std::vector<dcc::SeamVertex> corners;
    corners.reserve(scene.vertices.size());
    for (const auto &vertex : scene.vertices)
        corners.push_back({vertex.position, vertex.u, vertex.v});
    return corners;
}
float uv_atlas_coverage(const dcc::PreviewScene &scene,
                        std::span<const std::uint32_t> indices,
                        std::vector<std::uint8_t> *grid_out) {
    if (grid_out != nullptr)
        grid_out->clear();
    if (indices.size() < 3)
        return 0.F;
    std::vector<std::uint8_t> hit(
        static_cast<std::size_t>(kUvCoverageGrid) * kUvCoverageGrid, 0);
    constexpr float grid = static_cast<float>(kUvCoverageGrid);
    // A guard, not a policy: a pathological unwrap can put every triangle
    // across the whole square, and a coverage readout must not be able to hang
    // a frame.
    constexpr std::uint64_t kCellBudget = 64ULL * 1024 * 1024;
    std::uint64_t spent = 0;
    for (std::size_t t = 0; t + 2 < indices.size(); t += 3) {
        const auto &a = scene.vertices[indices[t]];
        const auto &b = scene.vertices[indices[t + 1]];
        const auto &c = scene.vertices[indices[t + 2]];
        const float ax = a.u * grid, ay = a.v * grid, bx = b.u * grid,
                    by = b.v * grid;
        const float cx = c.u * grid, cy = c.v * grid;
        const float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
        if (area == 0.F || !std::isfinite(area))
            continue;
        const float sign = area > 0.F ? 1.F : -1.F;
        const int x0 =
            std::max(0, static_cast<int>(std::floor(std::min({ax, bx, cx}))));
        const int x1 =
            std::min(kUvCoverageGrid - 1,
                     static_cast<int>(std::ceil(std::max({ax, bx, cx}))));
        const int y0 =
            std::max(0, static_cast<int>(std::floor(std::min({ay, by, cy}))));
        const int y1 =
            std::min(kUvCoverageGrid - 1,
                     static_cast<int>(std::ceil(std::max({ay, by, cy}))));
        if (x1 < x0 || y1 < y0)
            continue;
        spent += static_cast<std::uint64_t>(x1 - x0 + 1) *
                 static_cast<std::uint64_t>(y1 - y0 + 1);
        if (spent > kCellBudget)
            break;
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const float px = static_cast<float>(x) + 0.5F,
                            py = static_cast<float>(y) + 0.5F;
                const float w0 =
                    ((bx - ax) * (py - ay) - (by - ay) * (px - ax)) * sign;
                const float w1 =
                    ((cx - bx) * (py - by) - (cy - by) * (px - bx)) * sign;
                const float w2 =
                    ((ax - cx) * (py - cy) - (ay - cy) * (px - cx)) * sign;
                if (w0 >= 0.F && w1 >= 0.F && w2 >= 0.F)
                    hit[static_cast<std::size_t>(y) * kUvCoverageGrid +
                        static_cast<std::size_t>(x)] = 1;
            }
    }
    std::size_t covered = 0;
    for (const auto cell : hit)
        covered += cell;
    const auto fraction =
        static_cast<float>(covered) / static_cast<float>(hit.size());
    // The same grid drawn is the grid measured, so the atlas view and the
    // percentage beneath it can never disagree.
    if (grid_out != nullptr)
        *grid_out = std::move(hit);
    return fraction;
}
Rgb channel_paint_rgb(std::size_t channel, dcc::ColorHsv hsv, float scalar) {
    if (channel_is_color(channel)) {
        const auto rgb = dcc::hsv_to_rgb(hsv);
        return {rgb.r, rgb.g, rgb.b};
    }
    // Tangent-space normals encode a slope, so the scalar sweeps a tilt along
    // U rather than a brightness.
    if (channel == kChNormal)
        return {0.5F + 0.45F * (scalar * 2.F - 1.F), 0.5F, 1.F};
    return {scalar, scalar, scalar};
}
// The saturation/value square is exactly v * lerp(white, hue, s), which is
// bilinear -- but two triangles are Gouraud, not bilinear, so the square is
// tiled finely enough that the diagonal seam falls below a display step.
void ui_sv_square(std::vector<UiVertex> &verts, float x, float y, float size,
                  Rgb hue) {
    constexpr int kCells = 12;
    const auto at = [&](float sat, float value) {
        return Rgb{value * (1.F - sat + sat * hue.r),
                   value * (1.F - sat + sat * hue.g),
                   value * (1.F - sat + sat * hue.b)};
    };
    const float step = size / static_cast<float>(kCells);
    for (int row = 0; row < kCells; ++row)
        for (int column = 0; column < kCells; ++column) {
            const float s0 = static_cast<float>(column) / kCells;
            const float s1 = static_cast<float>(column + 1) / kCells;
            const float v0 =
                1.F - static_cast<float>(row) / kCells; // top edge
            const float v1 =
                1.F - static_cast<float>(row + 1) / kCells; // bottom edge
            ui_grad_quad(verts, x + static_cast<float>(column) * step,
                         y + static_cast<float>(row) * step, step, step,
                         at(s0, v0), at(s1, v0), at(s1, v1), at(s0, v1));
        }
}
// Hue runs top to bottom. Adjacent primaries are one linear ramp apart in RGB,
// so six segments are the whole strip, exactly.
void ui_hue_strip(std::vector<UiVertex> &verts, float x, float y, float w,
                  float h) {
    constexpr int kSegments = 6;
    const float step = h / static_cast<float>(kSegments);
    for (int i = 0; i < kSegments; ++i) {
        const auto top =
            dcc::hsv_to_rgb({static_cast<float>(i) * 60.F, 1.F, 1.F});
        const auto bottom =
            dcc::hsv_to_rgb({static_cast<float>(i + 1) * 60.F, 1.F, 1.F});
        const Rgb a{top.r, top.g, top.b};
        const Rgb b{bottom.r, bottom.g, bottom.b};
        ui_grad_quad(verts, x, y + static_cast<float>(i) * step, w, step, a, a,
                     b, b);
    }
}
MarkedUvEdge marked_uv_edge(dcc::Vec3 a, dcc::Vec3 b) {
    constexpr double scale = 1000000.0;
    const auto q = [=](dcc::Vec3 p) {
        return std::array<std::int64_t, 3>{
            static_cast<std::int64_t>(std::llround(p.x * scale)),
            static_cast<std::int64_t>(std::llround(p.y * scale)),
            static_cast<std::int64_t>(std::llround(p.z * scale))};
    };
    auto qa = q(a), qb = q(b);
    if (qb < qa)
        std::swap(qa, qb);
    return {{qa[0], qa[1], qa[2], qb[0], qb[1], qb[2]}};
}
// `left_edge` is the first free column -- the outliner pushes it right -- and
// `bottom_edge` is the lower edge of the picker slot. The picker lives above
// the paint readout on the left, where a left-handed user can reach it without
// crossing the canvas.
PickerLayout picker_layout(std::size_t channel, float viewport_width,
                           float bottom_edge, float left_edge) {
    PickerLayout out;
    out.color = channel_is_color(channel);
    out.w = kPickerWidth;
    out.x = std::clamp(left_edge, 16.F,
                       std::max(16.F, viewport_width - out.w - 16.F));
    constexpr float kPad = 14.F;
    out.swatch_h = 18.F;
    out.swatch_gap = 6.F;
    out.swatch_x = out.x + kPad;
    out.swatch_w = (out.w - 2.F * kPad - 7.F * out.swatch_gap) / 8.F;
    // Everything below is an offset from the top of the box; the box itself is
    // then anchored to the bottom, so the two derivations cannot drift apart
    // the way a second copy of the heights would.
    if (out.color) {
        out.square_size = 200.F;
        out.square_y = 32.F;
        out.hsv_row_h = 16.F;
        out.hsv_pitch = 24.F;
        out.hsv_y = out.square_y + out.square_size + 14.F;
        out.swatch_y = out.hsv_y + 3.F * out.hsv_pitch + 6.F;
    } else {
        out.track_y = 40.F;
        out.track_h = 22.F;
        out.swatch_y = out.track_y + out.track_h + 16.F;
    }
    out.field_y = out.swatch_y + out.swatch_h + 12.F;
    out.hint_y = out.field_y + 24.F;
    out.h = out.hint_y + 18.F + 12.F;
    // A window too short for the panel keeps it on screen rather than sliding
    // it off the top, which is the only thing that can be done about it here.
    out.y = std::max(16.F, bottom_edge - out.h - 16.F);
    out.square_y += out.y;
    out.track_y += out.y;
    out.swatch_y += out.y;
    out.field_y += out.y;
    out.hint_y += out.y;
    if (out.color) {
        out.hsv_y += out.y;
        out.square_x = out.x + kPad;
        out.hue_w = 22.F;
        out.hue_x = out.x + out.w - kPad - out.hue_w;
        out.hsv_label_x = out.x + kPad;
        out.hsv_value_w = 48.F;
        out.hsv_value_x = out.x + out.w - kPad - out.hsv_value_w;
        out.hsv_slider_x = out.hsv_label_x + 16.F;
        out.hsv_slider_w = out.hsv_value_x - 8.F - out.hsv_slider_x;
    } else {
        out.track_x = out.x + kPad;
        out.track_w = out.w - 2.F * kPad;
    }
    return out;
}

// Native file-open dialog. SDL2 has none, so this is the one place the
// viewport reaches for the platform: GetOpenFileNameW on Windows, zenity on
// Linux. An empty result means the user cancelled or no chooser is installed,
// which is never an error -- drag-and-drop and the command line still work.
std::filesystem::path ask_for_scene_file() {
    const auto &formats = dcc::scene_formats();
#if defined(_WIN32)
    std::wstring all;
    for (const auto &format : formats)
        for (const auto &ext : format.extensions) {
            if (!all.empty())
                all += L";";
            all += L"*." + std::wstring(ext.begin(), ext.end());
        }
    std::wstring filter = L"All supported";
    filter.push_back(L'\0');
    filter += all;
    filter.push_back(L'\0');
    for (const auto &format : formats) {
        filter += std::wstring(format.label.begin(), format.label.end());
        filter.push_back(L'\0');
        std::wstring patterns;
        for (const auto &ext : format.extensions) {
            if (!patterns.empty())
                patterns += L";";
            patterns += L"*." + std::wstring(ext.begin(), ext.end());
        }
        filter += patterns;
        filter.push_back(L'\0');
    }
    filter.push_back(L'\0');
    wchar_t chosen[MAX_PATH]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = chosen;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn))
        return std::filesystem::path(chosen);
    return {};
#else
    std::string patterns;
    for (const auto &format : formats)
        for (const auto &ext : format.extensions)
            patterns += " --file-filter='*." + ext + "'";
    const std::string command =
        "zenity --file-selection --title='Open scene'" + patterns +
        " 2>/dev/null";
    std::unique_ptr<FILE, int (*)(FILE *)> pipe(popen(command.c_str(), "r"),
                                                pclose);
    if (!pipe)
        return {};
    std::string line;
    char buffer[1024];
    while (std::fgets(buffer, sizeof(buffer), pipe.get()))
        line += buffer;
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
        line.pop_back();
    return line.empty() ? std::filesystem::path{}
                        : std::filesystem::path(line);
#endif
}

std::filesystem::path
ask_for_save_project_file(const std::filesystem::path &suggested) {
#if defined(_WIN32)
    std::wstring filter = L"Formwright project (*.andcc)";
    filter.push_back(L'\0');
    filter += L"*.andcc";
    filter.push_back(L'\0');
    filter.push_back(L'\0');
    wchar_t chosen[MAX_PATH]{};
    const auto seed = dcc::with_project_extension(
        suggested.empty() ? std::filesystem::path("formwright_project.andcc")
                          : suggested);
    const auto seed_w = seed.wstring();
    if (seed_w.size() < MAX_PATH) {
        for (std::size_t i = 0; i < seed_w.size(); ++i)
            chosen[i] = seed_w[i];
        chosen[seed_w.size()] = 0;
    }
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = chosen;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"andcc";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetSaveFileNameW(&ofn))
        return dcc::with_project_extension(std::filesystem::path(chosen));
    return {};
#else
    auto seed = dcc::with_project_extension(
        suggested.empty() ? std::filesystem::path("formwright_project.andcc")
                          : suggested);
    std::string filename = seed.string();
    std::string escaped;
    for (char c : filename) {
        if (c == '\'')
            escaped += "'\\''";
        else
            escaped += c;
    }
    const std::string command =
        "zenity --file-selection --save --confirm-overwrite --title='Save "
        "project' "
        "--file-filter='Formwright project | *.andcc' --filename='" +
        escaped + "' 2>/dev/null";
    std::unique_ptr<FILE, int (*)(FILE *)> pipe(popen(command.c_str(), "r"),
                                                pclose);
    if (!pipe)
        return {};
    std::string line;
    char buffer[1024];
    while (std::fgets(buffer, sizeof(buffer), pipe.get()))
        line += buffer;
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
        line.pop_back();
    if (line.empty())
        return {};
    return dcc::with_project_extension(std::filesystem::path(line));
#endif
}

namespace {
// .glb unless the name already says .gltf: one self-contained file is what
// Blender and engines take most readily.
std::filesystem::path with_gltf_extension(std::filesystem::path path) {
    if (path.empty())
        return path;
    auto extension = path.extension().string();
    for (auto &c : extension)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (extension != ".glb" && extension != ".gltf")
        path += ".glb";
    return path;
}
} // namespace

std::filesystem::path
ask_for_save_gltf_file(const std::filesystem::path &suggested) {
    // Automation answers the dialog, as FORMWRIGHT_REPLAY does for session
    // files.
    if (const char *scripted = SDL_getenv("FORMWRIGHT_EXPORT_GLTF");
        scripted && *scripted)
        return with_gltf_extension(std::filesystem::path(scripted));
    const auto seed = with_gltf_extension(
        suggested.empty() ? std::filesystem::path("formwright_scene.glb")
                          : suggested);
#if defined(_WIN32)
    std::wstring filter = L"glTF binary (*.glb)";
    filter.push_back(L'\0');
    filter += L"*.glb";
    filter.push_back(L'\0');
    filter += L"glTF (*.gltf)";
    filter.push_back(L'\0');
    filter += L"*.gltf";
    filter.push_back(L'\0');
    filter.push_back(L'\0');
    wchar_t chosen[MAX_PATH]{};
    const auto seed_w = seed.wstring();
    if (seed_w.size() < MAX_PATH) {
        for (std::size_t i = 0; i < seed_w.size(); ++i)
            chosen[i] = seed_w[i];
        chosen[seed_w.size()] = 0;
    }
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = chosen;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"glb";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetSaveFileNameW(&ofn))
        return with_gltf_extension(std::filesystem::path(chosen));
    return {};
#else
    std::string escaped;
    for (char c : seed.string()) {
        if (c == '\'')
            escaped += "'\\''";
        else
            escaped += c;
    }
    const std::string command =
        "zenity --file-selection --save --confirm-overwrite --title='Export "
        "glTF' "
        "--file-filter='glTF | *.glb *.gltf' --filename='" +
        escaped + "' 2>/dev/null";
    std::unique_ptr<FILE, int (*)(FILE *)> pipe(popen(command.c_str(), "r"),
                                                pclose);
    if (!pipe)
        return {};
    std::string line;
    char buffer[1024];
    while (std::fgets(buffer, sizeof(buffer), pipe.get()))
        line += buffer;
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
        line.pop_back();
    if (line.empty())
        return {};
    return with_gltf_extension(std::filesystem::path(line));
#endif
}

std::filesystem::path
ask_for_save_obj_file(const std::filesystem::path &suggested) {
    const auto with_obj = [](std::filesystem::path path) {
        if (path.empty())
            return path;
        auto extension = path.extension().string();
        for (auto &c : extension)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (extension != ".obj")
            path += ".obj";
        return path;
    };
    if (const char *scripted = SDL_getenv("FORMWRIGHT_EXPORT_OBJ");
        scripted && *scripted)
        return with_obj(std::filesystem::path(scripted));
    const auto seed = with_obj(
        suggested.empty() ? std::filesystem::path("formwright_scene.obj")
                          : suggested);
#if defined(_WIN32)
    std::wstring filter = L"Wavefront OBJ (*.obj)";
    filter.push_back(L'\0');
    filter += L"*.obj";
    filter.push_back(L'\0');
    filter.push_back(L'\0');
    wchar_t chosen[MAX_PATH]{};
    const auto seed_w = seed.wstring();
    if (seed_w.size() < MAX_PATH) {
        for (std::size_t i = 0; i < seed_w.size(); ++i)
            chosen[i] = seed_w[i];
        chosen[seed_w.size()] = 0;
    }
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = chosen;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"obj";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetSaveFileNameW(&ofn))
        return with_obj(std::filesystem::path(chosen));
    return {};
#else
    std::string escaped;
    for (char c : seed.string()) {
        if (c == '\'')
            escaped += "'\\''";
        else
            escaped += c;
    }
    const std::string command =
        "zenity --file-selection --save --confirm-overwrite --title='Export "
        "OBJ' --file-filter='OBJ | *.obj' --filename='" +
        escaped + "' 2>/dev/null";
    std::unique_ptr<FILE, int (*)(FILE *)> pipe(popen(command.c_str(), "r"),
                                                pclose);
    if (!pipe)
        return {};
    std::string line;
    char buffer[1024];
    while (std::fgets(buffer, sizeof(buffer), pipe.get()))
        line += buffer;
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
        line.pop_back();
    if (line.empty())
        return {};
    return with_obj(std::filesystem::path(line));
#endif
}

std::filesystem::path ask_for_image_file() {
#if defined(_WIN32)
    std::wstring filter = L"Images";
    filter.push_back(L'\0');
    filter += L"*.png;*.jpg;*.jpeg;*.psd;*.mclp;*.tga;*.bmp;*.exr;*.hdr";
    filter.push_back(L'\0');
    filter += L"PNG";
    filter.push_back(L'\0');
    filter += L"*.png";
    filter.push_back(L'\0');
    filter.push_back(L'\0');
    wchar_t chosen[MAX_PATH]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = chosen;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn))
        return std::filesystem::path(chosen);
    return {};
#else
    const std::string command =
        "zenity --file-selection --title='Load image' "
        "--file-filter='Images | *.png *.jpg *.jpeg "
        "*.psd *.mclp *.tga *.bmp *.exr *.hdr' 2>/dev/null";
    std::unique_ptr<FILE, int (*)(FILE *)> pipe(popen(command.c_str(), "r"),
                                                pclose);
    if (!pipe)
        return {};
    std::string line;
    char buffer[1024];
    while (std::fgets(buffer, sizeof(buffer), pipe.get()))
        line += buffer;
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
        line.pop_back();
    return line.empty() ? std::filesystem::path{}
                        : std::filesystem::path(line);
#endif
}

// A folder, through the system's own folder picker (Windows' Explorer
// dialog in folder mode; zenity elsewhere). Empty when cancelled.
std::filesystem::path ask_for_folder(const char *title) {
#if defined(_WIN32)
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED |
                                                     COINIT_DISABLE_OLE1DDE);
    std::filesystem::path chosen;
    IFileOpenDialog *dialog = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr,
                                   CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&dialog)))) {
        DWORD options = 0;
        if (SUCCEEDED(dialog->GetOptions(&options)))
            dialog->SetOptions(options | FOS_PICKFOLDERS |
                               FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        const std::string narrow = title ? title : "Choose a folder";
        const std::wstring wide(narrow.begin(), narrow.end());
        dialog->SetTitle(wide.c_str());
        if (SUCCEEDED(dialog->Show(nullptr))) {
            IShellItem *item = nullptr;
            if (SUCCEEDED(dialog->GetResult(&item))) {
                PWSTR path = nullptr;
                if (SUCCEEDED(
                        item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                    chosen = std::filesystem::path(path);
                    CoTaskMemFree(path);
                }
                item->Release();
            }
        }
        dialog->Release();
    }
    if (SUCCEEDED(init))
        CoUninitialize();
    return chosen;
#else
    const std::string command =
        std::string("zenity --file-selection --directory --title='") +
        (title ? title : "Choose a folder") + "' 2>/dev/null";
    std::unique_ptr<FILE, int (*)(FILE *)> pipe(popen(command.c_str(), "r"),
                                                pclose);
    if (!pipe)
        return {};
    std::string line;
    char buffer[1024];
    while (std::fgets(buffer, sizeof(buffer), pipe.get()))
        line += buffer;
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
        line.pop_back();
    return line.empty() ? std::filesystem::path{}
                        : std::filesystem::path(line);
#endif
}

std::filesystem::path ask_for_environment_file() {
#if defined(_WIN32)
    std::wstring filter = L"Images";
    filter.push_back(L'\0');
    filter += L"*.hdr;*.png;*.jpg;*.jpeg";
    filter.push_back(L'\0');
    filter += L"Radiance HDR";
    filter.push_back(L'\0');
    filter += L"*.hdr";
    filter.push_back(L'\0');
    filter.push_back(L'\0');
    wchar_t chosen[MAX_PATH]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = chosen;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn))
        return std::filesystem::path(chosen);
    return {};
#else
    const std::string command =
        "zenity --file-selection --title='Load world environment' "
        "--file-filter='Environments | *.hdr *.png *.jpg *.jpeg' 2>/dev/null";
    std::unique_ptr<FILE, int (*)(FILE *)> pipe(popen(command.c_str(), "r"),
                                                pclose);
    if (!pipe)
        return {};
    std::string line;
    char buffer[1024];
    while (std::fgets(buffer, sizeof(buffer), pipe.get()))
        line += buffer;
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
        line.pop_back();
    return line.empty() ? std::filesystem::path{}
                        : std::filesystem::path(line);
#endif
}

std::filesystem::path ask_for_color_config_file() {
#if defined(_WIN32)
    std::wstring filter = L"OpenColorIO config";
    filter.push_back(L'\0');
    filter += L"*.ocio";
    filter.push_back(L'\0');
    filter += L"All files";
    filter.push_back(L'\0');
    filter += L"*.*";
    filter.push_back(L'\0');
    filter.push_back(L'\0');
    wchar_t chosen[MAX_PATH]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = chosen;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn))
        return std::filesystem::path(chosen);
    return {};
#else
    const std::string command =
        "zenity --file-selection --title='Load OpenColorIO config' "
        "--file-filter='OpenColorIO | *.ocio' 2>/dev/null";
    std::unique_ptr<FILE, int (*)(FILE *)> pipe(popen(command.c_str(), "r"),
                                                pclose);
    if (!pipe)
        return {};
    std::string line;
    char buffer[1024];
    while (std::fgets(buffer, sizeof(buffer), pipe.get()))
        line += buffer;
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
        line.pop_back();
    return line.empty() ? std::filesystem::path{}
                        : std::filesystem::path(line);
#endif
}

// A recorded session, starting in `dir` (the project's recordings).
std::filesystem::path ask_for_session_file(const std::filesystem::path &dir) {
#if defined(_WIN32)
    std::wstring filter = L"Formwright sessions";
    filter.push_back(L'\0');
    filter += L"*.jsonl.zst;*.jsonl";
    filter.push_back(L'\0');
    filter.push_back(L'\0');
    wchar_t chosen[MAX_PATH]{};
    const std::wstring initial = dir.wstring();
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = chosen;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrInitialDir = initial.c_str();
    ofn.lpstrTitle = L"Replay a recorded session";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn))
        return std::filesystem::path(chosen);
    return {};
#else
    const std::string command = "zenity --file-selection --title='Replay a "
                                "recorded session' --filename='" +
                                dir.string() +
                                "/' --file-filter='Formwright sessions | "
                                "*.jsonl.zst *.jsonl' 2>/dev/null";
    std::unique_ptr<FILE, int (*)(FILE *)> pipe(popen(command.c_str(), "r"),
                                                pclose);
    if (!pipe)
        return {};
    std::string line;
    char buffer[1024];
    while (std::fgets(buffer, sizeof(buffer), pipe.get()))
        line += buffer;
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
        line.pop_back();
    return line.empty() ? std::filesystem::path{}
                        : std::filesystem::path(line);
#endif
}

float ui_section_title(std::vector<UiVertex> &verts, float x, float y, float w,
                       std::string_view text, int step) {
    float left = x;
    if (step > 0) {
        // A frosted dot with the number, centred on the text's line.
        ui_soft_round_rect(verts, x, y + 1.F, 18.F, 18.F, 9.F, kFgSecondary,
                           0.12F);
        const std::string number = std::to_string(step);
        ui_text(verts, x + 9.F - text_width(number, 0.66F) * 0.5F, y + 3.F,
                number, kFgSecondary.r, kFgSecondary.g, kFgSecondary.b, 1.F,
                0.66F);
        left += 26.F;
    }
    ui_text(verts, left, y + 1.F, clip_text(text, x + w - left, 0.8F),
            kFgSecondary.r, kFgSecondary.g, kFgSecondary.b, 1.F, 0.8F);
    return 26.F;
}

} // namespace formwright_viewport
