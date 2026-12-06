// The M panel's memory breakdown: where the process's RAM goes and what it
// holds on the GPU, each against what the system measures.
//
// RAM is counted from the data structures that hold the bulk of it -- the
// scene the viewport draws, the project as opened, painting, sculpting, the
// world -- and what they do not explain is a line of its own: program code,
// libraries, the graphics driver's share of the process, the allocator's
// free space, and anything not itemised.
//
// VRAM is not estimated: every live GL texture, buffer and renderbuffer is
// found and its size read back from the driver (every mip level, at the
// format it was really allocated at), then labelled by what in the viewport
// owns it. What the GPU reports for the process beyond the GL objects is
// the driver's own: shaders, the window's framebuffer, alignment.
#include "dcc/viewport_stats.hpp"
#include "viewport_app.hpp"
#include "world_graph_node.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <set>

namespace formwright_viewport {
namespace {

using Bytes = std::uint64_t;

template <class T> Bytes held(const std::vector<T> &v) {
    return static_cast<Bytes>(v.capacity()) * sizeof(T);
}

Bytes geometry_bytes(const dcc::PreviewScene &scene) {
    return held(scene.vertices) + held(scene.indices) + held(scene.draws);
}

Bytes texture_bytes(const dcc::PreviewScene &scene) {
    Bytes total = 0;
    for (const auto &tex : scene.textures)
        total += held(tex.rgba);
    return total;
}

Bytes channel_bytes(const dcc::PaintedChannel &c) {
    return held(c.rgba) + held(c.rgba16);
}

Bytes painted_bytes(const std::vector<dcc::PaintedTextureSet> &sets) {
    Bytes total = 0;
    for (const auto &set : sets)
        for (const auto &layer : set.layers) {
            for (const auto &channel : layer.channels)
                total += channel_bytes(channel);
            total += channel_bytes(layer.mask);
        }
    return total;
}

// The transactional scene's meshes and images (what the journal replays).
Bytes scene_state_bytes(const dcc::Scene &scene) {
    Bytes total = 0;
    for (const auto &[id, mesh] : scene.meshes())
        total += held(mesh.vertices) + held(mesh.indices);
    for (const auto &[id, image] : scene.images())
        if (image.pixels)
            total += static_cast<Bytes>(image.pixels->width()) *
                     image.pixels->height() * 4U;
    return total;
}

// A group's lines under a heading that totals them; nothing for an empty
// group.
void add_group(std::vector<MemoryLine> &out, const std::string &name,
               const std::string &detail, std::vector<MemoryLine> lines) {
    std::erase_if(lines, [](const MemoryLine &l) { return l.bytes == 0; });
    Bytes total = 0;
    for (const auto &l : lines)
        total += l.bytes;
    if (total == 0)
        return;
    out.push_back({name, total, detail, true});
    if (lines.size() > 1 || lines.front().name != name)
        out.insert(out.end(), lines.begin(), lines.end());
}

// --- the GPU side -----------------------------------------------------------

Bytes bits_to_bytes(GLint bits) { return static_cast<Bytes>((bits + 7) / 8); }

// A texture's every level, at the format the driver allocated. Not a 2D
// texture (a buffer texture, whose storage is its buffer): 0.
Bytes texture_size(GLuint name) {
    while (glGetError() != GL_NO_ERROR) {
    }
    glBindTexture(GL_TEXTURE_2D, name);
    if (glGetError() != GL_NO_ERROR)
        return 0;
    Bytes total = 0;
    for (GLint level = 0; level < 16; ++level) {
        const auto get = [&](GLenum what) {
            GLint v = 0;
            glGetTexLevelParameteriv(GL_TEXTURE_2D, level, what, &v);
            return v;
        };
        const GLint w = get(GL_TEXTURE_WIDTH), h = get(GL_TEXTURE_HEIGHT);
        if (w <= 0 || h <= 0)
            break;
        if (get(GL_TEXTURE_COMPRESSED) != 0) {
            total += static_cast<Bytes>(get(GL_TEXTURE_COMPRESSED_IMAGE_SIZE));
            continue;
        }
        GLint bits = 0;
        for (const GLenum part : std::array<GLenum, 6>{
                 GL_TEXTURE_RED_SIZE, GL_TEXTURE_GREEN_SIZE,
                 GL_TEXTURE_BLUE_SIZE, GL_TEXTURE_ALPHA_SIZE,
                 GL_TEXTURE_DEPTH_SIZE, GL_TEXTURE_STENCIL_SIZE})
            bits += get(part);
        total += static_cast<Bytes>(w) * static_cast<Bytes>(h) *
                 bits_to_bytes(bits);
    }
    return total;
}

Bytes buffer_size(GLuint name) {
    glBindBuffer(GL_COPY_READ_BUFFER, name);
    GLint64 size = 0;
    glGetBufferParameteri64v(GL_COPY_READ_BUFFER, GL_BUFFER_SIZE, &size);
    return size > 0 ? static_cast<Bytes>(size) : 0;
}

Bytes renderbuffer_size(GLuint name) {
    glBindRenderbuffer(GL_RENDERBUFFER, name);
    const auto get = [](GLenum what) {
        GLint v = 0;
        glGetRenderbufferParameteriv(GL_RENDERBUFFER, what, &v);
        return v;
    };
    GLint bits = 0;
    for (const GLenum part : std::array<GLenum, 6>{
             GL_RENDERBUFFER_RED_SIZE, GL_RENDERBUFFER_GREEN_SIZE,
             GL_RENDERBUFFER_BLUE_SIZE, GL_RENDERBUFFER_ALPHA_SIZE,
             GL_RENDERBUFFER_DEPTH_SIZE, GL_RENDERBUFFER_STENCIL_SIZE})
        bits += get(part);
    return static_cast<Bytes>(get(GL_RENDERBUFFER_WIDTH)) *
           static_cast<Bytes>(get(GL_RENDERBUFFER_HEIGHT)) *
           static_cast<Bytes>(std::max(get(GL_RENDERBUFFER_SAMPLES), 1)) *
           bits_to_bytes(bits);
}

// Every live object of a kind, by name. Drivers hand out the lowest free
// names, so the live ones sit together near the bottom; a long run of dead
// names means the end.
template <class Is, class Size>
std::map<GLuint, Bytes> live_objects(Is is_live, Size size_of) {
    constexpr int kGap = 4096;
    std::map<GLuint, Bytes> out;
    int misses = 0;
    for (GLuint name = 1; misses < kGap && name < (1U << 22); ++name) {
        if (is_live(name) == GL_FALSE) {
            ++misses;
            continue;
        }
        misses = 0;
        out.emplace(name, size_of(name));
    }
    return out;
}

// The objects of one kind, labelled: bytes and count per label, in the
// order the labels were first given.
struct Labelled {
    std::vector<std::string> order;
    std::map<std::string, std::pair<Bytes, int>> groups;
};

void label_all(Labelled &out, const std::map<GLuint, Bytes> &live,
               const std::map<GLuint, std::string> &labels) {
    for (const auto &[name, bytes] : live) {
        const auto found = labels.find(name);
        const std::string group =
            found != labels.end() ? found->second : "Unlabelled";
        if (!out.groups.contains(group))
            out.order.push_back(group);
        auto &[total, count] = out.groups[group];
        total += bytes;
        ++count;
    }
}

} // namespace

// --- RAM --------------------------------------------------------------------

void Viewport::add_ram_lines(MemoryReport &report) {
    auto &out = report.ram;
    add_group(
        out, "Drawn scene", "what the viewport draws from",
        {{"geometry", geometry_bytes(scene), "vertices and indices"},
         {"textures", texture_bytes(scene), "CPU copies; also on the GPU"}});
    if (opened_project) {
        const auto &p = *opened_project;
        Bytes volumes = 0;
        for (const auto &[key, bytes] : p.volumes)
            volumes += held(bytes);
        const auto copy = p.preview_scene ? geometry_bytes(*p.preview_scene) +
                                                texture_bytes(*p.preview_scene)
                                          : 0;
        add_group(out, "Project as opened", "kept for saving",
                  {{"scene copy", copy, "second copy of the drawn scene"},
                   {"painted layers", painted_bytes(p.painted),
                    "every channel, 8 and 16 bit"},
                   {"sculpt volumes", volumes, "voxel sculpts as stored"},
                   {"journal", held(p.journal), "edit log as stored"},
                   {"meshes, images", scene_state_bytes(p.scene),
                    "transactional scene"}});
    }
    add_group(
        out, "Scene history", "what the journal edits",
        {{"Scene history", scene_state_bytes(bridge.history().scene()), ""}});
    Bytes bakes = 0;
    for (const auto &[key, image] : paint.bake)
        bakes += held(image.pixels);
    add_group(out, "Painting", "",
              {{"undo", paint_history.byte_size(), "tile snapshots"},
               {"mesh maps", bakes, "baked for fills and masks"}});
    add_group(
        out, "Sculpting", "",
        {{"voxel volume", sculpt ? sculpt->volume().memory_bytes() : 0,
          "8x8x8 bricks"},
         {"surface mesh", surface ? surface->surface().memory_bytes() : 0, ""},
         {"surface undo", surface ? surface->history_bytes() : 0, ""},
         {"selection source",
          voxel_selection_source ? voxel_selection_source->memory_bytes() : 0,
          ""}});
    std::set<const dcc::EnvironmentImage *> images;
    if (world_image)
        images.insert(world_image.get());
    if (world_graph)
        for (const auto &node : world_graph->nodes)
            for (const auto &image : node.images)
                images.insert(image.get());
    Bytes world = 0;
    for (const auto *image : images)
        world += held(image->rgb);
    add_group(out, "World", "", {{"World", world, "HDRIs and sky images"}});
}

// --- VRAM -------------------------------------------------------------------

void Viewport::add_vram_lines(MemoryReport &report,
                              std::vector<std::uint64_t> &texture_vram) {
    std::map<GLuint, std::string> tex, buf, rb;
    const auto put = [](std::map<GLuint, std::string> &to, GLuint name,
                        const char *group) {
        if (name != 0)
            to[name] = group;
    };
    for (const auto &[key, name] : constants.all())
        put(tex, name, "Material constants");
    for (const GLuint name : textures)
        put(tex, name, "Scene textures");
    for (const auto *layers : {&paint.layers, &paint.removed})
        for (const auto &layer : *layers) {
            for (const GLuint name : layer.tex)
                put(tex, name, "Paint layers");
            put(tex, layer.mask, "Paint layers");
            put(tex, layer.mask_paint, "Paint layers");
            for (const GLuint name : layer.effect_cache)
                put(tex, name, "Paint layers");
        }
    for (const auto &set : {paint.tex, paint.scratch_tex, paint.below_tex})
        for (const GLuint name : set)
            put(tex, name, "Paint working buffers");
    for (const GLuint name :
         {paint.coverage_tex, paint.reduce_tex[0], paint.reduce_tex[1],
          paint.blur_tex[0], paint.blur_tex[1], paint.uv_mask_tex,
          paint_uv_tex, paint_depth_tex, paint_alpha_tex, paint_stencil_tex})
        put(tex, name, "Paint working buffers");
    put(buf, paint.skirt_vbo, "Paint working buffers");
    for (const GLuint name : {paint.stencil_rb, paint_uv_rbo, paint_depth_rbo})
        put(rb, name, "Paint working buffers");
    for (const GLuint name : {environment.map, environment.brdf_lut,
                              world_env.map, world_env.brdf_lut, shadow_tex})
        put(tex, name, "Lighting");
    for (const GLuint name : world_sky.baked)
        put(tex, name, "World sky");
    put(tex, world_sky.perm, "World sky");
    put(tex, world_sky.tex, "World sky");
    for (const GLuint name :
         {glass_tex[0], glass_tex[1], glass_tex[2], glass_tex[3], outline_tex,
          outline_tmp_tex, grid_cache_tex})
        put(tex, name, "Screen buffers");
    put(rb, outline_depth, "Screen buffers");
    for (const GLuint name :
         {render_view_texture, live_trace_texture, gpu_live_texture})
        put(tex, name, "Render views");
    for (const GLuint name :
         {font_atlas, icon_atlas, splash_texture, browser_atlas})
        put(tex, name, "Interface");
    for (const GLuint name :
         {ui_vbo, overlay_vbo, grid_vbo, atlas_vbo, atlas_gizmo_vbo})
        put(buf, name, "Interface");
    put(buf, vbo, "Scene geometry");
    put(buf, ebo, "Scene geometry");
    for (const auto &[key, chunk] : sculpt_gpu) {
        put(buf, chunk.vbo, "Sculpt geometry");
        put(buf, chunk.ebo, "Sculpt geometry");
    }
    for (const auto &[key, chunk] : surface_gpu) {
        put(buf, chunk.vbo, "Sculpt geometry");
        put(buf, chunk.ebo, "Sculpt geometry");
    }

    GLint bound_tex = 0, bound_buf = 0, bound_rb = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound_tex);
    glGetIntegerv(GL_COPY_READ_BUFFER_BINDING, &bound_buf);
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &bound_rb);
    const auto live_tex =
        live_objects([](GLuint n) { return glIsTexture(n); }, texture_size);
    const auto live_buf =
        live_objects([](GLuint n) { return glIsBuffer(n); }, buffer_size);
    const auto live_rb = live_objects(
        [](GLuint n) { return glIsRenderbuffer(n); }, renderbuffer_size);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(bound_tex));
    glBindBuffer(GL_COPY_READ_BUFFER, static_cast<GLuint>(bound_buf));
    glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(bound_rb));
    while (glGetError() != GL_NO_ERROR) {
    }

    texture_vram.assign(textures.size(), 0);
    for (std::size_t t = 0; t < textures.size(); ++t)
        if (const auto at = live_tex.find(textures[t]); at != live_tex.end())
            texture_vram[t] = at->second;

    Labelled labelled;
    label_all(labelled, live_tex, tex);
    label_all(labelled, live_buf, buf);
    label_all(labelled, live_rb, rb);
    // Largest first; the unlabelled remainder last.
    std::ranges::stable_sort(
        labelled.order, [&](const auto &a, const auto &b) {
            const bool ua = a == "Unlabelled";
            const bool ub = b == "Unlabelled";
            if (ua != ub)
                return ub;
            return labelled.groups[a].first > labelled.groups[b].first;
        });
    for (const auto &group : labelled.order) {
        const auto &[bytes, count] = labelled.groups[group];
        if (bytes == 0)
            continue;
        const std::string detail = std::to_string(count) +
                                   (count == 1 ? " GL object" : " GL objects");
        report.vram.push_back({group, bytes,
                               group == "Unlabelled"
                                   ? detail + ": tracer, fonts, others"
                                   : detail,
                               true});
    }
}

void Viewport::refresh_memory_report() {
    MemoryReport report;
    report.at = formwright_sdl::ticks();
    report.ram_measured = dcc::viewport_stats::process_ram_bytes();
#if defined(_WIN32)
    std::uint64_t budget = 0;
    query_gpu_memory(gpu_adapter, report.vram_measured, budget);
#endif
    add_ram_lines(report);
    std::vector<std::uint64_t> texture_vram;
    add_vram_lines(report, texture_vram);
    for (const auto &line : report.ram)
        if (line.heading)
            report.ram_listed += line.bytes;
    for (const auto &line : report.vram)
        if (line.heading)
            report.vram_listed += line.bytes;
    // What the measured totals hold beyond the lines: always shown, so the
    // column adds up to what the system reports.
    if (report.ram_measured > report.ram_listed)
        report.ram.push_back(
            {"Not itemised", report.ram_measured - report.ram_listed,
             "code, libraries, driver, free heap, the rest", true});
    if (report.vram_measured > report.vram_listed)
        report.vram.push_back({"Driver and other",
                               report.vram_measured - report.vram_listed,
                               "shaders, window buffers, driver", true});
    memory_report = std::move(report);
    object_memory = compute_object_memory(scene, texture_vram);
}

// --- the card ---------------------------------------------------------------

namespace {
constexpr float kMemRow = static_cast<float>(kFontLine) * 0.85F + 5.F;
constexpr float kMemTitle = static_cast<float>(kFontLine) + 12.F;
constexpr float kMemGap = 10.F;
} // namespace

float Viewport::memory_card_height() const {
    if (!show_memory)
        return 0.F;
    const auto rows = static_cast<float>(memory_report.ram.size() +
                                         memory_report.vram.size());
    return 2.F * kMemTitle + rows * kMemRow + kMemGap + 16.F;
}

// Two columns of lines, RAM then VRAM, each under what the system measures:
// a heading's lines add up to it, and the headings (with what is not
// itemised) add up to the measured total.
void Viewport::draw_memory_card(std::vector<UiVertex> &ui, float y,
                                float width) {
    using dcc::viewport_stats::format_bytes;
    const auto &r = memory_report;
    ui_rect(ui, 0.F, y, width, memory_card_height(), kElevated.r, kElevated.g,
            kElevated.b, 0.55F, 2.F);
    ui_rect(ui, 8.F, y, width - 16.F, 1.F, kBorder.r, kBorder.g, kBorder.b,
            0.45F);
    const float bytes_right = width - 70.F, pct_right = width - 18.F;
    const auto right = [&](float at, float top, const std::string &text,
                           Rgb tint) {
        ui_text(ui, at - text_width(text, 0.85F, kMonoGlyphs), top, text,
                tint.r, tint.g, tint.b, 1.F, 0.85F, kMonoGlyphs);
    };
    const auto section = [&](const char *title, std::uint64_t measured,
                             const std::string &source,
                             const std::vector<MemoryLine> &lines) {
        y += 8.F;
        ui_text(ui, 16.F, y, title, kFg.r, kFg.g, kFg.b, 1.F, 0.95F);
        const std::string what =
            measured != 0 ? source : "not measurable here; GL objects only";
        const float what_x = 16.F + text_width(title, 0.95F) + 12.F;
        ui_text(ui, what_x, y + 2.F,
                clip_text(what, bytes_right - 90.F - what_x, 0.8F), kMuted.r,
                kMuted.g, kMuted.b, 1.F, 0.8F);
        std::uint64_t shown = measured;
        if (shown == 0)
            for (const auto &line : lines)
                shown += line.heading ? line.bytes : 0;
        right(bytes_right, y + 2.F, format_bytes(shown), kFg);
        y += kMemTitle - 8.F;
        for (const auto &line : lines) {
            const float indent = line.heading ? 16.F : 30.F;
            const Rgb tint = line.heading ? kFgSecondary : kMuted;
            const std::string name = clip_text(line.name, 220.F, 0.85F);
            ui_text(ui, indent, y, name, tint.r, tint.g, tint.b, 1.F, 0.85F);
            const float detail_x = indent + text_width(name, 0.85F) + 10.F;
            if (!line.detail.empty() && detail_x < bytes_right - 110.F)
                ui_text(ui, detail_x, y + 1.F,
                        clip_text(line.detail, bytes_right - 100.F - detail_x,
                                  0.74F),
                        kMuted.r, kMuted.g, kMuted.b, 0.85F, 0.74F);
            right(bytes_right, y, format_bytes(line.bytes), tint);
            if (shown != 0)
                right(pct_right, y,
                      dcc::viewport_stats::format_pct(line.bytes, shown),
                      kMuted);
            y += kMemRow;
        }
    };
    section("RAM", r.ram_measured, "this process's working set", r.ram);
    y += kMemGap;
    section("VRAM", r.vram_measured, "video memory this process uses (DXGI)",
            r.vram);
}

} // namespace formwright_viewport
