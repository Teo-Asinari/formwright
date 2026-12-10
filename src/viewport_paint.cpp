// Paint sessions: the picker, layers, undo, save, load and export.
#include "crash_log.hpp"
#include "dcc/surface_relief.hpp"
#include "viewport_app.hpp"

#include "dcc/baking.hpp"
#include "dcc/gltf_io.hpp"
#include "dcc/gpu_material_graph.hpp"
#include "dcc/layer_folders.hpp"
#include "dcc/material_graph.hpp"
#include "dcc/paint_binding.hpp"
#include "dcc/smart_material.hpp"
#include "dcc/texture_export.hpp"
#include <algorithm>
#include <bit>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <unordered_map>

namespace formwright_viewport {

double Viewport::paint_ms_since(PaintClock::time_point since) {
    return std::chrono::duration<double, std::milli>(PaintClock::now() - since)
        .count();
}

// What the brush lays down on one channel, from that channel's own state.
Rgb Viewport::channel_paint_value(std::size_t channel) {
    return channel_paint_rgb(channel, channel_hsv[channel],
                             channel_scalar[channel]);
}

// The eight presets stay exactly what they were: an RGB for the colour
// channels, a position on the 0..1 ramp for the others.
void Viewport::apply_swatch(std::size_t channel, std::size_t swatch) {
    if (channel_is_color(channel)) {
        const auto &preset = kPaintSwatches[swatch];
        channel_hsv[channel] = dcc::rgb_to_hsv({preset.r, preset.g, preset.b});
    } else {
        channel_scalar[channel] = swatch_ramp(swatch);
    }
}

std::size_t Viewport::armed_count() {
    return static_cast<std::size_t>(
        std::count(channel_armed.begin(), channel_armed.end(), true));
}

std::string Viewport::channel_value_text(std::size_t channel) {
    if (!channel_is_color(channel))
        return dcc::format_unit_scalar(channel_scalar[channel]);
    // The colour as its hex: what a painter reads and types.
    const auto rgb = dcc::hsv_to_rgb(channel_hsv[channel]);
    char hex[16];
    std::snprintf(hex, sizeof hex, "#%02X%02X%02X",
                  static_cast<int>(std::lround(rgb.r * 255.F)),
                  static_cast<int>(std::lround(rgb.g * 255.F)),
                  static_cast<int>(std::lround(rgb.b * 255.F)));
    return hex;
}

void Viewport::close_picker_entry() {
    picker_typing = false;
    picker_entry.clear();
    // Search owns text input when it is running, so give it back rather than
    // switching it off underneath it.
    if (!searching)
        formwright_sdl::stop_text_input();
}

void Viewport::commit_picker_entry() {
    if (picker_entry_target != 0 && channel_is_color(paint_channel)) {
        // A number, with any degree or percent sign the painter typed.
        std::string digits;
        for (const char c : picker_entry)
            if ((c >= '0' && c <= '9') || c == '.' || c == '-')
                digits.push_back(c);
        float typed{};
        const auto [end, error] = std::from_chars(
            digits.data(), digits.data() + digits.size(), typed);
        auto &hsv = channel_hsv[paint_channel];
        if (digits.empty() || error != std::errc{} ||
            end != digits.data() + digits.size() || !std::isfinite(typed)) {
            say(std::string(picker_entry_target == 1   ? "Hue"
                            : picker_entry_target == 2 ? "Saturation"
                                                       : "Value") +
                ": not a number: " + picker_entry);
        } else if (picker_entry_target == 1) {
            hsv.h = std::fmod(std::fmod(typed, 360.F) + 360.F, 360.F);
            say("Hue " + std::to_string(std::lround(hsv.h)) + " degrees");
        } else {
            const float unit = std::clamp(typed / 100.F, 0.F, 1.F);
            (picker_entry_target == 2 ? hsv.s : hsv.v) = unit;
            say(std::string(picker_entry_target == 2 ? "Saturation "
                                                     : "Value ") +
                std::to_string(std::lround(unit * 100.F)) + "%");
        }
        close_picker_entry();
        return;
    }
    if (channel_is_color(paint_channel)) {
        if (const auto parsed = dcc::parse_hex(picker_entry)) {
            channel_hsv[paint_channel] = dcc::rgb_to_hsv(*parsed);
            say(std::string(kChannelNames[paint_channel]) + " color updated");
        } else {
            say("Enter a color value: " + picker_entry);
        }
    } else if (const auto parsed = dcc::parse_unit_scalar(picker_entry)) {
        channel_scalar[paint_channel] = *parsed;
        say(std::string(kChannelNames[paint_channel]) + " " +
            dcc::format_unit_scalar(*parsed));
    } else {
        say("Not a 0-1 value: " + picker_entry);
    }
    close_picker_entry();
}

void Viewport::begin_picker_entry() {
    picker_open = true;
    picker_typing = true;
    picker_entry_target = 0;
    picker_entry.clear();
    formwright_sdl::start_text_input();
}

void Viewport::begin_picker_component_entry(int component) {
    begin_picker_entry();
    picker_entry_target = component;
}

// One derivation of where the picker is, shared by the draw and both hit
// tests. A second copy is how a click lands somewhere other than where the
// eye aimed it.
PickerLayout Viewport::current_picker_layout() {
    int w{}, h{};
    drawable_size(w, h);
    // Reserve the complete paint readout below the picker. Keeping the picker
    // in the same left column as the HUD prevents it from floating over the
    // outliner or covering the brush controls.
    // Beside the paint shelf, not over it.
    const float shelf =
        workspace_shelf_shown() ? workspace_shelf_width + 8.F : 0.F;
    return picker_layout(
        paint_channel, static_cast<float>(w),
        static_cast<float>(h) - kStatusH - 420.F,
        dock_x(kPickerWidth, 16.F + shelf, static_cast<float>(w)));
}

// Returns whether the press landed on the picker, which is what stops it
// from also starting a stroke or an orbit underneath.
bool Viewport::picker_press(float px, float py) {
    if (!picker_open || !picker_available())
        return false;
    const auto box = current_picker_layout();
    if (px < box.x || px > box.x + box.w || py < box.y || py > box.y + box.h)
        return false;
    if (box.color) {
        if (px >= box.square_x && px <= box.square_x + box.square_size &&
            py >= box.square_y && py <= box.square_y + box.square_size)
            picker_drag = PickerDrag::square;
        else if (px >= box.hue_x && px <= box.hue_x + box.hue_w &&
                 py >= box.square_y && py <= box.square_y + box.square_size)
            picker_drag = PickerDrag::hue;
        // The H, S and V rows: the slider sets its component at the press
        // and follows the drag; the number opens it for typing.
        for (int k = 0; k < 3; ++k) {
            const float row_y =
                box.hsv_y + static_cast<float>(k) * box.hsv_pitch;
            if (py < row_y - 3.F || py > row_y + box.hsv_row_h + 3.F)
                continue;
            if (px >= box.hsv_slider_x - 4.F &&
                px <= box.hsv_slider_x + box.hsv_slider_w + 4.F) {
                picker_drag = k == 0   ? PickerDrag::h
                              : k == 1 ? PickerDrag::s
                                       : PickerDrag::v;
                picker_motion(px, py);
            } else if (px >= box.hsv_value_x &&
                       px <= box.hsv_value_x + box.hsv_value_w) {
                begin_picker_component_entry(k + 1);
            }
        }
    } else if (px >= box.track_x && px <= box.track_x + box.track_w &&
               py >= box.track_y && py <= box.track_y + box.track_h) {
        picker_drag = PickerDrag::track;
    }
    if (py >= box.swatch_y && py <= box.swatch_y + box.swatch_h) {
        const float pitch_x = box.swatch_w + box.swatch_gap;
        const auto slot =
            static_cast<int>((px - box.swatch_x) / std::max(pitch_x, 1.F));
        if (slot >= 0 && slot < static_cast<int>(kPaintSwatchCount)) {
            paint_swatch = static_cast<std::size_t>(slot);
            apply_swatch(paint_channel, paint_swatch);
        }
    }
    return true;
}

// Dragging inside the picker, in the same widget the press claimed.
void Viewport::picker_motion(float px, float py) {
    if (picker_drag == PickerDrag::none)
        return;
    const auto box = current_picker_layout();
    if (picker_drag == PickerDrag::square) {
        channel_hsv[paint_channel].s =
            dcc::slider_fraction(px, box.square_x, box.square_size);
        // Value runs bottom-up, the way every picker draws it.
        channel_hsv[paint_channel].v =
            1.F - dcc::slider_fraction(py, box.square_y, box.square_size);
    } else if (picker_drag == PickerDrag::hue) {
        channel_hsv[paint_channel].h =
            dcc::slider_fraction(py, box.square_y, box.square_size) * 360.F;
    } else if (picker_drag == PickerDrag::h || picker_drag == PickerDrag::s ||
               picker_drag == PickerDrag::v) {
        const float f =
            dcc::slider_fraction(px, box.hsv_slider_x, box.hsv_slider_w);
        auto &hsv = channel_hsv[paint_channel];
        if (picker_drag == PickerDrag::h)
            hsv.h = f * 360.F;
        else if (picker_drag == PickerDrag::s)
            hsv.s = f;
        else
            hsv.v = f;
    } else {
        channel_scalar[paint_channel] =
            dcc::slider_fraction(px, box.track_x, box.track_w);
    }
}

// One line per stroke, the way the reference implementation logs them. With
// the readout off the GPU is left to run ahead, so the split is submission
// cost; F9 adds the fences that make every number a completed-work number.
void Viewport::print_stroke_timing() {
    if (paint_stroke_time.flushes == 0)
        return;
    paint_last_stroke = paint_stroke_time;
    paint_last_stroke_landed = paint_stroke_landed;
    paint_stroke_landed = false;
    ++paint_strokes_finished;
    if (!paint_last_stroke_landed)
        say("Stroke painted nothing: its dabs reached no texel of the "
            "object's UVs");
    std::cout << "paint stroke: " << paint_stroke_time.dabs << " dabs, "
              << paint_stroke_time.batches << " batches, "
              << paint_stroke_time.flushes << " flushes, "
              << paint_stroke_time.tiles << " undo tiles -- "
              << paint_stroke_time.total_ms << " ms total (coverage "
              << paint_stroke_time.coverage_ms << ", undo "
              << paint_stroke_time.undo_ms << ", submit "
              << paint_stroke_time.submit_ms << ", composite "
              << paint_stroke_time.composite_ms << "), "
              << paint_stroke_time.total_ms /
                     static_cast<double>(paint_stroke_time.flushes)
              << " ms per flush" << (show_paint_timing ? " [synced]" : "")
              << '\n'
              << std::flush;
    paint_stroke_time = PaintTiming{};
}

// Flattens the visible layers into the channel targets the mesh shader
// samples. Each layer is one full-screen draw that reads the stack below it
// from one target set and writes the other, blending in the shader; the
// order is chosen so the top layer lands in the set the mesh samples.
// A blur or sharpen layer's passes, after the composite pass has copied the
// backdrop into `into`: per channel it is set on, the backdrop through the
// kernel along rows and then columns, then mixed into that channel alone by
// the layer's opacity and mask.
void Viewport::spatial_filter_passes(const PaintLayer &layer, float opacity,
                                     const ChannelSet &below, bool into_main) {
    const auto &f = *layer.filter;
    const auto radius = dcc::filter_radius_texels(
        f, static_cast<std::uint32_t>(paint.resolution));
    auto weights = dcc::filter_kernel(radius);
    weights.resize(dcc::kMaxFilterRadius + 1, 0.F);
    const bool masked = layer.has_mask() && layer.mask_enabled;
    glViewport(0, 0, paint.resolution, paint.resolution);
    glBindVertexArray(blur_vao);
    for (std::size_t c = 0; c < kChannelCount; ++c) {
        if (!layer.authored[c])
            continue;
        glUseProgram(filter_blur_pipe);
        const auto b = filter_blur_pipe;
        glUniform1i(glGetUniformLocation(b, "source"), 0);
        glUniform1i(glGetUniformLocation(b, "radius"),
                    static_cast<GLint>(radius));
        glUniform1fv(glGetUniformLocation(b, "weights"),
                     static_cast<GLsizei>(weights.size()), weights.data());
        glBindFramebuffer(GL_FRAMEBUFFER, paint.blur_fbo);
        const GLenum first = GL_COLOR_ATTACHMENT0;
        glDrawBuffers(1, &first);
        glActiveTexture(GL_TEXTURE0);
        for (std::size_t pass = 0; pass < 2; ++pass) {
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                   GL_TEXTURE_2D, paint.blur_tex[pass], 0);
            glBindTexture(GL_TEXTURE_2D,
                          pass == 0 ? below[c] : paint.blur_tex[0]);
            glUniform2i(glGetUniformLocation(b, "direction"),
                        pass == 0 ? 1 : 0, pass == 0 ? 0 : 1);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        glUseProgram(filter_spatial_pipe);
        const auto m = filter_spatial_pipe;
        glUniform1i(glGetUniformLocation(m, "below_channel"), 0);
        glUniform1i(glGetUniformLocation(m, "blurred"), 1);
        glUniform1i(glGetUniformLocation(m, "layer_mask"), 2);
        glUniform1i(glGetUniformLocation(m, "use_mask"), masked ? 1 : 0);
        glUniform1f(glGetUniformLocation(m, "alpha"),
                    opacity * layer.channel_weight(c));
        glUniform1i(glGetUniformLocation(m, "kind"),
                    f.kind == dcc::LayerFilterKind::blur ? 0 : 1);
        glUniform1f(glGetUniformLocation(m, "amount"), f.amount);
        const std::size_t page = c / kPageChannels;
        glBindFramebuffer(
            GL_FRAMEBUFFER,
            into_main
                ? page_fbo(paint.fbo, paint.fbo_extra, page)
                : page_fbo(paint.scratch_fbo, paint.scratch_fbo_extra, page));
        std::array<GLenum, kPageChannels> only{};
        only.fill(GL_NONE);
        only[c % kPageChannels] =
            static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + c % kPageChannels);
        glDrawBuffers(static_cast<GLsizei>(page_size(page)), only.data());
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, below[c]);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, paint.blur_tex[1]);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, masked ? layer.mask : below[c]);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    glActiveTexture(GL_TEXTURE0);
}

void Viewport::composite_paint_layers(dcc::ImageRegion region) {
    if (!paint.active())
        return;
    // Derived, and only here: the gutter belongs to what the mesh samples, not
    // to the layer textures. Undo snapshots and saved layers keep the exact
    // texels the brush wrote, and an empty atlas texel stays empty in both.
    const bool skirt_ready =
        build_paint_skirt(paint, scene, paint.object, geometry_revision);
    const bool pad_uv =
        build_paint_uv_mask(paint, scene, paint.object, geometry_revision,
                            skirt_ready, uv_mask_pipe, vao);
    bool partial = region.width != 0 && region.height != 0;
    std::vector<const PaintLayer *> shown;
    // Each shown layer's opacity once its folders have scaled it.
    std::vector<float> shown_alpha;
    for (std::size_t i = 0; i < paint.layers.size() && i < composite_end;
         ++i) {
        const float alpha = std::clamp(
            dcc::folder_opacity(std::span<const PaintLayer>(paint.layers), i),
            0.F, 1.F);
        if (!paint.layers[i].folder && alpha > 0.F) {
            shown.push_back(&paint.layers[i]);
            shown_alpha.push_back(alpha);
        }
    }
    // A blur or sharpen reaches past any dirty rectangle, so a stack with one
    // is composited whole.
    const auto spatial = [](const PaintLayer &layer) {
        return layer.filter &&
               dcc::layer_filter_is_spatial(layer.filter->kind);
    };
    if (std::ranges::any_of(shown,
                            [&](const PaintLayer *l) { return spatial(*l); }))
        partial = false;
    // One layer needs no backdrop; more need the second set.
    const bool ping_pong = shown.size() > 1 && ensure_paint_scratch(paint);
    if (shown.size() > 1 && !ping_pong) {
        shown.erase(shown.begin(), shown.end() - 1);
        shown_alpha.erase(shown_alpha.begin(), shown_alpha.end() - 1);
    }
    const auto bind_target = [&](GLuint fbo, std::size_t page) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        page_draw_buffers(page);
        glViewport(0, 0, paint.resolution, paint.resolution);
        if (partial) {
            glEnable(GL_SCISSOR_TEST);
            glScissor(static_cast<GLint>(region.x),
                      static_cast<GLint>(region.y),
                      static_cast<GLsizei>(region.width),
                      static_cast<GLsizei>(region.height));
        }
    };
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_BLEND);
    if (shown.empty())
        for (std::size_t page = 0; page < kPageCount; ++page) {
            bind_target(page_fbo(paint.fbo, paint.fbo_extra, page), page);
            glClearColor(0.F, 0.F, 0.F, 0.F);
            glClear(GL_COLOR_BUFFER_BIT);
            if (partial)
                glDisable(GL_SCISSOR_TEST);
        }
    glUseProgram(layer_pipe);
    const std::array<GLint, kPageChannels> units{0, 1, 2, 3, 4, 5, 6};
    const std::array<GLint, kPageChannels> below_units{8,  9,  10, 11,
                                                       12, 13, 14};
    glUniform1iv(glGetUniformLocation(layer_pipe, "layer_channel"),
                 static_cast<GLsizei>(kPageChannels), units.data());
    glUniform1iv(glGetUniformLocation(layer_pipe, "below"),
                 static_cast<GLsizei>(kPageChannels), below_units.data());
    constexpr GLint kUnitUvCoverage = 7;
    constexpr GLint kUnitMask = 15;
    glUniform1i(glGetUniformLocation(layer_pipe, "uv_coverage"),
                kUnitUvCoverage);
    glUniform1i(glGetUniformLocation(layer_pipe, "layer_mask"), kUnitMask);
    glUniform1i(glGetUniformLocation(layer_pipe, "pad_uv"), pad_uv ? 1 : 0);
    glActiveTexture(texture_unit(kUnitUvCoverage));
    // The sampler is not read with pad_uv off, but a unit bound to texture 0
    // is a driver trap, so it always points at something real.
    glBindTexture(GL_TEXTURE_2D, pad_uv ? paint.uv_mask_tex : paint.tex[0]);
    glBindVertexArray(blur_vao);
    const std::size_t n = shown.size();
    // Each layer's per-channel alpha, as its draw takes it.
    const auto layer_alpha = [&](std::size_t k) {
        const auto &layer = *shown[k];
        std::array<float, kChannelCount> alpha{};
        for (std::size_t c = 0; c < kChannelCount; ++c)
            alpha[c] = shown_alpha[k] * layer.channel_weight(c);
        if (layer.filter)
            for (std::size_t c = 0; c < kChannelCount; ++c)
                if (!layer.authored[c] || spatial(layer))
                    alpha[c] = 0.F;
        return alpha;
    };
    // The below-active cache. A stroke changes only the active layer, so
    // the blend of every shown layer under it stands from one composite to
    // the next: a full composite leaves it in `below_tex` (the layer just
    // under the active one writes there, and the active one reads its
    // backdrop from there -- the same draws, in the same order), and a
    // partial one starts at the active layer. The key is everything those
    // lower draws read besides texels, which only a full composite changes.
    // A spatial filter's passes ping-pong the sets themselves, so a stack
    // with one goes without.
    // FORMWRIGHT_PAINT_NO_BELOW_CACHE composites the whole stack every time,
    // the reference the cache is checked against.
    static const bool below_cache_off =
        SDL_getenv("FORMWRIGHT_PAINT_NO_BELOW_CACHE") != nullptr;
    std::size_t active_at = n;
    if (paint.active_layer < paint.layers.size() && !below_cache_off)
        for (std::size_t k = 0; k < n; ++k)
            if (shown[k] == &paint.layers[paint.active_layer])
                active_at = k;
    const bool cacheable =
        ping_pong && active_at > 0 && active_at < n &&
        std::ranges::none_of(
            shown, [&](const PaintLayer *l) { return spatial(*l); }) &&
        ensure_paint_below(paint);
    std::vector<std::uint64_t> below_key;
    if (cacheable) {
        const auto bits = [](float f) {
            std::uint32_t b{};
            std::memcpy(&b, &f, sizeof b);
            return std::uint64_t{b};
        };
        below_key = {static_cast<std::uint64_t>(paint.resolution),
                     composite_end,
                     pad_uv ? 1U : 0U,
                     geometry_revision,
                     paint.layers[paint.active_layer].id,
                     active_at};
        for (std::size_t k = 0; k < active_at; ++k) {
            const auto &layer = *shown[k];
            below_key.push_back(layer.id);
            for (const float a : layer_alpha(k))
                below_key.push_back(bits(a));
            for (const GLuint t : layer.tex)
                below_key.push_back(t);
            below_key.push_back(static_cast<std::uint64_t>(layer.blend));
            const bool masked = layer.has_mask() && layer.mask_enabled;
            below_key.push_back(masked ? layer.mask + 1ULL : 0ULL);
            if (layer.filter) {
                const auto &f = *layer.filter;
                below_key.push_back(static_cast<std::uint64_t>(f.kind) + 1);
                for (const float v :
                     {f.in_low, f.in_high, f.gamma, f.out_low, f.out_high,
                      f.hue, f.saturation, f.value})
                    below_key.push_back(bits(v));
            } else {
                below_key.push_back(0);
            }
        }
    }
    const bool from_cache =
        partial && cacheable && below_key == paint.below_key;
    if (partial && cacheable && !from_cache) {
        // Nothing to start from: this pass is a full one, which builds it.
        partial = false;
        glDisable(GL_SCISSOR_TEST);
    }
    const std::size_t first = from_cache ? active_at : 0;
    for (std::size_t k = first; k < n; ++k) {
        const auto &layer = *shown[k];
        // The top layer (k == n - 1) always writes the sampled set.
        const bool into_main = (n - 1 - k) % 2 == 0;
        const bool into_cache = cacheable && k + 1 == active_at;
        const auto &below = cacheable && k == active_at ? paint.below_tex
                            : into_main                 ? paint.scratch_tex
                                                        : paint.tex;
        auto alpha = layer_alpha(k);
        glUniform1i(glGetUniformLocation(layer_pipe, "has_below"),
                    k > 0 ? 1 : 0);
        glUniform1i(glGetUniformLocation(layer_pipe, "blend_mode"),
                    static_cast<GLint>(layer.blend));
        const bool masked = layer.has_mask() && layer.mask_enabled;
        glUniform1i(glGetUniformLocation(layer_pipe, "use_mask"),
                    masked ? 1 : 0);
        // A filter reaches only the channels it is set on. A spatial one is
        // first a plain copy of the backdrop (any per-texel kind at zero
        // alpha), then its own passes below.
        const bool spatial_layer = spatial(layer);
        glUniform1i(glGetUniformLocation(layer_pipe, "filter_kind"),
                    !layer.filter ? 0
                    : spatial_layer
                        ? static_cast<GLint>(dcc::LayerFilterKind::invert) + 1
                        : static_cast<GLint>(layer.filter->kind) + 1);
        if (layer.filter) {
            const auto &f = *layer.filter;
            const std::array<float, 5> levels{f.in_low, f.in_high, f.gamma,
                                              f.out_low, f.out_high};
            glUniform1fv(glGetUniformLocation(layer_pipe, "filter_levels"), 5,
                         levels.data());
            glUniform3f(glGetUniformLocation(layer_pipe, "filter_hsv"), f.hue,
                        f.saturation, f.value);
        }
        glActiveTexture(texture_unit(kUnitMask));
        glBindTexture(GL_TEXTURE_2D, masked ? layer.mask : layer.tex[0]);
        // One draw per page; a short page's spare slots stay at zero alpha
        // and point at a real texture, and no draw buffer takes them.
        for (std::size_t page = 0; page < kPageCount; ++page) {
            bind_target(
                into_cache
                    ? page_fbo(paint.below_fbo, paint.below_fbo_extra, page)
                : into_main ? page_fbo(paint.fbo, paint.fbo_extra, page)
                            : page_fbo(paint.scratch_fbo,
                                       paint.scratch_fbo_extra, page),
                page);
            std::array<float, kPageChannels> page_alpha{};
            for (std::size_t i = 0; i < kPageChannels; ++i) {
                const std::size_t c =
                    page_first(page) + std::min(i, page_size(page) - 1);
                if (i < page_size(page))
                    page_alpha[i] = alpha[c];
                glActiveTexture(texture_unit(static_cast<GLint>(i)));
                glBindTexture(GL_TEXTURE_2D, layer_texture(layer, c));
                glActiveTexture(texture_unit(below_units[i]));
                // Never the target being written: with no backdrop the unit
                // still points at the layer itself.
                glBindTexture(GL_TEXTURE_2D,
                              k > 0 ? below[c] : layer_texture(layer, c));
            }
            glUniform1fv(glGetUniformLocation(layer_pipe, "channel_alpha"),
                         static_cast<GLsizei>(kPageChannels),
                         page_alpha.data());
            glDrawArrays(GL_TRIANGLES, 0, 3);
            if (partial)
                glDisable(GL_SCISSOR_TEST);
        }
        if (spatial_layer && k > 0 && ensure_filter_blur(paint))
            spatial_filter_passes(layer, shown_alpha[k], below, into_main);
    }
    glUseProgram(layer_pipe);
    glActiveTexture(GL_TEXTURE0);
    if (partial)
        glDisable(GL_SCISSOR_TEST);
    // A full pass rebuilt the cache; anything else leaves it as it was.
    if (cacheable && !partial)
        paint.below_key = std::move(below_key);
    else if (!cacheable)
        paint.below_key.clear();
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    paint.composite_dirty = false;
}

std::array<bool, 3> Viewport::paint_subchannels_painted() const {
    std::array<bool, 3> out{};
    if (!paint.active())
        return out;
    for (const auto &layer : paint.layers)
        for (std::size_t i = 0; i < out.size(); ++i)
            out[i] = out[i] ||
                     (!layer.folder && layer.authored[kCoreChannelCount + i]);
    return out;
}

// Adds a transparent layer above the stack and makes it active.
bool Viewport::add_paint_layer(std::string name) {
    if (!paint.active())
        return false;
    PaintLayer layer;
    // Base colour only, until something writes another channel.
    if (!make_paint_layer(layer, std::move(name), paint.resolution, true)) {
        say("Layer targets unavailable on this driver");
        return false;
    }
    layer.id = paint.next_layer_id++;
    paint.layers.push_back(std::move(layer));
    paint.active_layer = paint.layers.size() - 1;
    paint.composite_dirty = true;
    paint_unsaved = true;
    return true;
}

std::vector<std::filesystem::path> Viewport::texture_set_library() const {
    std::vector<std::filesystem::path> found;
    const auto root = user_settings_path("texture_materials");
    std::error_code error;
    if (root.empty() || !std::filesystem::is_directory(root, error))
        return found;
    for (const auto &entry : std::filesystem::directory_iterator(root, error))
        if (entry.is_directory(error) &&
            std::filesystem::is_regular_file(entry.path() / "material.txt",
                                             error))
            found.push_back(entry.path());
    std::ranges::sort(found);
    return found;
}

std::vector<std::filesystem::path> Viewport::material_library() const {
    std::vector<std::filesystem::path> found;
    for (const auto &root :
         {executable_directory() / "resources" / "materials",
          std::filesystem::path(FORMWRIGHT_RESOURCE_DIR) / "materials",
          std::filesystem::path("resources") / "materials"}) {
        std::error_code error;
        if (!std::filesystem::is_directory(root, error))
            continue;
        for (const auto &entry :
             std::filesystem::directory_iterator(root, error))
            if (entry.path().extension() == ".json")
                found.push_back(entry.path());
        if (!found.empty())
            break;
    }
    std::ranges::sort(found);
    return found;
}

namespace {
// The fill made from the brush's armed channels (add_brush_fill_layer).
constexpr const char *kBrushFillName = "Brush fill";
// The graph output that feeds each paint channel.
constexpr const char *kFillOutputs[kChannelCount]{"base_color",
                                                  "roughness",
                                                  "metallic",
                                                  "normal",
                                                  "height",
                                                  "emissive",
                                                  "subsurface",
                                                  "emission_strength",
                                                  "subsurface_radius",
                                                  "subsurface_scale"};
} // namespace

namespace {
// Length-prefixed fields, so a graph's JSON needs no escaping.
void put_field(std::string &out, std::string_view field) {
    out += std::to_string(field.size());
    out += ':';
    out += field;
}
std::string_view take_field(std::string_view &in) {
    const auto colon = in.find(':');
    std::size_t size{};
    if (colon == std::string_view::npos ||
        std::from_chars(in.data(), in.data() + colon, size).ec !=
            std::errc{} ||
        size > in.size() - colon - 1)
        throw std::invalid_argument("malformed layer state");
    const auto field = in.substr(colon + 1, size);
    in.remove_prefix(colon + 1 + size);
    return field;
}
// Floats go through their bits: undo has to land on the exact value.
std::string float_bits(float value) {
    return std::to_string(std::bit_cast<std::uint32_t>(value));
}
float bits_float(std::string_view text) {
    std::uint32_t bits{};
    if (std::from_chars(text.data(), text.data() + text.size(), bits).ec !=
        std::errc{})
        throw std::invalid_argument("malformed layer state");
    return std::bit_cast<float>(bits);
}
} // namespace

std::string layer_procedural_state(const PaintLayer &layer) {
    std::string out;
    put_field(out, layer.name);
    put_field(out, layer.visible ? "1" : "0");
    put_field(out, std::to_string(static_cast<int>(layer.blend)));
    put_field(out, float_bits(layer.opacity));
    put_field(out, layer.fill);
    put_field(out, float_bits(layer.fill_scale));
    put_field(out, std::to_string(static_cast<int>(layer.fill_projection)));
    put_field(out, float_bits(layer.fill_sharpness));
    put_field(out, layer.mask_stack
                       ? dcc::mask_stack_to_json(*layer.mask_stack)
                       : std::string{});
    put_field(out, layer.mask_enabled ? "1" : "0");
    put_field(out, layer.filter ? dcc::layer_filter_to_json(*layer.filter)
                                : std::string{});
    std::string authored;
    for (const bool on : layer.authored)
        authored += on ? '1' : '0';
    put_field(out, authored);
    put_field(out, layer.folder ? "1" : "0");
    put_field(out, std::to_string(layer.parent));
    // Added later, so last: a state recorded before them still decodes.
    std::string on;
    for (const bool c : layer.channel_on)
        on += c ? '1' : '0';
    put_field(out, on);
    std::string weights;
    for (const float w : layer.influence)
        weights += (weights.empty() ? "" : ",") + float_bits(w);
    put_field(out, weights);
    return out;
}

void apply_layer_procedural_state(PaintLayer &layer,
                                  const std::string &state) {
    // Decoded in full before anything changes, so a bad state throws with
    // the layer as it was and the history can roll the record back.
    std::string_view in = state;
    const auto name = take_field(in);
    const bool visible = take_field(in) == "1";
    int blend{};
    const auto blend_text = take_field(in);
    if (std::from_chars(blend_text.data(),
                        blend_text.data() + blend_text.size(), blend)
                .ec != std::errc{} ||
        blend < 0 || blend >= static_cast<int>(dcc::LayerBlend::count))
        throw std::invalid_argument("malformed layer state");
    const float opacity = bits_float(take_field(in));
    const auto fill = take_field(in);
    const float fill_scale = bits_float(take_field(in));
    const auto projection = take_field(in);
    if (projection != "0" && projection != "1")
        throw std::invalid_argument("malformed layer state");
    const auto fill_projection = projection == "1"
                                     ? dcc::FillProjection::triplanar
                                     : dcc::FillProjection::uv;
    const float fill_sharpness = bits_float(take_field(in));
    const auto stack_json = take_field(in);
    std::optional<dcc::MaskStack> stack;
    if (!stack_json.empty())
        stack = dcc::mask_stack_from_json(stack_json);
    const bool mask_enabled = take_field(in) == "1";
    const auto filter_json = take_field(in);
    std::optional<dcc::LayerFilter> filter;
    if (!filter_json.empty())
        filter = dcc::layer_filter_from_json(filter_json);
    const auto authored = take_field(in);
    const auto folder = take_field(in);
    const auto parent_text = take_field(in);
    std::uint32_t parent{};
    auto channel_on = layer.channel_on;
    auto influence = layer.influence;
    if (!in.empty()) {
        const auto on = take_field(in);
        const auto weights = take_field(in);
        if (on.size() != kChannelCount)
            throw std::invalid_argument("malformed layer state");
        for (std::size_t c = 0; c < kChannelCount; ++c)
            channel_on[c] = on[c] == '1';
        std::string_view rest = weights;
        for (std::size_t c = 0; c < kChannelCount; ++c) {
            const auto cut = rest.find(',');
            influence[c] = bits_float(rest.substr(0, cut));
            rest = cut == std::string_view::npos ? std::string_view{}
                                                 : rest.substr(cut + 1);
        }
    }
    if (!in.empty() || authored.size() != kChannelCount ||
        (folder != "0" && folder != "1") ||
        std::from_chars(parent_text.data(),
                        parent_text.data() + parent_text.size(), parent)
                .ec != std::errc{})
        throw std::invalid_argument("malformed layer state");

    const bool fill_changed = fill != layer.fill ||
                              fill_scale != layer.fill_scale ||
                              fill_projection != layer.fill_projection ||
                              fill_sharpness != layer.fill_sharpness;
    layer.name = name;
    layer.folder = folder == "1";
    layer.parent = parent;
    layer.visible = visible;
    layer.blend = static_cast<dcc::LayerBlend>(blend);
    layer.opacity = opacity;
    layer.fill = fill;
    layer.fill_scale = fill_scale;
    layer.fill_projection = fill_projection;
    layer.fill_sharpness = fill_sharpness;
    layer.fill_dirty =
        layer.fill_dirty || (fill_changed && !layer.fill.empty());
    // A stack only ever comes back to a layer whose mask targets exist:
    // creating a mask is not an undo step, so every recorded state of a
    // masked layer already has one.
    if (layer.mask != 0)
        layer.mask_stack = std::move(stack);
    layer.mask_enabled = mask_enabled;
    layer.filter = filter;
    for (std::size_t c = 0; c < kChannelCount; ++c)
        layer.authored[c] = authored[c] == '1';
    layer.channel_on = channel_on;
    layer.influence = influence;
    layer.effect_dirty = true;
}

void Viewport::record_layer_edit(std::string label, const std::string &before,
                                 bool merge) {
    // A shortcut pressed mid-stroke would land inside the stroke's record;
    // the edit stands, it is just not a step of its own.
    if (!paint.active() || paint_history.stroke_open())
        return;
    const auto after = layer_procedural_state(*paint.layer());
    std::vector<dcc::StateDelta> states{{paint.layer()->id, before, after}};
    static_cast<void>(
        merge
            ? paint_history.merge_states(std::move(label), std::move(states))
            : paint_history.push_states(std::move(label), std::move(states)));
}

dcc::LayerOrder current_layer_order(const PaintSession &session) {
    dcc::LayerOrder order;
    for (const auto &layer : session.layers)
        order.ids.push_back(layer.id);
    if (session.active_layer < session.layers.size())
        order.active = session.layers[session.active_layer].id;
    return order;
}

void apply_layer_order(PaintSession &session, const dcc::LayerOrder &order) {
    for (const auto id : order.ids)
        if (session.find_layer(id) == nullptr)
            throw std::out_of_range("undo names a layer that is gone");
    std::vector<PaintLayer> pool;
    pool.reserve(session.layers.size() + session.removed.size());
    for (auto *from : {&session.layers, &session.removed})
        for (auto &layer : *from)
            pool.push_back(std::move(layer));
    session.layers.clear();
    session.removed.clear();
    for (const auto id : order.ids) {
        const auto it = std::ranges::find(pool, id, &PaintLayer::id);
        session.layers.push_back(std::move(*it));
        pool.erase(it);
    }
    for (auto &layer : pool)
        session.removed.push_back(std::move(layer));
    session.active_layer = static_cast<std::size_t>(
        std::ranges::find(order.ids, order.active) - order.ids.begin());
    session.composite_dirty = true;
}

// Records a change to the stack's shape already made, from `before`. Layers
// it added are then held by the record: undo moves them to `removed`, and
// redo brings them back as they were.
bool Viewport::record_layer_order(std::string label,
                                  const dcc::LayerOrder &before,
                                  std::vector<dcc::StateDelta> also) {
    if (paint_history.stroke_open())
        return false;
    also.insert(also.begin(),
                {dcc::kLayerOrderTarget, dcc::encode_layer_order(before),
                 dcc::encode_layer_order(current_layer_order(paint))});
    return paint_history.push_states(std::move(label), std::move(also)) !=
           nullptr;
}

// Ctrl+N.
void Viewport::add_blank_layer() {
    const auto before = current_layer_order(paint);
    if (!add_paint_layer("Layer " + std::to_string(paint.layers.size() + 1)))
        return;
    static_cast<void>(record_layer_order("Add layer", before));
    say("Added " + paint.layers.back().name);
}

// Ctrl+Delete. The layer leaves the stack but not the GPU: undo puts it back
// as it was, texels and all, and it is freed only once no record can.
void Viewport::delete_paint_layer() {
    if (!paint.active() || paint.layer() == nullptr)
        return;
    if (paint_history.stroke_open()) {
        say("Finish the stroke first");
        return;
    }
    if (paint.layers.size() == 1) {
        say("The last layer stays -- add one (Ctrl+N) first");
        return;
    }
    const auto before = current_layer_order(paint);
    const auto index = paint.active_layer;
    const auto name = paint.layers[index].name;
    // A folder goes alone: what it held moves up to its own folder, in one
    // step with the deletion.
    std::vector<dcc::StateDelta> members;
    if (paint.layers[index].folder)
        for (auto &layer : paint.layers)
            if (layer.parent == paint.layers[index].id) {
                const auto was = layer_procedural_state(layer);
                layer.parent = paint.layers[index].parent;
                members.push_back(
                    {layer.id, was, layer_procedural_state(layer)});
            }
    paint.removed.push_back(std::move(paint.layers[index]));
    paint.layers.erase(paint.layers.begin() +
                       static_cast<std::ptrdiff_t>(index));
    paint.active_layer = index == 0 ? 0 : index - 1;
    paint.composite_dirty = true;
    paint_unsaved = true;
    if (!record_layer_order("Delete layer", before, std::move(members)))
        collect_removed_layers(); // not recorded, so nothing can bring it back
    say("Deleted " + name + "  (Ctrl+Z restores)");
}

// Ctrl+Shift+K raises the active layer, Ctrl+Shift+J lowers it; the layer
// stays active.
void Viewport::move_paint_layer(bool up) {
    if (!paint.active() || paint.layer() == nullptr) {
        say("No paint layer to move");
        return;
    }
    if (paint_history.stroke_open())
        return;
    const auto index = paint.active_layer;
    if (up ? index + 1 >= paint.layers.size() : index == 0) {
        say(paint.layers[index].name +
            (up ? " is on top" : " is at the bottom"));
        return;
    }
    // Blocks move whole -- a folder with everything it holds -- past the
    // neighbouring block in the same folder, and stop at the folder's edge.
    const std::span<const PaintLayer> view(paint.layers);
    const auto parent = paint.layers[index].parent;
    const auto start = dcc::folder_block_start(view, index);
    const auto id = paint.layers[index].id;
    const auto edge = [&] {
        say(paint.layers[index].name + " is at the " +
            (up ? "top" : "bottom") +
            " of its folder  (Ctrl+Alt+J takes it out)");
    };
    const auto before = current_layer_order(paint);
    const auto at = [&](std::size_t i) {
        return paint.layers.begin() + static_cast<std::ptrdiff_t>(i);
    };
    if (up) {
        // The sibling whose block begins just above this one.
        std::size_t sibling = index + 1;
        while (sibling < paint.layers.size() &&
               paint.layers[sibling].parent != parent &&
               paint.layers[sibling].id != parent)
            ++sibling;
        if (sibling >= paint.layers.size() ||
            paint.layers[sibling].id == parent) {
            edge();
            return;
        }
        std::rotate(at(start), at(index + 1), at(sibling + 1));
    } else {
        if (start == 0) {
            say(paint.layers[index].name + " is at the bottom");
            return;
        }
        if (paint.layers[start - 1].parent != parent) {
            edge();
            return;
        }
        const auto below = dcc::folder_block_start(view, start - 1);
        std::rotate(at(below), at(start), at(index + 1));
    }
    for (std::size_t i = 0; i < paint.layers.size(); ++i)
        if (paint.layers[i].id == id)
            paint.active_layer = i;
    paint.composite_dirty = true;
    paint_unsaved = true;
    static_cast<void>(
        record_layer_order(up ? "Raise layer" : "Lower layer", before));
    say(paint.layer()->name + (up ? " raised" : " lowered"));
}

void Viewport::add_layer_folder() {
    if (!paint.active() || paint.layer() == nullptr ||
        paint_history.stroke_open())
        return;
    const auto index = paint.active_layer;
    int depth = 0;
    for (std::uint32_t p = paint.layers[index].parent; p != 0; ++depth) {
        std::uint32_t next = 0;
        for (const auto &l : paint.layers)
            if (l.id == p)
                next = l.parent;
        p = next;
    }
    if (depth + 1 >= dcc::kMaxFolderDepth) {
        say("Folders nest no deeper");
        return;
    }
    PaintLayer folder;
    int count = 1;
    for (const auto &l : paint.layers)
        count += l.folder ? 1 : 0;
    if (!make_paint_layer(folder, "Folder " + std::to_string(count), 1)) {
        say("Layer targets unavailable on this driver");
        return;
    }
    const auto before = current_layer_order(paint);
    folder.id = paint.next_layer_id++;
    folder.folder = true;
    folder.parent = paint.layers[index].parent;
    auto &held = paint.layers[index];
    const auto was = layer_procedural_state(held);
    held.parent = folder.id;
    std::vector<dcc::StateDelta> member{
        {held.id, was, layer_procedural_state(held)}};
    paint.layers.insert(paint.layers.begin() +
                            static_cast<std::ptrdiff_t>(index + 1),
                        std::move(folder));
    paint.active_layer = index + 1;
    paint.composite_dirty = true;
    paint_unsaved = true;
    static_cast<void>(
        record_layer_order("Add folder", before, std::move(member)));
    say("Added " + paint.layer()->name + " holding " +
        paint.layers[index].name +
        "  (Ctrl+Alt+K moves a layer in, Ctrl+Alt+J out)");
}

void Viewport::move_into_folder(bool into) {
    if (!paint.active() || paint.layer() == nullptr ||
        paint_history.stroke_open())
        return;
    const std::span<const PaintLayer> view(paint.layers);
    const auto index = paint.active_layer;
    const auto start = dcc::folder_block_start(view, index);
    auto &layer = paint.layers[index];
    const auto id = layer.id;
    const auto at = [&](std::size_t i) {
        return paint.layers.begin() + static_cast<std::ptrdiff_t>(i);
    };
    const auto before = current_layer_order(paint);
    const auto was = layer_procedural_state(layer);
    std::string where;
    if (into) {
        // The sibling block just above, if it is a folder: the layer becomes
        // its top member.
        std::size_t sibling = index + 1;
        while (sibling < paint.layers.size() &&
               paint.layers[sibling].parent != layer.parent &&
               paint.layers[sibling].id != layer.parent)
            ++sibling;
        if (sibling >= paint.layers.size() ||
            paint.layers[sibling].id == layer.parent ||
            !paint.layers[sibling].folder) {
            say("No folder just above " + layer.name +
                "  (Ctrl+Alt+N makes one)");
            return;
        }
        int depth = 0;
        for (std::uint32_t p = paint.layers[sibling].id; p != 0; ++depth) {
            std::uint32_t next = 0;
            for (const auto &l : paint.layers)
                if (l.id == p)
                    next = l.parent;
            p = next;
        }
        if (layer.folder && depth + 1 >= dcc::kMaxFolderDepth) {
            say("Folders nest no deeper");
            return;
        }
        layer.parent = paint.layers[sibling].id;
        where = "into " + paint.layers[sibling].name;
        std::rotate(at(start), at(index + 1), at(sibling));
    } else {
        if (layer.parent == 0) {
            say(layer.name + " is not in a folder");
            return;
        }
        std::size_t holder = index + 1;
        while (holder < paint.layers.size() &&
               paint.layers[holder].id != layer.parent)
            ++holder;
        if (holder >= paint.layers.size())
            return;
        // Out over the top of its folder, so it stays where it was drawn
        // relative to everything outside.
        layer.parent = paint.layers[holder].parent;
        where = "out of " + paint.layers[holder].name;
        std::rotate(at(start), at(index + 1), at(holder + 1));
    }
    std::size_t now = index;
    for (std::size_t i = 0; i < paint.layers.size(); ++i)
        if (paint.layers[i].id == id)
            now = i;
    paint.active_layer = now;
    std::vector<dcc::StateDelta> member{
        {id, was, layer_procedural_state(paint.layers[now])}};
    paint.composite_dirty = true;
    paint_unsaved = true;
    static_cast<void>(record_layer_order(
        into ? "Into folder" : "Out of folder", before, std::move(member)));
    say(paint.layers[now].name + " moved " + where);
}

// Ctrl+H.
void Viewport::toggle_layer_visible() {
    auto *layer = paint.layer();
    if (layer == nullptr)
        return;
    const auto before = layer_procedural_state(*layer);
    layer->visible = !layer->visible;
    paint.composite_dirty = true;
    paint_unsaved = true;
    record_layer_edit(layer->visible ? "Show layer" : "Hide layer", before);
    say(layer->name + (layer->visible ? " shown" : " hidden"));
}

void Viewport::collect_removed_layers() {
    if (paint.removed.empty())
        return;
    const auto held = dcc::layer_ids_held_by(paint_history);
    std::erase_if(paint.removed, [&](PaintLayer &layer) {
        if (std::ranges::binary_search(held, layer.id))
            return false;
        destroy_paint_layer(layer);
        return true;
    });
}

// Renders the layer's material graph and stamps it over the layer's
// channels, repeated fill_scale times across the UVs. A channel the graph
// has no output for is left transparent, so the stack below shows through it
// the way a disabled channel does on a Substance fill layer.
// The tri-planar fill's uniforms for `layer`: the painted object's bounding
// box in its own space, which is what the repeats are counted across, and
// the blend's sharpness. Builds the seam skirt the fill is drawn with.
bool Viewport::prepare_triplanar_fill(const PaintLayer &layer) {
    if (paint.object < 0 || paint.object >= object_count())
        return false;
    const auto indices = object_indices(scene, paint.object);
    dcc::Vec3 box_lo{std::numeric_limits<float>::max(),
                     std::numeric_limits<float>::max(),
                     std::numeric_limits<float>::max()};
    dcc::Vec3 box_hi{-box_lo.x, -box_lo.y, -box_lo.z};
    for (const auto index : indices) {
        if (index >= scene.vertices.size())
            continue;
        const auto &p = scene.vertices[index].position;
        box_lo = {std::min(box_lo.x, p.x), std::min(box_lo.y, p.y),
                  std::min(box_lo.z, p.z)};
        box_hi = {std::max(box_hi.x, p.x), std::max(box_hi.y, p.y),
                  std::max(box_hi.z, p.z)};
    }
    if (!(box_lo.x <= box_hi.x)) {
        say("Fill failed: the object has no geometry to project onto");
        return false;
    }
    static_cast<void>(
        build_paint_skirt(paint, scene, paint.object, geometry_revision));
    glUseProgram(triplanar_pipe);
    glUniform1i(glGetUniformLocation(triplanar_pipe, "source"), 0);
    glUniform3f(glGetUniformLocation(triplanar_pipe, "box_origin"), box_lo.x,
                box_lo.y, box_lo.z);
    glUniform1f(glGetUniformLocation(triplanar_pipe, "box_extent"),
                std::max({box_hi.x - box_lo.x, box_hi.y - box_lo.y,
                          box_hi.z - box_lo.z}));
    glUniform1f(glGetUniformLocation(triplanar_pipe, "repeats"),
                layer.fill_scale);
    glUniform1f(glGetUniformLocation(triplanar_pipe, "sharpness"),
                layer.fill_sharpness);
    return true;
}

// One channel of a tri-planar fill into the bound attachment: cleared, the
// skirt's gutter band, then the mesh over it, so every texel inside an
// island is the mesh's own.
void Viewport::draw_triplanar_fill(bool normal) {
    glUniform1i(glGetUniformLocation(triplanar_pipe, "is_normal"),
                normal ? 1 : 0);
    glClearColor(0.F, 0.F, 0.F, 0.F);
    glClear(GL_COLOR_BUFFER_BIT);
    if (paint.skirt_vertices > 0) {
        glBindVertexArray(paint.skirt_vao);
        glDrawArrays(GL_TRIANGLES, 0, paint.skirt_vertices);
    }
    const auto &node = scene.objects[static_cast<std::size_t>(paint.object)];
    const auto last = std::min<std::size_t>(
        static_cast<std::size_t>(node.first_draw) + node.draw_count,
        scene.draws.size());
    // The scene's own draw ranges, as build_paint_uv_mask reads the VAO.
    glBindVertexArray(vao);
    for (std::size_t di = node.first_draw; di < last; ++di) {
        const auto &draw = scene.draws[di];
        glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(draw.index_count),
                       GL_UNSIGNED_INT,
                       reinterpret_cast<const void *>(
                           static_cast<std::uintptr_t>(draw.first_index) *
                           sizeof(std::uint32_t)));
    }
    glBindVertexArray(blur_vao);
}

bool Viewport::render_fill_layer(PaintLayer &layer) {
    // A fill writes every channel its graph has, each through its own
    // attachment, so the layer is made whole first.
    if (!ensure_layer_channels(layer, kAllChannels, paint.resolution)) {
        say("Fill failed: no GPU memory left for this layer's channels");
        return false;
    }
    dcc::MaterialGraph graph;
    try {
        graph = dcc::material_graph_from_json(layer.fill);
    } catch (const std::exception &error) {
        say(std::string("Fill failed: ") + error.what());
        return false;
    }
    const bool baked = paint_bake_current();
    const auto &inputs = baked ? paint.bake : dcc::GraphInputs{};
    // One repeat's worth of texels: the graph is resolution independent, so
    // a fill tiled eight times renders at an eighth of the session size.
    const auto tile = static_cast<std::uint32_t>(
        std::clamp(static_cast<int>(static_cast<float>(paint.resolution) /
                                    layer.fill_scale),
                   128, paint.resolution));
    // Each output as a texture the stamp below can sample: straight from the
    // GPU evaluator, or uploaded from the CPU one when that is unavailable.
    std::map<std::string, dcc::GpuGraphTexture> gpu_images;
    std::map<std::string, GLuint> sources;
    std::vector<GLuint> uploaded;
    std::string path = "GPU";
    const auto start = PaintClock::now();
    try {
        if (!material_gpu)
            material_gpu = std::make_unique<dcc::GpuMaterialGraph>();
        gpu_images = material_gpu->render(graph, tile, inputs);
        for (const auto &[name, image] : gpu_images)
            sources[name] = image.texture;
    } catch (const std::invalid_argument &error) {
        say(std::string("Fill failed: ") + error.what());
        return false;
    } catch (const std::exception &error) {
        std::cout << "GPU material graph unavailable, using the CPU: "
                  << error.what() << '\n'
                  << std::flush;
        material_gpu.reset();
        path = "CPU";
        std::map<std::string, dcc::GraphImage> images;
        try {
            images = dcc::render_material_graph(graph, std::min(tile, 1024U),
                                                inputs);
        } catch (const std::exception &cpu_error) {
            say(std::string("Fill failed: ") + cpu_error.what());
            return false;
        }
        std::vector<std::uint8_t> bytes;
        for (const auto &[name, image] : images) {
            const bool wide = name == "normal" || name == "height";
            std::vector<std::uint16_t> bytes16;
            if (wide) {
                try {
                    bytes16 = dcc::graph_image_rgba16(image);
                } catch (const std::exception &upload_error) {
                    if (!uploaded.empty())
                        glDeleteTextures(static_cast<GLsizei>(uploaded.size()),
                                         uploaded.data());
                    say(std::string("Fill failed: ") + upload_error.what());
                    return false;
                }
            } else {
                bytes.resize(image.texels() * 4);
                for (std::size_t t = 0; t < image.texels(); ++t) {
                    const auto rgba =
                        image.rgba(static_cast<std::int64_t>(t % image.width),
                                   static_cast<std::int64_t>(t / image.width));
                    for (std::size_t k = 0; k < 4; ++k)
                        bytes[t * 4 + k] =
                            static_cast<std::uint8_t>(std::lround(
                                std::clamp(rgba[k], 0.F, 1.F) * 255.F));
                }
            }
            GLuint texture{};
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, wide ? GL_RGBA16 : GL_RGBA8,
                         static_cast<GLsizei>(image.width),
                         static_cast<GLsizei>(image.height), 0, GL_RGBA,
                         wide ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE,
                         wide ? static_cast<const void *>(bytes16.data())
                              : static_cast<const void *>(bytes.data()));
            uploaded.push_back(texture);
            sources[name] = texture;
        }
    }
    layer.fill_name = graph.name;
    const bool triplanar =
        layer.fill_projection == dcc::FillProjection::triplanar;
    if (triplanar && !prepare_triplanar_fill(layer))
        return false;
    glViewport(0, 0, paint.resolution, paint.resolution);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glUseProgram(seed_pipe);
    glUniform1i(glGetUniformLocation(seed_pipe, "source"), 0);
    glUniform1i(glGetUniformLocation(seed_pipe, "has_source"), 1);
    glUniform1i(glGetUniformLocation(seed_pipe, "opaque"), 1);
    glUniform1f(glGetUniformLocation(seed_pipe, "uv_scale"), layer.fill_scale);
    glActiveTexture(GL_TEXTURE0);
    glBindVertexArray(blur_vao);
    if (triplanar)
        glUseProgram(triplanar_pipe);
    for (std::size_t c = 0; c < kChannelCount; ++c) {
        glBindFramebuffer(GL_FRAMEBUFFER, page_fbo(layer.fbo, layer.fbo_extra,
                                                   c / kPageChannels));
        const auto attachment =
            static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + c % kPageChannels);
        glDrawBuffers(1, &attachment);
        const auto it = sources.find(kFillOutputs[c]);
        layer.authored[c] = it != sources.end();
        if (it == sources.end()) {
            glClearColor(0.F, 0.F, 0.F, 0.F);
            glClear(GL_COLOR_BUFFER_BIT);
            continue;
        }
        glBindTexture(GL_TEXTURE_2D, it->second);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                        GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1000);
        glGenerateMipmap(GL_TEXTURE_2D);
        if (triplanar)
            draw_triplanar_fill(c == kChNormal);
        else
            glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    glUseProgram(seed_pipe);
    for (std::size_t page = 0; page < kPageCount; ++page) {
        glBindFramebuffer(GL_FRAMEBUFFER,
                          page_fbo(layer.fbo, layer.fbo_extra, page));
        page_draw_buffers(page);
    }
    glUniform1f(glGetUniformLocation(seed_pipe, "uv_scale"), 1.F);
    glUniform1i(glGetUniformLocation(seed_pipe, "opaque"), 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (material_gpu)
        material_gpu->release(gpu_images);
    if (!uploaded.empty())
        glDeleteTextures(static_cast<GLsizei>(uploaded.size()),
                         uploaded.data());
    glEnable(GL_DEPTH_TEST);
    std::cout << "fill " << graph.name << ": " << tile << "px tile on the "
              << path << ", " << paint_ms_since(start) << " ms\n"
              << std::flush;
    // A fill's channels are a function of its graph, repeats and the bake --
    // strokes never land on them -- so the tile history has nothing here to
    // invalidate. Undo re-renders from the recorded parameters instead.
    layer.fill_dirty = false;
    paint.composite_dirty = true;
    paint_unsaved = true;
    return true;
}

void Viewport::add_fill_layer() {
    if (!paint.active())
        return;
    const auto library = material_library();
    if (library.empty()) {
        say("No materials in resources/materials");
        return;
    }
    std::ifstream file(library.front(), std::ios::binary);
    std::ostringstream text;
    text << file.rdbuf();
    if (add_fill_layer_from(text.str()))
        say("Added " + paint.layers.back().name +
            "  (Ctrl+Shift+F material, Ctrl+U repeats)");
}

// A new fill layer on top, rendered from `graph_json`, as one undo step. A
// graph that will not render leaves no layer behind.
bool Viewport::add_fill_layer_from(std::string graph_json) {
    const auto before = current_layer_order(paint);
    if (!add_paint_layer("Fill"))
        return false;
    auto &layer = paint.layers.back();
    layer.fill = std::move(graph_json);
    if (!render_fill_layer(layer)) {
        destroy_paint_layer(layer);
        paint.layers.pop_back();
        paint.active_layer = paint.layers.size() - 1;
        return false;
    }
    layer.name = layer.fill_name == kBrushFillName
                     ? std::string(kBrushFillName)
                     : "Fill " + layer.fill_name;
    static_cast<void>(record_layer_order("Add fill layer", before));
    return true;
}

// A constant graph: one uniform per armed channel, at the value a stroke
// would lay down, and outputs for those channels only -- so the fill holds
// just them and every other channel shows the layers below.
std::string Viewport::brush_fill_graph() {
    std::string nodes, outputs;
    for (std::size_t c = 0; c < kChannelCount; ++c) {
        if (!channel_armed[c])
            continue;
        const auto v = channel_paint_value(c);
        char node[192];
        if (channel_is_color(c) || c == kChNormal)
            std::snprintf(node, sizeof node,
                          R"({"id": "c%zu", "type": "uniform", "params": )"
                          R"({"color": [%.9g, %.9g, %.9g]}})",
                          c, static_cast<double>(v.r),
                          static_cast<double>(v.g), static_cast<double>(v.b));
        else
            std::snprintf(node, sizeof node,
                          R"({"id": "c%zu", "type": "uniform", "params": )"
                          R"({"color": [%.9g]}})",
                          c, static_cast<double>(v.r));
        nodes += (nodes.empty() ? "" : ", ") + std::string(node);
        outputs += (outputs.empty() ? "" : ", ") + std::string("\"") +
                   kFillOutputs[c] + "\": \"c" + std::to_string(c) + "\"";
    }
    return std::string(R"({"format": "formwright.material/1", "name": ")") +
           kBrushFillName + R"(", "size": 16, "nodes": [)" + nodes +
           R"(], "outputs": {)" + outputs + "}}";
}

void Viewport::add_brush_fill_layer() {
    if (!paint.active())
        return;
    if (armed_count() == 0) {
        say("Arm a channel first: a brush fill holds the armed channels");
        return;
    }
    if (add_fill_layer_from(brush_fill_graph()))
        say("Added a brush fill: " +
            layer_channel_letters(paint.layers.back(), " ") +
            "  (Set from Brush updates it)");
}

void Viewport::set_brush_fill_from_brush() {
    auto *layer = paint.layer();
    if (layer == nullptr || layer->fill_name != kBrushFillName)
        return;
    if (armed_count() == 0) {
        say("Arm a channel first: a brush fill holds the armed channels");
        return;
    }
    const auto before = layer_procedural_state(*layer);
    const auto was = layer->fill;
    layer->fill = brush_fill_graph();
    if (!render_fill_layer(*layer)) {
        layer->fill = was;
        static_cast<void>(render_fill_layer(*layer));
        return;
    }
    paint.composite_dirty = true;
    paint_unsaved = true;
    record_layer_edit("Set fill from brush", before);
    say("Fill set from the brush: " + layer_channel_letters(*layer, " "));
}

// A filter layer on top, changing the channels armed now -- the channels a
// stroke would write -- with the first preset. Ctrl+Shift+F steps through
// the others, opacity sets its strength and a mask where it applies.
void Viewport::add_filter_layer() {
    if (!paint.active())
        return;
    const auto before = current_layer_order(paint);
    const auto &preset = dcc::layer_filter_presets().front();
    if (!add_paint_layer(std::string("Filter ") + preset.name))
        return;
    auto &layer = paint.layers.back();
    layer.filter = preset.filter;
    for (std::size_t c = 0; c < kChannelCount; ++c)
        layer.authored[c] = channel_armed[c];
    paint.composite_dirty = true;
    static_cast<void>(record_layer_order("Add filter layer", before));
    std::string channels;
    for (std::size_t c = 0; c < kChannelCount; ++c)
        if (layer.authored[c])
            channels +=
                std::string(channels.empty() ? "" : ", ") + kChannelNames[c];
    say("Added " + layer.name + " on " +
        (channels.empty() ? std::string("no channel -- arm one first")
                          : channels) +
        "  (Ctrl+Shift+F next filter)");
}

GLuint Viewport::render_anchor(const PaintLayer &masked,
                               const dcc::MaskEffect &effect) {
    const auto index_of = [&](auto match) -> std::size_t {
        for (std::size_t i = 0; i < paint.layers.size(); ++i)
            if (match(paint.layers[i]))
                return i;
        return paint.layers.size();
    };
    const auto source = index_of(
        [&](const PaintLayer &l) { return l.id == effect.anchor_layer; });
    const auto self =
        index_of([&](const PaintLayer &l) { return &l == &masked; });
    // Only below: a mask reading itself or a layer above would depend on
    // its own result. A deleted source reads black until undo returns it.
    if (source >= self || effect.anchor_channel >= kChannelCount)
        return 0;
    composite_end = source + 1;
    composite_paint_layers();
    composite_end = static_cast<std::size_t>(-1);
    GLuint gray{}, fbo{};
    gray = make_paint_channel_texture(paint.resolution);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           gray, 0);
    const GLenum attachment = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &attachment);
    glViewport(0, 0, paint.resolution, paint.resolution);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glUseProgram(anchor_pipe);
    glUniform1i(glGetUniformLocation(anchor_pipe, "source"), 0);
    glUniform1i(glGetUniformLocation(anchor_pipe, "colour"),
                effect.anchor_channel == kChBase ||
                        effect.anchor_channel == kChEmissive
                    ? 1
                    : 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, paint.tex[effect.anchor_channel]);
    glBindVertexArray(blur_vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    glEnable(GL_DEPTH_TEST);
    // The shown composite now stops at the source; the whole stack goes back
    // on the next frame.
    paint.composite_dirty = true;
    return gray;
}

void Viewport::refresh_anchored_masks() {
    // Bottom up: an anchor reads the stack below it, masks included, so those
    // are current before anything above reads them.
    for (auto &layer : paint.layers)
        if (layer.has_mask() &&
            dcc::mask_stack_uses_anchor(*layer.mask_stack)) {
            layer.anchor_dirty = true;
            refresh_layer_mask(layer);
        }
}

void Viewport::anchor_mask() {
    auto *layer = paint.layer();
    if (layer == nullptr)
        return;
    const auto index = paint.active_layer;
    if (index == 0) {
        say("An anchor reads a layer below; " + layer->name +
            " is the bottom layer");
        return;
    }
    const auto before = layer_procedural_state(*layer);
    if (!ensure_mask_stack(*layer))
        return;
    auto &effects = layer->mask_stack->effects;
    auto it = std::ranges::find(effects, dcc::MaskEffectKind::anchor,
                                &dcc::MaskEffect::kind);
    std::size_t source = index - 1;
    if (it == effects.end()) {
        dcc::MaskEffect effect;
        effect.kind = dcc::MaskEffectKind::anchor;
        effects.insert(effects.begin(), effect);
        it = effects.begin();
        // The mask is then what the anchor reads, and black where it reads
        // nothing.
        layer->mask_stack->start = 0.F;
    } else {
        // The next layer down, wrapping back to the one just below.
        for (std::size_t i = 0; i < index; ++i)
            if (paint.layers[i].id == it->anchor_layer)
                source = i == 0 ? index - 1 : i - 1;
    }
    const auto &from = paint.layers[source];
    it->anchor_layer = from.id;
    it->anchor_channel = static_cast<std::uint32_t>(paint_channel);
    it->label = from.name + " " + kChannelNames[paint_channel];
    layer->mask_enabled = true;
    layer->effect_dirty = true;
    refresh_layer_mask(*layer);
    record_layer_edit("Anchor", before);
    paint_unsaved = true;
    say(layer->name + ": mask follows " + it->label +
        "  (Ctrl+I next layer down)");
}

namespace {
// The layer's ID mask effect, or null.
dcc::MaskEffect *id_effect(PaintLayer &layer) {
    if (!layer.mask_stack)
        return nullptr;
    auto &effects = layer.mask_stack->effects;
    const auto it = std::ranges::find_if(
        effects, [](const auto &e) { return dcc::id_mask_of(e).has_value(); });
    return it == effects.end() ? nullptr : &*it;
}

// The nearest of an object's triangles along a world-space ray: its draw (a
// scene draw index), the triangle's place in that draw, and the UV there.
struct SurfaceHit {
    std::array<float, 2> uv{};
    std::size_t draw{};
    std::size_t triangle{};
    float t{std::numeric_limits<float>::infinity()};
    [[nodiscard]] bool hit() const { return std::isfinite(t); }
};
SurfaceHit nearest_surface_hit(const dcc::PreviewScene &scene,
                               std::size_t object, const Mat4 &model,
                               dcc::Vec3 origin, dcc::Vec3 dir) {
    SurfaceHit best;
    const auto &node = scene.objects[object];
    const auto last = std::min<std::size_t>(
        static_cast<std::size_t>(node.first_draw) + node.draw_count,
        scene.draws.size());
    for (std::size_t di = node.first_draw; di < last; ++di) {
        const auto &draw = scene.draws[di];
        const auto end = std::min<std::size_t>(
            static_cast<std::size_t>(draw.first_index) + draw.index_count,
            scene.indices.size());
        for (std::size_t i = draw.first_index; i + 2 < end; i += 3) {
            const auto ia = scene.indices[i], ib = scene.indices[i + 1],
                       ic = scene.indices[i + 2];
            if (std::max({ia, ib, ic}) >= scene.vertices.size())
                continue;
            const auto &va = scene.vertices[ia], &vb = scene.vertices[ib],
                       &vc = scene.vertices[ic];
            const auto a = mat4_point(model, va.position);
            const auto e1 = sub(mat4_point(model, vb.position), a);
            const auto e2 = sub(mat4_point(model, vc.position), a);
            const auto p = cross(dir, e2);
            const float det = dot(e1, p);
            if (std::abs(det) < 1e-20F)
                continue;
            const auto s = sub(origin, a);
            const float u = dot(s, p) / det;
            const auto q = cross(s, e1);
            const float v = dot(dir, q) / det;
            const float t = dot(e2, q) / det;
            if (u < 0.F || v < 0.F || u + v > 1.F || t < 0.F || t >= best.t)
                continue;
            best.t = t;
            const float w = 1.F - u - v;
            best.uv = {va.u * w + vb.u * u + vc.u * v,
                       va.v * w + vb.v * u + vc.v * v};
            best.draw = di;
            best.triangle = (i - draw.first_index) / 3;
        }
    }
    return best;
}
} // namespace

void Viewport::arm_id_pick() {
    if (paint.layer() == nullptr) {
        say("No layer to mask");
        return;
    }
    if (!ensure_paint_bake())
        return;
    paint.id_picking = true;
    paint.freeze_picking = false;
    say("ID mask: click a region  (Shift+click adds, right click cancels)");
}

bool Viewport::pick_id_region(int mx, int my, bool add) {
    auto *layer = paint.layer();
    if (layer == nullptr || !ensure_paint_bake()) {
        paint.id_picking = false;
        return false;
    }
    // The nearest of the painted object's triangles under the pointer, in
    // world space.
    dcc::Vec3 origin{}, dir{};
    pointer_ray(mx, my, origin, dir);
    const auto object = static_cast<std::size_t>(paint.object);
    const auto &node = scene.objects[object];
    const Mat4 identity{};
    const Mat4 &model =
        object < object_model.size() ? object_model[object] : identity;
    bool has_face_sets = false;
    const auto last = std::min<std::size_t>(
        static_cast<std::size_t>(node.first_draw) + node.draw_count,
        scene.draws.size());
    for (std::size_t di = node.first_draw; di < last; ++di)
        has_face_sets = has_face_sets || !scene.draws[di].face_sets.empty();
    const auto found = nearest_surface_hit(scene, object, model, origin, dir);
    const auto uv = found.uv;
    const auto slot = static_cast<std::uint32_t>(found.draw - node.first_draw);
    if (!found.hit()) {
        say("ID mask: no surface under the pointer");
        return false;
    }
    const auto before = layer_procedural_state(*layer);
    if (!ensure_mask_stack(*layer)) {
        paint.id_picking = false;
        return false;
    }
    auto *effect = id_effect(*layer);
    dcc::IdMask id;
    if (effect != nullptr) {
        id = *dcc::id_mask_of(*effect);
    } else {
        // A one-material sculpt is told apart by its face sets.
        id.source = has_face_sets && slot == 0 && node.draw_count == 1
                        ? dcc::IdMapSource::face_set
                        : dcc::IdMapSource::material;
    }
    const auto map = paint.bake.find(dcc::id_map_name(id.source));
    if (map == paint.bake.end() || map->second.pixels.empty()) {
        say("ID mask: the bake has no ID map");
        return false;
    }
    const auto &image = map->second;
    const auto texel = image.rgba(
        static_cast<std::int64_t>(uv[0] * static_cast<float>(image.width)),
        static_cast<std::int64_t>(uv[1] * static_cast<float>(image.height)));
    const std::array<float, 3> color{texel[0], texel[1], texel[2]};
    const bool known = std::ranges::any_of(id.colors, [&](const auto &c) {
        return std::hypot(c[0] - color[0], c[1] - color[1], c[2] - color[2]) <=
               id.tolerance;
    });
    if (!add)
        id.colors = {color};
    else if (!known && id.colors.size() < dcc::kColorMatchLimit)
        id.colors.push_back(color);
    auto made = dcc::make_id_mask_effect(id);
    if (effect != nullptr) {
        made.op = effect->op;
        made.opacity = effect->opacity;
        made.enabled = effect->enabled;
        *effect = std::move(made);
    } else {
        // Under the paint, like a library generator, on a black start: the
        // layer shows exactly in the picked regions.
        layer->mask_stack->effects.insert(layer->mask_stack->effects.begin(),
                                          std::move(made));
        layer->mask_stack->start = 0.F;
    }
    paint.id_picking = add;
    layer->mask_enabled = true;
    layer->effect_dirty = true;
    refresh_layer_mask(*layer);
    record_layer_edit("ID mask", before);
    paint_unsaved = true;
    const auto picked = dcc::id_mask_of(*id_effect(*layer))->colors.size();
    say(layer->name + ": ID mask, " + std::to_string(picked) +
        (picked == 1 ? " region" : " regions") + " by " +
        (id.source == dcc::IdMapSource::face_set ? "face set" : "material") +
        (add ? "  (Shift+click adds more, right click ends)"
             : "  (Ctrl+Shift+I, Shift+click to add)"));
    return true;
}

namespace {
// An object's whole triangles in draw order, with what each belongs to: its
// material slot and face set (0 none). `draw_first[k]` is where the object's
// k-th draw starts in that order.
struct ObjectTriangles {
    std::vector<std::uint32_t> indices;
    std::vector<std::size_t> draw_first;
    std::vector<std::uint32_t> slot, face_set;
};
ObjectTriangles gather_object_triangles(const dcc::PreviewScene &scene,
                                        std::size_t object) {
    ObjectTriangles out;
    const auto &node = scene.objects[object];
    const auto last = std::min<std::size_t>(
        static_cast<std::size_t>(node.first_draw) + node.draw_count,
        scene.draws.size());
    for (std::size_t di = node.first_draw; di < last; ++di) {
        const auto &draw = scene.draws[di];
        out.draw_first.push_back(out.slot.size());
        const auto first =
            std::min<std::size_t>(draw.first_index, scene.indices.size());
        const auto count =
            std::min<std::size_t>(draw.index_count,
                                  scene.indices.size() - first) /
            3;
        for (std::size_t t = 0; t < count; ++t) {
            for (std::size_t k = 0; k < 3; ++k)
                out.indices.push_back(scene.indices[first + t * 3 + k]);
            out.slot.push_back(
                static_cast<std::uint32_t>(di - node.first_draw));
            out.face_set.push_back(
                t < draw.face_sets.size() ? draw.face_sets[t] : 0U);
        }
    }
    return out;
}
// The session's island per triangle, kept until the mesh changes.
void ensure_freeze_islands(PaintSession &paint, const dcc::PreviewScene &scene,
                           const ObjectTriangles &tris,
                           std::uint64_t revision) {
    if (paint.freeze_islands_revision == revision &&
        paint.freeze_islands.size() == tris.slot.size())
        return;
    std::vector<dcc::SeamVertex> corners;
    corners.reserve(scene.vertices.size());
    for (const auto &v : scene.vertices)
        corners.push_back({v.position, v.u, v.v});
    paint.freeze_islands =
        dcc::build_uv_island_layout(corners, tris.indices).triangle_islands;
    paint.freeze_islands.resize(tris.slot.size(), UINT32_MAX);
    paint.freeze_islands_revision = revision;
}
} // namespace

void Viewport::say_freeze() {
    const auto n = paint.freeze_regions.size();
    std::string text =
        !paint.freezing()
            ? std::string(paint.freeze_on ? "Nothing frozen" : "Freeze off")
            : "Frozen: " +
                  (n == 0 ? std::string("everything")
                          : std::to_string(n) +
                                (n == 1 ? " region" : " regions")) +
                  (paint.freeze_invert && n != 0 ? ", inverted" : "");
    if (paint.freeze_picking)
        text += "  -- click a " +
                std::string(paint_freeze_by_name(paint.freeze_by)) +
                " to freeze or thaw it (Ctrl+Alt+I: by " +
                paint_freeze_by_name(static_cast<PaintFreezeBy>(
                    (static_cast<int>(paint.freeze_by) + 1) %
                    static_cast<int>(PaintFreezeBy::count))) +
                ", right click ends)";
    say(text);
}

void Viewport::arm_freeze_pick() {
    if (!paint.active()) {
        say("Freeze: start painting first");
        return;
    }
    if (paint.freeze_picking)
        paint.freeze_by = static_cast<PaintFreezeBy>(
            (static_cast<int>(paint.freeze_by) + 1) %
            static_cast<int>(PaintFreezeBy::count));
    paint.freeze_picking = true;
    paint.id_picking = false;
    say_freeze();
}

bool Viewport::pick_freeze_region(int mx, int my) {
    if (!paint.active())
        return false;
    dcc::Vec3 origin{}, dir{};
    pointer_ray(mx, my, origin, dir);
    const auto object = static_cast<std::size_t>(paint.object);
    if (object >= scene.objects.size())
        return false;
    const Mat4 identity{};
    const Mat4 &model =
        object < object_model.size() ? object_model[object] : identity;
    const auto found = nearest_surface_hit(scene, object, model, origin, dir);
    if (!found.hit()) {
        say("Freeze: no surface under the pointer");
        return false;
    }
    const auto tris = gather_object_triangles(scene, object);
    const auto k = found.draw - scene.objects[object].first_draw;
    const auto t =
        (k < tris.draw_first.size() ? tris.draw_first[k] : 0) + found.triangle;
    if (t >= tris.slot.size())
        return false;
    PaintFreezeRegion region{paint.freeze_by, 0};
    if (paint.freeze_by == PaintFreezeBy::material) {
        region.id = tris.slot[t];
    } else if (paint.freeze_by == PaintFreezeBy::face_set) {
        region.id = tris.face_set[t];
        if (region.id == 0) {
            say("Freeze: no face set there (Ctrl+Alt+I picks by another "
                "region)");
            return false;
        }
    } else {
        ensure_freeze_islands(paint, scene, tris, geometry_revision);
        region.id = paint.freeze_islands[t];
        if (region.id == UINT32_MAX) {
            say("Freeze: no UV island there");
            return false;
        }
    }
    auto &regions = paint.freeze_regions;
    if (const auto it = std::ranges::find(regions, region);
        it != regions.end())
        regions.erase(it);
    else
        regions.push_back(region);
    paint.freeze_on = true;
    paint.freeze_dirty = true;
    say_freeze();
    return true;
}

void Viewport::invert_freeze() {
    if (!paint.active())
        return;
    paint.freeze_invert = !paint.freeze_invert;
    paint.freeze_on = true;
    paint.freeze_dirty = true;
    say_freeze();
}

void Viewport::clear_freeze() {
    paint.freeze_regions.clear();
    paint.freeze_invert = false;
    paint.freeze_dirty = true;
    say_freeze();
}

void Viewport::toggle_freeze() {
    paint.freeze_on = !paint.freeze_on;
    say_freeze();
}

bool Viewport::ensure_paint_freeze() {
    if (!paint.active() || !paint.freezing())
        return false;
    if (!paint.freeze_dirty && paint.freeze_tex != 0 &&
        paint.freeze_resolution == paint.resolution &&
        paint.freeze_revision == geometry_revision)
        return true;
    const auto object = static_cast<std::size_t>(paint.object);
    if (object >= scene.objects.size() || freeze_raster_pipe == 0 ||
        freeze_finish_pipe == 0)
        return false;
    const auto tris = gather_object_triangles(scene, object);
    if (std::ranges::any_of(paint.freeze_regions, [](const auto &r) {
            return r.by == PaintFreezeBy::uv_island;
        }))
        ensure_freeze_islands(paint, scene, tris, geometry_revision);
    std::vector<std::uint32_t> chosen;
    for (std::size_t t = 0; t < tris.slot.size(); ++t) {
        const bool picked =
            std::ranges::any_of(paint.freeze_regions, [&](const auto &r) {
                switch (r.by) {
                case PaintFreezeBy::material:
                    return tris.slot[t] == r.id;
                case PaintFreezeBy::face_set:
                    return tris.face_set[t] == r.id;
                default:
                    return t < paint.freeze_islands.size() &&
                           paint.freeze_islands[t] == r.id;
                }
            });
        if (picked)
            chosen.insert(
                chosen.end(),
                tris.indices.begin() + static_cast<std::ptrdiff_t>(t * 3),
                tris.indices.begin() + static_cast<std::ptrdiff_t>(t * 3 + 3));
    }
    const int res = paint.resolution;
    if (paint.freeze_tex == 0 || paint.freeze_resolution != res) {
        destroy_paint_freeze(paint);
        if (!make_coverage_target(paint.freeze_fbo, paint.freeze_tex, res)) {
            destroy_paint_freeze(paint);
            say("Freeze unavailable: no GPU memory for its map");
            return false;
        }
        // Linear for the tint on the model; strokes fetch exact texels.
        glBindTexture(GL_TEXTURE_2D, paint.freeze_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        paint.freeze_resolution = res;
    }
    // The picked triangles and every triangle, each into a target of its
    // own, then the finish pass combines them into the map.
    std::array<GLuint, 2> fbo{}, tex{};
    bool ready = true;
    for (std::size_t i = 0; i < 2; ++i)
        ready = make_coverage_target(fbo[i], tex[i], res) && ready;
    GLint saved_viewport[4]{};
    glGetIntegerv(GL_VIEWPORT, saved_viewport);
    const bool culling = glIsEnabled(GL_CULL_FACE) != 0;
    GLint saved_fbo = 0, saved_program = 0, saved_vao = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &saved_fbo);
    glGetIntegerv(GL_CURRENT_PROGRAM, &saved_program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &saved_vao);
    if (ready) {
        glViewport(0, 0, res, res);
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_CULL_FACE);
        GLuint list{};
        glGenBuffers(1, &list);
        glBindVertexArray(vao);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, list);
        glUseProgram(freeze_raster_pipe);
        glUniform1f(glGetUniformLocation(freeze_raster_pipe, "value"), 1.F);
        for (std::size_t i = 0; i < 2; ++i) {
            const auto &drawn = i == 0 ? chosen : tris.indices;
            glBindFramebuffer(GL_FRAMEBUFFER, fbo[i]);
            glClearColor(0.F, 0.F, 0.F, 0.F);
            glClear(GL_COLOR_BUFFER_BIT);
            if (drawn.empty())
                continue;
            glBufferData(
                GL_ELEMENT_ARRAY_BUFFER,
                static_cast<GLsizeiptr>(drawn.size() * sizeof(std::uint32_t)),
                drawn.data(), GL_STREAM_DRAW);
            glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(drawn.size()),
                           GL_UNSIGNED_INT, nullptr);
        }
        // The mesh VAO keeps its own index buffer for every other draw.
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
        glDeleteBuffers(1, &list);
        glBindFramebuffer(GL_FRAMEBUFFER, paint.freeze_fbo);
        glUseProgram(freeze_finish_pipe);
        glUniform1i(glGetUniformLocation(freeze_finish_pipe, "picked"), 0);
        glUniform1i(glGetUniformLocation(freeze_finish_pipe, "occupied"), 1);
        glUniform1i(glGetUniformLocation(freeze_finish_pipe, "invert"),
                    paint.freeze_invert ? 1 : 0);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, tex[0]);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, tex[1]);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glActiveTexture(GL_TEXTURE0);
        glBindVertexArray(static_cast<GLuint>(saved_vao));
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(saved_fbo));
        glUseProgram(static_cast<GLuint>(saved_program));
        glDepthMask(GL_TRUE);
        glEnable(GL_DEPTH_TEST);
        if (culling)
            glEnable(GL_CULL_FACE);
        glViewport(saved_viewport[0], saved_viewport[1], saved_viewport[2],
                   saved_viewport[3]);
    }
    for (std::size_t i = 0; i < 2; ++i) {
        if (tex[i] != 0)
            glDeleteTextures(1, &tex[i]);
        if (fbo[i] != 0)
            glDeleteFramebuffers(1, &fbo[i]);
    }
    if (!ready) {
        say("Freeze unavailable: no GPU memory to build its map");
        return false;
    }
    paint.freeze_dirty = false;
    paint.freeze_revision = geometry_revision;
    return true;
}

void Viewport::cycle_filter_preset(bool back) {
    auto *layer = paint.layer();
    if (layer == nullptr || !layer->filter)
        return;
    const auto presets = dcc::layer_filter_presets();
    std::size_t current = presets.size() - 1;
    for (std::size_t i = 0; i < presets.size(); ++i)
        if (presets[i].filter == *layer->filter)
            current = i;
    const auto &next =
        presets[(current + (back ? presets.size() - 1 : 1)) % presets.size()];
    const auto before = layer_procedural_state(*layer);
    layer->filter = next.filter;
    layer->name = std::string("Filter ") + next.name;
    paint.composite_dirty = true;
    paint_unsaved = true;
    record_layer_edit("Filter", before);
    say(layer->name);
}

namespace {
dcc::MaskEffect *anchor_effect(PaintLayer &layer) {
    if (!layer.mask_stack)
        return nullptr;
    auto &effects = layer.mask_stack->effects;
    const auto it = std::ranges::find(effects, dcc::MaskEffectKind::anchor,
                                      &dcc::MaskEffect::kind);
    return it == effects.end() ? nullptr : &*it;
}
std::size_t filter_param_count(const PaintLayer &layer) {
    return layer.filter ? dcc::layer_filter_params(layer.filter->kind).size()
                        : 0;
}
// A tri-planar fill's one parameter, after any filter's.
// How far an ID mask's colour pick reaches; past it regions start to merge.
constexpr float kMaxIdTolerance = 0.5F;
bool has_sharpness_param(const PaintLayer &layer) {
    return !layer.fill.empty() &&
           layer.fill_projection == dcc::FillProjection::triplanar;
}
} // namespace

std::vector<Viewport::LayerParam> Viewport::layer_params() {
    std::vector<LayerParam> rows;
    auto *layer = paint.layer();
    if (layer == nullptr)
        return rows;
    char buffer[48];
    if (layer->filter) {
        const auto &f = *layer->filter;
        for (const auto &p : dcc::layer_filter_params(f.kind)) {
            const float v = f.*p.field;
            if (p.field == &dcc::LayerFilter::radius)
                // A fraction of the texture is what is stored; texels are
                // what one sees.
                std::snprintf(
                    buffer, sizeof buffer, "%u px",
                    dcc::filter_radius_texels(
                        f, static_cast<std::uint32_t>(paint.resolution)));
            else if (p.field == &dcc::LayerFilter::hue)
                std::snprintf(buffer, sizeof buffer, "%+.0f deg",
                              static_cast<double>(v) * 360.0);
            else
                std::snprintf(buffer, sizeof buffer, "%.2f",
                              static_cast<double>(v));
            rows.push_back({p.name, buffer, (v - p.low) / (p.high - p.low)});
        }
    }
    if (has_sharpness_param(*layer)) {
        std::snprintf(buffer, sizeof buffer, "%.1f",
                      static_cast<double>(layer->fill_sharpness));
        rows.push_back(
            {"sharpness", buffer,
             (layer->fill_sharpness - dcc::kMinTriplanarSharpness) /
                 (dcc::kMaxTriplanarSharpness - dcc::kMinTriplanarSharpness)});
    }
    if (const auto *anchor = anchor_effect(*layer)) {
        rows.push_back({"anchor", anchor->anchor_channel < kChannelCount
                                      ? kChannelNames[anchor->anchor_channel]
                                      : "?"});
        std::snprintf(buffer, sizeof buffer, "%.0f%%",
                      static_cast<double>(anchor->opacity) * 100.0);
        rows.push_back({"strength", buffer, anchor->opacity});
    }
    if (const auto *effect = id_effect(*layer)) {
        const auto id = *dcc::id_mask_of(*effect);
        rows.push_back({"id map", id.source == dcc::IdMapSource::face_set
                                      ? "face sets"
                                      : "materials"});
        std::snprintf(buffer, sizeof buffer, "%.2f",
                      static_cast<double>(id.tolerance));
        rows.push_back({"tolerance", buffer, id.tolerance / kMaxIdTolerance});
    }
    return rows;
}

void Viewport::step_layer_param(bool next) {
    const auto rows = layer_params();
    if (rows.empty()) {
        say("No parameters: filter layers, anchored and ID masks have them");
        return;
    }
    paint_param = std::min(paint_param, rows.size() - 1);
    paint_param = (paint_param + (next ? 1 : rows.size() - 1)) % rows.size();
    say(rows[paint_param].name + "  (Ctrl+[/] change)");
}

void Viewport::nudge_layer_param(float steps) {
    auto *layer = paint.layer();
    const auto rows = layer_params();
    if (layer == nullptr || rows.empty()) {
        say("No parameters: filter layers, anchored and ID masks have them");
        return;
    }
    paint_param = std::min(paint_param, rows.size() - 1);
    const auto before = layer_procedural_state(*layer);
    const auto filters = filter_param_count(*layer);
    const bool sharpness = has_sharpness_param(*layer);
    // The ID mask's rows come last.
    const std::size_t id_rows = id_effect(*layer) != nullptr ? 2 : 0;
    if (id_rows != 0 && paint_param >= rows.size() - id_rows) {
        auto &effect = *id_effect(*layer);
        auto id = *dcc::id_mask_of(effect);
        if (paint_param == rows.size() - 2) {
            // The picks name the other map's colours, so they go.
            id.source = id.source == dcc::IdMapSource::face_set
                            ? dcc::IdMapSource::material
                            : dcc::IdMapSource::face_set;
            id.colors.clear();
        } else {
            id.tolerance =
                std::clamp(id.tolerance + steps * 0.02F, 0.F, kMaxIdTolerance);
        }
        auto made = dcc::make_id_mask_effect(id);
        made.op = effect.op;
        made.opacity = effect.opacity;
        made.enabled = effect.enabled;
        effect = std::move(made);
        layer->effect_dirty = true;
        refresh_layer_mask(*layer);
    } else if (sharpness && paint_param == filters) {
        layer->fill_sharpness = std::clamp(layer->fill_sharpness + steps,
                                           dcc::kMinTriplanarSharpness,
                                           dcc::kMaxTriplanarSharpness);
        // Rendered once this frame's presses are in.
        layer->fill_dirty = true;
    } else if (paint_param < filters) {
        layer->filter =
            dcc::nudge_layer_filter(*layer->filter, paint_param, steps);
        // Edited, it is no longer the preset it was named for.
        if (layer->name.starts_with("Filter "))
            layer->name = std::string("Filter ") +
                          dcc::layer_filter_kind_name(layer->filter->kind);
        paint.composite_dirty = true;
    } else {
        auto &anchor = *anchor_effect(*layer);
        if (paint_param == filters + (sharpness ? 1 : 0)) {
            anchor.anchor_channel =
                static_cast<std::uint32_t>(
                    (anchor.anchor_channel % kChannelCount) +
                    (steps > 0.F ? 1 : kChannelCount - 1)) %
                kChannelCount;
            if (const auto *from = paint.find_layer(anchor.anchor_layer))
                anchor.label =
                    from->name + " " + kChannelNames[anchor.anchor_channel];
        } else {
            anchor.opacity =
                std::clamp(anchor.opacity + steps * 0.05F, 0.F, 1.F);
        }
        layer->effect_dirty = true;
        refresh_layer_mask(*layer);
    }
    paint_unsaved = true;
    record_layer_edit("Parameter " + rows[paint_param].name, before, true);
    say(layer->name + ": " + rows[paint_param].name + " " +
        layer_params()[paint_param].value);
}

void Viewport::cycle_fill_material(bool back) {
    auto *layer = paint.layer();
    if (layer == nullptr || layer->fill.empty()) {
        say("Not a fill layer (Ctrl+F adds one)");
        return;
    }
    const auto library = material_library();
    if (library.empty())
        return;
    std::size_t current = library.size() - 1;
    for (std::size_t i = 0; i < library.size(); ++i) {
        std::ifstream file(library[i], std::ios::binary);
        std::ostringstream text;
        text << file.rdbuf();
        if (text.str() == layer->fill)
            current = i;
    }
    const std::size_t next =
        (current + (back ? library.size() - 1 : 1)) % library.size();
    std::ifstream file(library[next], std::ios::binary);
    std::ostringstream text;
    text << file.rdbuf();
    const auto before = layer_procedural_state(*layer);
    const auto previous = layer->fill;
    layer->fill = text.str();
    if (!render_fill_layer(*layer)) {
        layer->fill = previous;
        return;
    }
    layer->name = "Fill " + layer->fill_name;
    record_layer_edit("Fill material", before);
    say(layer->name);
}

void Viewport::scale_fill(bool up) {
    auto *layer = paint.layer();
    if (layer == nullptr || layer->fill.empty()) {
        say("Not a fill layer (Ctrl+F adds one)");
        return;
    }
    const auto before = layer_procedural_state(*layer);
    const float previous = layer->fill_scale;
    layer->fill_scale =
        std::clamp(up ? previous * 2.F : previous * 0.5F, 1.F, 64.F);
    if (layer->fill_scale == previous)
        return;
    if (!render_fill_layer(*layer)) {
        layer->fill_scale = previous;
        return;
    }
    record_layer_edit("Fill repeats", before);
    say(layer->name + "  x" +
        std::to_string(static_cast<int>(layer->fill_scale)) + " repeats");
}

void Viewport::toggle_fill_projection() {
    auto *layer = paint.layer();
    if (layer == nullptr || layer->fill.empty()) {
        say("Not a fill layer (Ctrl+F adds one)");
        return;
    }
    const auto before = layer_procedural_state(*layer);
    const auto previous = layer->fill_projection;
    layer->fill_projection = previous == dcc::FillProjection::uv
                                 ? dcc::FillProjection::triplanar
                                 : dcc::FillProjection::uv;
    if (!render_fill_layer(*layer)) {
        layer->fill_projection = previous;
        return;
    }
    record_layer_edit("Fill projection", before);
    say(layer->name + (layer->fill_projection == dcc::FillProjection::triplanar
                           ? ": tri-planar  (Ctrl+; sharpness)"
                           : ": UV mapped"));
}

bool Viewport::paint_bake_current() const {
    return paint.active() && !models_dirty &&
           paint.bake_object == paint.object &&
           paint.bake_revision == geometry_revision &&
           paint.bake_transform_revision == transform_revision &&
           paint.bake_resolution == paint.resolution &&
           paint.bake_source_used == paint.bake_source && !paint.bake.empty();
}

bool Viewport::ensure_paint_bake() {
    if (!paint.active())
        return false;
    if (paint.bake_source >= object_count() ||
        paint.bake_source == paint.object)
        paint.bake_source = -1;
    if (models_dirty)
        rebuild_models();
    if (paint_bake_current())
        return true;
    const bool from_high = paint.bake_source >= 0;
    // One object's own vertices, compacted -- scene indices address the whole
    // scene's vertex array -- in world space when two objects meet.
    struct Gathered {
        std::vector<dcc::Vec3> positions, normals;
        std::vector<std::array<float, 2>> uvs;
        std::vector<std::uint32_t> indices;
        // Per triangle: the draw's slot within the object, and face set.
        std::vector<std::uint32_t> material_ids, face_sets;
    };
    const auto gather = [&](int object, bool world) {
        Gathered g;
        const auto &node = scene.objects[static_cast<std::size_t>(object)];
        const auto last = std::min<std::size_t>(
            static_cast<std::size_t>(node.first_draw) + node.draw_count,
            scene.draws.size());
        const Mat4 identity{};
        const Mat4 &model =
            world && static_cast<std::size_t>(object) < object_model.size()
                ? object_model[static_cast<std::size_t>(object)]
                : identity;
        const auto normals = normal_matrix_of(model);
        std::unordered_map<std::uint32_t, std::uint32_t> remap;
        for (std::size_t di = node.first_draw; di < last; ++di) {
            const auto &draw = scene.draws[di];
            const auto first =
                std::min<std::size_t>(draw.first_index, scene.indices.size());
            const auto count = std::min<std::size_t>(
                draw.index_count, scene.indices.size() - first);
            for (std::size_t t = 0; t < count / 3; ++t) {
                g.material_ids.push_back(
                    static_cast<std::uint32_t>(di - node.first_draw));
                g.face_sets.push_back(
                    t < draw.face_sets.size() ? draw.face_sets[t] : 0U);
            }
            for (std::size_t i = first; i < first + count; ++i) {
                const auto source = scene.indices[i];
                if (source >= scene.vertices.size())
                    continue;
                const auto [it, fresh] = remap.try_emplace(
                    source, static_cast<std::uint32_t>(g.positions.size()));
                if (fresh) {
                    const auto &v = scene.vertices[source];
                    g.positions.push_back(mat4_point(model, v.position));
                    const auto n = v.normal;
                    g.normals.push_back(
                        normalize({normals[0] * n.x + normals[3] * n.y +
                                       normals[6] * n.z,
                                   normals[1] * n.x + normals[4] * n.y +
                                       normals[7] * n.z,
                                   normals[2] * n.x + normals[5] * n.y +
                                       normals[8] * n.z}));
                    g.uvs.push_back({v.u, v.v});
                }
                g.indices.push_back(it->second);
            }
        }
        g.indices.resize(g.indices.size() / 3 * 3);
        g.material_ids.resize(g.indices.size() / 3);
        g.face_sets.resize(g.indices.size() / 3);
        return g;
    };
    const Gathered low = gather(paint.object, from_high);
    if (low.indices.empty()) {
        say("Nothing to bake");
        return false;
    }
    Gathered high;
    if (from_high) {
        high = gather(paint.bake_source, true);
        if (high.indices.empty()) {
            say("The high-poly source has no geometry");
            return false;
        }
    }
    dcc::UvBakeOptions options;
    // Masks need a coarse bake; a normal map transferred from a high-poly
    // needs detail.
    options.size = static_cast<std::uint32_t>(
        std::min(paint.resolution, from_high ? 1024 : 512));
    // A band a smart mask can grip: at the core default an edge on a
    // one-unit object is a hairline.
    options.curvature_radius = 0.03F;
    const auto start = PaintClock::now();
    try {
        const dcc::BakeSurface high_surface{
            high.positions, high.normals,      {},
            high.indices,   high.material_ids, high.face_sets};
        paint.bake =
            dcc::bake_uv_maps({low.positions, low.normals, low.uvs,
                               low.indices, low.material_ids, low.face_sets},
                              from_high ? &high_surface : nullptr, options);
    } catch (const std::exception &error) {
        say(std::string("Bake failed: ") + error.what());
        return false;
    }
    ++paint.bake_generation;
    paint.bake_object = paint.object;
    paint.bake_revision = geometry_revision;
    paint.bake_transform_revision = transform_revision;
    paint.bake_resolution = paint.resolution;
    paint.bake_source_used = paint.bake_source;
    char buffer[256];
    std::snprintf(
        buffer, sizeof buffer, "Baked %s%s  %upx  %.0f ms%s",
        from_high ? "from " : "curvature, AO, thickness, normals, IDs",
        from_high ? scene.objects[static_cast<std::size_t>(paint.bake_source)]
                        .name.c_str()
                  : "",
        options.size, paint_ms_since(start),
        from_high ? "  (source hidden while painting)" : "");
    say(buffer);
    for (auto &layer : paint.layers)
        if (!layer.fill.empty())
            static_cast<void>(render_fill_layer(layer));
    if (from_high)
        write_baked_details();
    return true;
}

// The high-poly's surface on the low: its tangent-space normal and height,
// in one layer just above the base, which strokes and fills then sit on.
void Viewport::write_baked_details() {
    const auto normal = paint.bake.find("normal");
    const auto height = paint.bake.find("height");
    if (normal == paint.bake.end() || height == paint.bake.end())
        return;
    const auto active_id = paint.layer() ? paint.layer()->id : UINT32_MAX;
    auto found = std::ranges::find_if(
        paint.layers, [](const PaintLayer &l) { return l.baked_details; });
    if (found == paint.layers.end()) {
        if (!add_paint_layer("Baked details"))
            return;
        paint.layers.back().baked_details = true;
        // Just above the base.
        if (paint.layers.size() > 2)
            std::rotate(paint.layers.begin() + 1, paint.layers.end() - 1,
                        paint.layers.end());
        found = std::ranges::find_if(
            paint.layers, [](const PaintLayer &l) { return l.baked_details; });
        const auto active = std::ranges::find_if(
            paint.layers, [active_id](const PaintLayer &candidate) {
                return candidate.id == active_id;
            });
        if (active != paint.layers.end())
            paint.active_layer =
                static_cast<std::size_t>(active - paint.layers.begin());
    }
    auto &layer = *found;
    if (!ensure_layer_channels(layer, kAllChannels, paint.resolution)) {
        say("Baked details: no GPU memory left for the layer's channels");
        return;
    }
    glViewport(0, 0, paint.resolution, paint.resolution);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glUseProgram(seed_pipe);
    glUniform1i(glGetUniformLocation(seed_pipe, "source"), 0);
    glUniform1i(glGetUniformLocation(seed_pipe, "has_source"), 1);
    glUniform1i(glGetUniformLocation(seed_pipe, "opaque"), 1);
    glUniform1f(glGetUniformLocation(seed_pipe, "uv_scale"), 1.F);
    glActiveTexture(GL_TEXTURE0);
    glBindVertexArray(blur_vao);
    for (std::size_t c = 0; c < kChannelCount; ++c) {
        glBindFramebuffer(GL_FRAMEBUFFER, page_fbo(layer.fbo, layer.fbo_extra,
                                                   c / kPageChannels));
        const auto attachment =
            static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + c % kPageChannels);
        glDrawBuffers(1, &attachment);
        const dcc::GraphImage *image = c == kChNormal   ? &normal->second
                                       : c == kChHeight ? &height->second
                                                        : nullptr;
        layer.authored[c] = image != nullptr;
        if (image == nullptr) {
            glClearColor(0.F, 0.F, 0.F, 0.F);
            glClear(GL_COLOR_BUFFER_BIT);
            continue;
        }
        const auto bytes = dcc::graph_image_rgba16(*image);
        GLuint source{};
        glGenTextures(1, &source);
        glBindTexture(GL_TEXTURE_2D, source);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16,
                     static_cast<GLsizei>(image->width),
                     static_cast<GLsizei>(image->height), 0, GL_RGBA,
                     GL_UNSIGNED_SHORT, bytes.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glDeleteTextures(1, &source);
    }
    for (std::size_t page = 0; page < kPageCount; ++page) {
        glBindFramebuffer(GL_FRAMEBUFFER,
                          page_fbo(layer.fbo, layer.fbo_extra, page));
        page_draw_buffers(page);
    }
    glUniform1i(glGetUniformLocation(seed_pipe, "opaque"), 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glEnable(GL_DEPTH_TEST);
    // This derived layer owns stable textures. Refreshing it must not erase
    // strokes and layer edits on the rest of the stack.
    paint.composite_dirty = true;
    paint_unsaved = true;
}

// Ctrl+Alt+B: the next object in the scene as the high-poly source, then
// back to the painted object itself, baking each time.
void Viewport::cycle_bake_source() {
    if (!paint.active())
        return;
    const int count = object_count();
    int next = paint.bake_source;
    for (int step = 0; step < count + 1; ++step) {
        next = next + 1 >= count ? -1 : next + 1;
        if (next == -1)
            break;
        const auto &node = scene.objects[static_cast<std::size_t>(next)];
        if (next != paint.object && node.draw_count > 0)
            break;
    }
    paint.bake_source = next;
    if (next < 0)
        say("Bake source: the object itself");
    if (ensure_paint_bake())
        refresh_all_masks();
}

void Viewport::apply_image_levels() {
    const auto level = [this](dcc::BrushImage &image, ImageLevels &levels,
                              const void *&from) {
        if (image.empty()) {
            levels = {};
            return;
        }
        if (levels.gain != 1.F)
            dcc::scale_brush_image(image, levels.channel, 1.F / levels.gain);
        levels = {};
        if (paint_image_normalize) {
            levels.gain =
                dcc::brush_image_level_gain(image, paint_image_channel);
            levels.channel = paint_image_channel;
            dcc::scale_brush_image(image, levels.channel, levels.gain);
        }
        from = nullptr; // upload it again
    };
    level(paint_alpha_image, paint_alpha_levels, paint_alpha_from);
    level(paint_stencil_image, paint_stencil_levels, paint_stencil_from);
    sync_sculpt_image_masks();
}

void Viewport::sync_sculpt_image_masks() {
    const auto mask = [this](const dcc::BrushImage &image) {
        std::vector<std::uint8_t> bytes;
        if (image.empty())
            return bytes;
        bytes.reserve(static_cast<std::size_t>(image.width) * image.height);
        for (std::size_t i = 0; i < image.rgba.size(); i += 4) {
            const float value =
                paint_image_channel == dcc::BrushImageChannel::alpha
                    ? image.rgba[i + 3]
                    : image.rgba[i] * 0.2126F + image.rgba[i + 1] * 0.7152F +
                          image.rgba[i + 2] * 0.0722F;
            bytes.push_back(static_cast<std::uint8_t>(
                std::lround(std::clamp(value, 0.F, 1.F) * 255.F)));
        }
        return bytes;
    };
    if (!paint_alpha_image.empty()) {
        sculpt_brush.alpha.width = paint_alpha_image.width;
        sculpt_brush.alpha.height = paint_alpha_image.height;
        sculpt_brush.alpha.luma = mask(paint_alpha_image);
        surface_brush.alpha = sculpt_brush.alpha;
    }
    if (!paint_stencil_image.empty()) {
        sculpt_stencil.width = paint_stencil_image.width;
        sculpt_stencil.height = paint_stencil_image.height;
        sculpt_stencil.luma = mask(paint_stencil_image);
        bind_sculpt_stencil();
    }
}

void Viewport::load_brush_image_file(const std::filesystem::path &path,
                                     bool stencil) {
    auto image = dcc::load_brush_image(path);
    GLint maximum{};
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maximum);
    if (maximum > 0 && (image.width > static_cast<std::uint32_t>(maximum) ||
                        image.height > static_cast<std::uint32_t>(maximum)))
        throw std::runtime_error(
            "brush image exceeds this GPU's texture dimension limit");
    if (stencil) {
        paint_stencil_image = std::move(image);
        paint_stencil_levels = {};
        paint_stencil_path = path.string();
        paint_stencil_from = nullptr;
        sculpt_stencil.visible = true;
        int width{}, height{};
        drawable_size(width, height);
        paint_stencil_height =
            sculpt_stencil.scale * float(std::max(width, 1)) /
            float(std::max(height, 1)) * float(paint_stencil_image.height) /
            float(paint_stencil_image.width);
    } else {
        paint_alpha_image = std::move(image);
        paint_alpha_levels = {};
        paint_alpha_path = path.string();
        paint_alpha_from = nullptr;
    }
    paint_profile_stencil = stencil;
    paint_image_enabled = true;
    apply_image_levels();
    say(std::string(stencil ? "Stencil: " : "Alpha: ") +
        path.filename().string());
}

void Viewport::sync_paint_brush_images() {
    const auto upload = [](GLuint &texture, const void *&from,
                           const dcc::BrushImage &image) {
        if (image.empty()) {
            from = nullptr;
            return;
        }
        if (from == image.rgba.data() && texture != 0)
            return;
        if (texture == 0)
            glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F,
                     static_cast<GLsizei>(image.width),
                     static_cast<GLsizei>(image.height), 0, GL_RGBA, GL_FLOAT,
                     image.rgba.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        from = image.rgba.data();
    };
    upload(paint_alpha_tex, paint_alpha_from, paint_alpha_image);
    upload(paint_stencil_tex, paint_stencil_from, paint_stencil_image);
}

void Viewport::sync_brush_thumbs() {
    const auto upload = [](GLuint &texture, ThumbSource &from,
                           const std::vector<std::uint8_t> &luma,
                           std::uint32_t width, std::uint32_t height) {
        const ThumbSource now{luma.data(), luma.size(), width, height};
        const bool empty = width == 0 || height == 0 ||
                           luma.size() < std::size_t{width} * height;
        if (empty) {
            from = {};
            return;
        }
        if (texture != 0 && from.data == now.data && from.size == now.size &&
            from.width == now.width && from.height == now.height)
            return;
        if (texture == 0)
            glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, static_cast<GLsizei>(width),
                     static_cast<GLsizei>(height), 0, GL_RED, GL_UNSIGNED_BYTE,
                     luma.data());
        glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                        GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        from = now;
        from.peak = *std::max_element(luma.begin(), luma.end());
    };
    const auto &alpha = sculpt_brush.alpha;
    upload(brush_thumb_tex[0], brush_thumb_from[0], alpha.luma, alpha.width,
           alpha.height);
    upload(brush_thumb_tex[1], brush_thumb_from[1], sculpt_stencil.luma,
           sculpt_stencil.width, sculpt_stencil.height);
}

void Viewport::draw_stencil_overlay(
    float width, float height, const std::function<void(GLuint)> &set_camera,
    const std::vector<Mat4> &render_models,
    const std::vector<dcc::PreviewDraw> &render_draws) {
    const bool regular =
        paint.painting() && paint_profile_stencil && paint.object >= 0 &&
        static_cast<std::size_t>(paint.object) < render_models.size();
    const bool voxel = sculpt_on && !surface_mode &&
                       (sculpt_index_count > 0) && !sculpt_gpu.empty();
    const bool surface_shown =
        sculpt_on && surface_mode && !surface_gpu.empty();
    if (!(regular || voxel || surface_shown) || !sculpt_stencil.visible ||
        sculpt_stencil.empty() || paint_image_preview_opacity <= 0.F ||
        stencil_overlay_pipe == 0)
        return;
    sync_brush_thumbs();
    if (brush_thumb_tex[1] == 0 || brush_thumb_from[1].data == nullptr)
        return;
    const GLuint pipe = stencil_overlay_pipe;
    glUseProgram(pipe);
    set_camera(pipe);
    glUniform1i(glGetUniformLocation(pipe, "stencil_mask"), 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, brush_thumb_tex[1]);
    glUniform2f(glGetUniformLocation(pipe, "region_size"), width, height);
    glUniform4f(glGetUniformLocation(pipe, "stencil_frame"),
                sculpt_stencil.center_x, sculpt_stencil.center_y,
                std::cos(sculpt_stencil.rotation),
                std::sin(sculpt_stencil.rotation));
    const float scale =
        sculpt_stencil.scale > 1e-6F ? sculpt_stencil.scale : 0.5F;
    if (regular) {
        glUniform2f(glGetUniformLocation(pipe, "stencil_size"), scale,
                    paint_stencil_height > 0.F ? paint_stencil_height : scale);
        glUniform1i(glGetUniformLocation(pipe, "voxel_mapping"), 0);
    } else {
        const float aspect =
            sculpt_stencil.height > 0
                ? static_cast<float>(sculpt_stencil.width) /
                      static_cast<float>(sculpt_stencil.height)
                : 1.F;
        glUniform2f(glGetUniformLocation(pipe, "stencil_size"), scale,
                    scale / aspect);
        glUniform1i(glGetUniformLocation(pipe, "voxel_mapping"), 1);
    }
    // In use, the accent; loaded but switched off (Use image), grey.
    const bool in_use = regular ? paint_image_enabled : true;
    const Rgb tint = in_use ? kAccent : Rgb{0.62F, 0.62F, 0.62F};
    glUniform3f(glGetUniformLocation(pipe, "tint"), tint.r, tint.g, tint.b);
    glUniform1f(glGetUniformLocation(pipe, "gain"), brush_thumb_gain(1));
    glUniform1f(glGetUniformLocation(pipe, "opacity"),
                std::clamp(paint_image_preview_opacity, 0.F, 1.F));
    const GLint model_loc = glGetUniformLocation(pipe, "model");
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(-1.F, -1.F);
    if (regular) {
        glUniformMatrix4fv(
            model_loc, 1, GL_FALSE,
            render_models[static_cast<std::size_t>(paint.object)].m.data());
        const auto &node =
            scene.objects[static_cast<std::size_t>(paint.object)];
        const auto last = std::min<std::size_t>(
            static_cast<std::size_t>(node.first_draw) + node.draw_count,
            render_draws.size());
        glBindVertexArray(vao);
        for (std::size_t di = node.first_draw; di < last; ++di)
            glDrawElements(
                GL_TRIANGLES,
                static_cast<GLsizei>(render_draws[di].index_count),
                GL_UNSIGNED_INT,
                reinterpret_cast<const void *>(
                    static_cast<std::uintptr_t>(render_draws[di].first_index) *
                    sizeof(std::uint32_t)));
    } else {
        const dcc::SymmetryFrame grid =
            !surface_mode && sculpt ? sculpt->frame() : dcc::SymmetryFrame{};
        const Mat4 sculpt_model = frame_matrix(grid);
        glUniformMatrix4fv(model_loc, 1, GL_FALSE, sculpt_model.m.data());
        if (surface_mode)
            for (const auto &[id, chunk] : surface_gpu) {
                static_cast<void>(id);
                glBindVertexArray(chunk.vao);
                glDrawElements(GL_TRIANGLES, chunk.count, GL_UNSIGNED_INT,
                               nullptr);
            }
        else
            for (const auto &[key, chunk] : sculpt_gpu) {
                static_cast<void>(key);
                glBindVertexArray(chunk.vao);
                glDrawElements(GL_TRIANGLES, chunk.count, GL_UNSIGNED_INT,
                               nullptr);
            }
        glBindVertexArray(vao);
    }
    glDisable(GL_POLYGON_OFFSET_FILL);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);
}

bool Viewport::ensure_screen_uv(int fb_w, int fb_h) {
    if (paint_uv_fbo != 0 && paint_uv_w == fb_w && paint_uv_h == fb_h)
        return true;
    if (paint_uv_tex != 0)
        glDeleteTextures(1, &paint_uv_tex);
    if (paint_uv_rbo != 0)
        glDeleteRenderbuffers(1, &paint_uv_rbo);
    if (paint_uv_fbo != 0)
        glDeleteFramebuffers(1, &paint_uv_fbo);
    glGenTextures(1, &paint_uv_tex);
    glBindTexture(GL_TEXTURE_2D, paint_uv_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, fb_w, fb_h, 0, GL_RGBA,
                 GL_FLOAT, nullptr);
    // A UV is a coordinate, not a colour: never blend two of them.
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenRenderbuffers(1, &paint_uv_rbo);
    glBindRenderbuffer(GL_RENDERBUFFER, paint_uv_rbo);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, fb_w, fb_h);
    glGenFramebuffers(1, &paint_uv_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, paint_uv_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           paint_uv_tex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                              GL_RENDERBUFFER, paint_uv_rbo);
    const bool complete =
        glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    paint_uv_w = complete ? fb_w : 0;
    paint_uv_h = complete ? fb_h : 0;
    uv_ready = false;
    return complete;
}

// The fill bucket: the UV island under the click (the whole object with
// Shift) takes the brush's armed channel values, as one undo step.
void Viewport::run_bucket_fill(int fb_w, int fb_h) {
    auto *layer = paint.layer();
    if (layer == nullptr || paint.mask_target)
        return;
    const auto px = static_cast<GLint>(
        std::clamp(bucket_x, 0.F, static_cast<float>(fb_w - 1)));
    const auto py = static_cast<GLint>(
        std::clamp(bucket_y, 0.F, static_cast<float>(fb_h - 1)));
    std::array<float, 4> hit{};
    glBindFramebuffer(GL_READ_FRAMEBUFFER, paint_uv_fbo);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glReadPixels(px, py, 1, 1, GL_RGBA, GL_FLOAT, hit.data());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    if (hit[2] < 0.5F) {
        say("Fill: click on the object");
        return;
    }
    const auto &node = scene.objects[static_cast<std::size_t>(paint.object)];
    const auto last = std::min<std::size_t>(
        static_cast<std::size_t>(node.first_draw) + node.draw_count,
        scene.draws.size());
    std::vector<std::uint32_t> indices;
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
    indices.resize(indices.size() / 3 * 3);
    std::vector<dcc::SeamVertex> corners;
    corners.reserve(scene.vertices.size());
    for (const auto &v : scene.vertices)
        corners.push_back({v.position, v.u, v.v});
    std::vector<std::uint32_t> chosen;
    if (bucket_whole) {
        chosen = indices;
    } else {
        const auto layout = dcc::build_uv_island_layout(corners, indices);
        const auto island = dcc::uv_island_at(
            corners, indices, layout.triangle_islands, hit[0], hit[1]);
        if (island == UINT32_MAX) {
            say("Fill: no UV island there");
            return;
        }
        for (std::size_t t = 0; t < layout.triangle_islands.size(); ++t)
            if (layout.triangle_islands[t] == island)
                chosen.insert(
                    chosen.end(),
                    indices.begin() + static_cast<std::ptrdiff_t>(t * 3),
                    indices.begin() + static_cast<std::ptrdiff_t>(t * 3 + 3));
    }
    if (chosen.empty())
        return;
    // The island's texels, for the undo snapshot.
    float u0 = 1.F, v0 = 1.F, u1 = 0.F, v1 = 0.F;
    for (const auto i : chosen) {
        u0 = std::min(u0, corners[i].u);
        v0 = std::min(v0, corners[i].v);
        u1 = std::max(u1, corners[i].u);
        v1 = std::max(v1, corners[i].v);
    }
    const auto res = static_cast<std::uint32_t>(paint.resolution);
    const auto texel = [&](float t) {
        return static_cast<std::uint32_t>(std::clamp(
            t * static_cast<float>(res), 0.F, static_cast<float>(res)));
    };
    const std::uint32_t x0 = texel(u0) > 2 ? texel(u0) - 2 : 0;
    const std::uint32_t y0 = texel(v0) > 2 ? texel(v0) - 2 : 0;
    const std::uint32_t x1 = std::min(res, texel(u1) + 3);
    const std::uint32_t y1 = std::min(res, texel(v1) + 3);
    std::array<float, kChannelCount * 4> values{};
    std::vector<std::uint32_t> channel_ids;
    for (std::size_t c = 0; c < kChannelCount; ++c) {
        if (!channel_armed[c])
            continue;
        const auto value = channel_paint_value(c);
        values[c * 4] = value.r;
        values[c * 4 + 1] = value.g;
        values[c * 4 + 2] = value.b;
        values[c * 4 + 3] = 1.F;
        layer->authored[c] = true;
        channel_ids.push_back(
            static_cast<std::uint32_t>(layer->id * kLayerSlots + c));
    }
    if (channel_ids.empty())
        return;
    {
        std::uint32_t armed_bits = 0;
        for (std::size_t c = 0; c < kChannelCount; ++c)
            if (channel_armed[c])
                armed_bits |= 1U << c;
        if (!ensure_layer_channels(*layer, armed_bits, paint.resolution)) {
            say("Fill failed: no GPU memory left for this layer's channels");
            return;
        }
    }
    const bool frozen = ensure_paint_freeze();
    paint_history.begin_stroke("Fill");
    const std::vector<dcc::ImageRegion> rects{{x0, y0, x1 - x0, y1 - y0}};
    static_cast<void>(paint_history.touch_channel_rects(
        paint_tiles, channel_ids, rects, {res, res}));
    GLuint island_ebo{};
    glGenBuffers(1, &island_ebo);
    glBindVertexArray(vao);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, island_ebo);
    glBufferData(
        GL_ELEMENT_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(chosen.size() * sizeof(std::uint32_t)),
        chosen.data(), GL_STREAM_DRAW);
    glViewport(0, 0, paint.resolution, paint.resolution);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(paint_fill_pipe);
    glUniform1i(glGetUniformLocation(paint_fill_pipe, "use_freeze"),
                frozen ? 1 : 0);
    glUniform1i(glGetUniformLocation(paint_fill_pipe, "freeze_map"), 0);
    if (frozen) {
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, paint.freeze_tex);
    }
    for (std::size_t page = 0; page < kPageCount; ++page) {
        // A page with nothing armed is left alone.
        bool armed = false;
        for (std::size_t i = 0; i < page_size(page); ++i)
            armed = armed || channel_armed[page_first(page) + i];
        if (!armed)
            continue;
        glBindFramebuffer(GL_FRAMEBUFFER,
                          page_fbo(layer->fbo, layer->fbo_extra, page));
        layer_draw_buffers(*layer, page);
        glUniform4fv(glGetUniformLocation(paint_fill_pipe, "brush_values"),
                     static_cast<GLsizei>(page_size(page)),
                     values.data() + page_first(page) * 4);
        glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(chosen.size()),
                       GL_UNSIGNED_INT, nullptr);
    }
    // The mesh VAO keeps its own index buffer for every other draw.
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
    glDeleteBuffers(1, &island_ebo);
    glDisable(GL_BLEND);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glEnable(GL_DEPTH_TEST);
    static_cast<void>(paint_history.commit_stroke(paint_tiles));
    paint.composite_dirty = true;
    paint_unsaved = true;
    say(bucket_whole ? "Filled the object" : "Filled the UV island");
}

bool Viewport::ensure_mask_stack(PaintLayer &layer) {
    if (layer.has_mask())
        return true;
    if (layer.folder) {
        say("Folders take no mask; mask the layers inside");
        return false;
    }
    if (layer.mask != 0) {
        // Dormant textures from an undone mask: nothing can bring their
        // touch-ups back now (this new mask drops the redo branch), so the
        // new mask starts as clean as a freshly made one.
        glBindFramebuffer(GL_FRAMEBUFFER, layer.fbo);
        const auto attachment =
            static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + kMaskAttachment);
        glDrawBuffers(1, &attachment);
        glClearColor(0.F, 0.F, 0.F, 0.F);
        glClear(GL_COLOR_BUFFER_BIT);
        layer_draw_buffers(layer, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    } else if (!make_layer_mask(layer, paint.resolution)) {
        say("Mask target unavailable on this driver");
        return false;
    }
    dcc::MaskStack stack;
    dcc::MaskEffect touch_ups;
    touch_ups.label = "paint";
    stack.effects.push_back(touch_ups);
    layer.mask_stack = std::move(stack);
    layer.effect_dirty = true;
    paint_unsaved = true;
    return true;
}

namespace {
// The user's own smart materials, beside the UI settings: under
// %LOCALAPPDATA%\Formwright or ~/.config/formwright.
std::filesystem::path user_smart_material_dir() {
#if defined(_WIN32)
    const char *base = SDL_getenv("LOCALAPPDATA");
    return base == nullptr ? std::filesystem::path{}
                           : std::filesystem::path(base) / "Formwright" /
                                 "smart_materials";
#else
    const char *home = SDL_getenv("HOME");
    return home == nullptr ? std::filesystem::path{}
                           : std::filesystem::path(home) / ".config" /
                                 "formwright" / "smart_materials";
#endif
}

// A gray or colour graph image as an RGBA32F texture, for the CPU fallback.
GLuint upload_graph_image(const dcc::GraphImage &image) {
    std::vector<float> rgba(image.texels() * 4);
    for (std::size_t t = 0; t < image.texels(); ++t) {
        const auto c = image.rgba(static_cast<std::int64_t>(t % image.width),
                                  static_cast<std::int64_t>(t / image.width));
        std::copy(c.begin(), c.end(),
                  rgba.begin() + static_cast<std::ptrdiff_t>(t * 4));
    }
    GLuint texture{};
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(
        GL_TEXTURE_2D, 0, GL_RGBA32F, static_cast<GLsizei>(image.width),
        static_cast<GLsizei>(image.height), 0, GL_RGBA, GL_FLOAT, rgba.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    return texture;
}
} // namespace

void Viewport::refresh_layer_mask(PaintLayer &layer) {
    if (!layer.mask_stack || layer.mask == 0)
        return;
    const auto &stack = *layer.mask_stack;
    const bool baked = dcc::mask_stack_uses_bake(stack) && ensure_paint_bake();
    const auto &inputs = baked ? paint.bake : dcc::GraphInputs{};
    const std::uint64_t bake_stamp = baked ? paint.bake_generation : 0;
    if (layer.effect_dirty || layer.effect_bake != bake_stamp ||
        layer.effect_cache.size() != stack.effects.size()) {
        for (auto &id : layer.effect_cache)
            if (id != 0)
                glDeleteTextures(1, &id);
        layer.effect_cache.assign(stack.effects.size(), 0);
        const auto size = static_cast<std::uint32_t>(paint.resolution);
        for (std::size_t i = 0; i < stack.effects.size(); ++i) {
            const auto &effect = stack.effects[i];
            if (effect.kind == dcc::MaskEffectKind::anchor) {
                layer.effect_cache[i] = render_anchor(layer, effect);
                continue;
            }
            if (effect.kind != dcc::MaskEffectKind::generator ||
                !effect.generator)
                continue;
            try {
                if (!material_gpu)
                    material_gpu = std::make_unique<dcc::GpuMaterialGraph>();
                auto images =
                    material_gpu->render(*effect.generator, size, inputs);
                // Keep the mask output; hand the rest back to the pool.
                layer.effect_cache[i] = images.at("mask").texture;
                images.erase("mask");
                material_gpu->release(images);
            } catch (const std::exception &unavailable) {
                std::cout << "GPU material graph unavailable, using the CPU: "
                          << unavailable.what() << '\n'
                          << std::flush;
                material_gpu.reset();
                try {
                    layer.effect_cache[i] = upload_graph_image(
                        dcc::render_material_graph(
                            *effect.generator, std::min(size, 1024U), inputs)
                            .at("mask"));
                } catch (const std::exception &error) {
                    say(std::string("Generator failed: ") + error.what());
                }
            }
        }
        layer.effect_bake = bake_stamp;
        layer.effect_dirty = false;
        layer.anchor_dirty = false;
    } else if (layer.anchor_dirty) {
        // Only what the anchors read moved: the generators stand.
        for (std::size_t i = 0; i < stack.effects.size(); ++i) {
            if (stack.effects[i].kind != dcc::MaskEffectKind::anchor)
                continue;
            if (layer.effect_cache[i] != 0)
                glDeleteTextures(1, &layer.effect_cache[i]);
            layer.effect_cache[i] = render_anchor(layer, stack.effects[i]);
        }
        layer.anchor_dirty = false;
    }
    // Flatten: the enabled effects, in order, up to the pass's limit.
    std::vector<std::size_t> steps;
    for (std::size_t i = 0; i < stack.effects.size(); ++i)
        if (stack.effects[i].enabled && steps.size() < kMaskEffectLimit)
            steps.push_back(i);
    GLuint fbo{};
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           layer.mask, 0);
    const GLenum attachment = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &attachment);
    glViewport(0, 0, paint.resolution, paint.resolution);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glUseProgram(mask_combine_pipe);
    const auto p = mask_combine_pipe;
    std::array<GLint, kMaskEffectLimit> units{}, kinds{}, ops{}, inverts{};
    std::array<float, kMaskEffectLimit> opacities{}, values{}, lows{}, highs{};
    for (std::size_t k = 0; k < kMaskEffectLimit; ++k) {
        units[k] = static_cast<GLint>(k);
        GLuint texture = layer.mask_paint;
        if (k < steps.size()) {
            const auto &e = stack.effects[steps[k]];
            kinds[k] = static_cast<GLint>(e.kind);
            ops[k] = static_cast<GLint>(e.op);
            inverts[k] = e.invert ? 1 : 0;
            opacities[k] = e.opacity;
            values[k] = e.value;
            lows[k] = e.low;
            highs[k] = e.high;
            if (e.kind == dcc::MaskEffectKind::generator ||
                e.kind == dcc::MaskEffectKind::anchor) {
                // An anchor's gray reads exactly as a generator's does.
                kinds[k] = static_cast<GLint>(dcc::MaskEffectKind::generator);
                texture = layer.effect_cache[steps[k]];
                if (texture == 0) {
                    // A generator that could not render reads as black.
                    kinds[k] = static_cast<GLint>(dcc::MaskEffectKind::fill);
                    values[k] = 0.F;
                    texture = layer.mask_paint;
                }
            }
        }
        glActiveTexture(texture_unit(static_cast<GLint>(k)));
        glBindTexture(GL_TEXTURE_2D, texture);
    }
    const auto n = static_cast<GLsizei>(kMaskEffectLimit);
    glUniform1iv(glGetUniformLocation(p, "effect_tex"), n, units.data());
    glUniform1i(glGetUniformLocation(p, "count"),
                static_cast<GLint>(steps.size()));
    glUniform1f(glGetUniformLocation(p, "start"), stack.start);
    glUniform1iv(glGetUniformLocation(p, "kind"), n, kinds.data());
    glUniform1iv(glGetUniformLocation(p, "op"), n, ops.data());
    glUniform1iv(glGetUniformLocation(p, "invert"), n, inverts.data());
    glUniform1fv(glGetUniformLocation(p, "opacity"), n, opacities.data());
    glUniform1fv(glGetUniformLocation(p, "value"), n, values.data());
    glUniform1fv(glGetUniformLocation(p, "low"), n, lows.data());
    glUniform1fv(glGetUniformLocation(p, "high"), n, highs.data());
    glBindVertexArray(blur_vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glActiveTexture(GL_TEXTURE0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    glEnable(GL_DEPTH_TEST);
    paint.composite_dirty = true;
}

void Viewport::refresh_all_masks() {
    for (auto &layer : paint.layers)
        if (layer.mask_stack)
            refresh_layer_mask(layer);
}

void Viewport::rerun_smart_layers() {
    const bool smart =
        std::ranges::any_of(paint.layers, [](const PaintLayer &layer) {
            return layer.baked_details || !layer.fill.empty() ||
                   (layer.mask_stack &&
                    dcc::mask_stack_uses_bake(*layer.mask_stack));
        });
    if (!smart)
        return;
    // ensure_paint_bake re-renders the fills itself.
    if (!ensure_paint_bake())
        return;
    for (auto &layer : paint.layers)
        if (layer.mask_stack && dcc::mask_stack_uses_bake(*layer.mask_stack))
            refresh_layer_mask(layer);
    say("Mesh changed: fills and mask generators re-ran");
}

namespace {
// A generator from the library; an ID mask is a generator too, but holds
// the user's picks and is not replaced by stepping the library.
bool is_library_generator(const dcc::MaskEffect &e) {
    return e.kind == dcc::MaskEffectKind::generator &&
           !dcc::id_mask_of(e).has_value();
}
} // namespace

// Ctrl+G: the active layer's mask generator, stepping through the library.
// A mask with none gets one under its paint, and starts black, so the layer
// shows exactly where the generator says.
void Viewport::apply_mask_generator(bool back) {
    auto *layer = paint.layer();
    if (layer == nullptr)
        return;
    const auto before = layer_procedural_state(*layer);
    if (!ensure_mask_stack(*layer))
        return;
    const auto library = dcc::mask_generator_library();
    auto &effects = layer->mask_stack->effects;
    const auto it = std::ranges::find_if(effects, is_library_generator);
    if (it == effects.end()) {
        effects.insert(effects.begin(),
                       dcc::make_generator_effect(
                           library[paint.generator % library.size()]));
        layer->mask_stack->start = 0.F;
    } else {
        paint.generator = (paint.generator + (back ? library.size() - 1 : 1)) %
                          library.size();
        const auto op = it->op;
        const auto opacity = it->opacity;
        *it = dcc::make_generator_effect(library[paint.generator]);
        it->op = op;
        it->opacity = opacity;
    }
    layer->effect_dirty = true;
    layer->mask_enabled = true;
    refresh_layer_mask(*layer);
    record_layer_edit("Mask generator", before);
    paint_unsaved = true;
    say(layer->name + ": mask generator " +
        library[paint.generator % library.size()].name +
        "  (Ctrl+G next, Ctrl+Alt+G how it combines)");
}

// Ctrl+Alt+G: how the generator combines with the start value.
void Viewport::cycle_mask_generator_op() {
    auto *layer = paint.layer();
    if (layer == nullptr || !layer->mask_stack)
        return;
    auto &effects = layer->mask_stack->effects;
    const auto it = std::ranges::find_if(effects, is_library_generator);
    if (it == effects.end()) {
        say("No generator on this mask (Ctrl+G adds one)");
        return;
    }
    const auto before = layer_procedural_state(*layer);
    it->op = static_cast<dcc::MaskOp>((static_cast<int>(it->op) + 1) %
                                      static_cast<int>(dcc::MaskOp::count));
    // Subtracting from nothing shows nothing, so the start follows the op.
    layer->mask_stack->start = it->op == dcc::MaskOp::subtract ||
                                       it->op == dcc::MaskOp::multiply ||
                                       it->op == dcc::MaskOp::min
                                   ? 1.F
                                   : 0.F;
    refresh_layer_mask(*layer);
    record_layer_edit("Mask combine", before);
    paint_unsaved = true;
    say(layer->name + ": " + it->label + " " + dcc::mask_op_name(it->op));
}

// Ctrl+M: add a mask and paint it black, then white, then back to the
// layer's own channels. Strokes land on the stack's paint effect, above its
// generators, as touch-ups.
void Viewport::cycle_mask_target() {
    auto *layer = paint.layer();
    if (layer == nullptr)
        return;
    if (!layer->has_mask()) {
        const auto before = layer_procedural_state(*layer);
        if (!ensure_mask_stack(*layer))
            return;
        refresh_layer_mask(*layer);
        record_layer_edit("Add mask", before);
        paint.mask_target = true;
        paint.mask_white = false;
        say(layer->name + ": mask added; painting it black (hide)");
        return;
    }
    if (!paint.mask_target) {
        paint.mask_target = true;
        paint.mask_white = false;
        say("Painting mask black (hide)");
    } else if (!paint.mask_white) {
        paint.mask_white = true;
        say("Painting mask white (reveal)");
    } else {
        paint.mask_target = false;
        say("Painting the layer");
    }
}

std::vector<std::filesystem::path> Viewport::smart_material_library() const {
    std::vector<std::filesystem::path> found;
    std::error_code error;
    const auto bundled =
        executable_directory() / "resources" / "smart_materials";
    const auto builtin = std::filesystem::is_directory(bundled, error)
                             ? bundled
                             : std::filesystem::path(FORMWRIGHT_RESOURCE_DIR) /
                                   "smart_materials";
    for (const auto &root : {builtin, user_smart_material_dir()}) {
        if (!std::filesystem::is_directory(root, error))
            continue;
        std::vector<std::filesystem::path> here;
        for (const auto &entry :
             std::filesystem::directory_iterator(root, error))
            if (entry.path().extension() == ".json")
                here.push_back(entry.path());
        std::ranges::sort(here);
        found.insert(found.end(), here.begin(), here.end());
    }
    return found;
}

bool Viewport::apply_smart_material(const std::filesystem::path &path) {
    if (!paint.active())
        return false;
    dcc::SmartMaterial material;
    try {
        std::ifstream file(path, std::ios::binary);
        std::ostringstream text;
        text << file.rdbuf();
        material = dcc::smart_material_from_json(text.str());
    } catch (const std::exception &error) {
        say(std::string("Smart material: ") + error.what());
        return false;
    }
    const auto start = PaintClock::now();
    const auto before = current_layer_order(paint);
    // The ids the material's layers get here, by their position in it: what
    // its anchors are rewritten to.
    std::vector<std::uint32_t> added;
    for (const auto &smart : material.layers) {
        if (!add_paint_layer(smart.name)) {
            // What did go on is still one step to take back.
            static_cast<void>(record_layer_order("Smart material", before));
            return false;
        }
        auto &layer = paint.layers.back();
        added.push_back(layer.id);
        layer.blend = smart.blend;
        layer.opacity = smart.opacity;
        if (smart.fill) {
            layer.fill = dcc::material_graph_to_json(*smart.fill);
            layer.fill_scale = smart.fill_scale;
            layer.fill_projection = smart.fill_projection;
            layer.fill_sharpness = smart.fill_sharpness;
            static_cast<void>(render_fill_layer(layer));
            layer.name = smart.name;
        }
        if (smart.filter) {
            layer.filter = smart.filter;
            for (std::size_t c = 0; c < kChannelCount; ++c)
                layer.authored[c] = smart.filter_channels[c];
        }
        if (smart.mask && ensure_mask_stack(layer)) {
            layer.mask_stack = *smart.mask;
            // The reader checked every anchor names an earlier layer.
            for (auto &e : layer.mask_stack->effects)
                if (e.kind == dcc::MaskEffectKind::anchor)
                    e.anchor_layer = added.at(e.anchor_layer);
            layer.effect_dirty = true;
            refresh_layer_mask(layer);
        }
    }
    paint.composite_dirty = true;
    // Every layer it added is new, fill, mask and all, so the stack's order
    // is the whole of what undo has to take back.
    static_cast<void>(record_layer_order("Smart material", before));
    char buffer[64];
    std::snprintf(buffer, sizeof buffer, "  %zu layers, %.0f ms",
                  material.layers.size(), paint_ms_since(start));
    say("Applied " + material.name + buffer);
    return true;
}

void Viewport::save_smart_material() {
    if (!paint.active())
        return;
    dcc::SmartMaterial material;
    material.name =
        scene.objects[static_cast<std::size_t>(paint.object)].name + " stack";
    // Which layers go in, and at what position: an anchor is saved as the
    // position of its source among them, and dropped if its source (plain
    // paint, say) stays behind.
    std::map<std::uint32_t, std::uint32_t> position;
    for (const auto &layer : paint.layers)
        if (!layer.fill.empty() || layer.mask_stack || layer.filter)
            position.emplace(layer.id,
                             static_cast<std::uint32_t>(position.size()));
    std::size_t dropped = 0;
    for (const auto &layer : paint.layers) {
        if (!position.contains(layer.id))
            continue;
        dcc::SmartLayer smart;
        smart.name = layer.name;
        smart.blend = layer.blend;
        smart.opacity = layer.opacity;
        if (!layer.fill.empty()) {
            smart.fill = dcc::material_graph_from_json(layer.fill);
            smart.fill_scale = layer.fill_scale;
            smart.fill_projection = layer.fill_projection;
            smart.fill_sharpness = layer.fill_sharpness;
        }
        if (layer.filter) {
            smart.filter = layer.filter;
            for (std::size_t c = 0; c < kChannelCount; ++c)
                smart.filter_channels[c] = layer.authored[c];
        }
        smart.mask = layer.mask_stack;
        if (smart.mask) {
            const auto self = position.at(layer.id);
            dropped += static_cast<std::size_t>(
                std::erase_if(smart.mask->effects, [&](dcc::MaskEffect &e) {
                    if (e.kind != dcc::MaskEffectKind::anchor)
                        return false;
                    const auto it = position.find(e.anchor_layer);
                    if (it == position.end() || it->second >= self)
                        return true;
                    e.anchor_layer = it->second;
                    return false;
                }));
        }
        material.layers.push_back(std::move(smart));
    }
    if (material.layers.empty()) {
        say("Nothing procedural to save: add a fill (Ctrl+F) or a mask");
        return;
    }
    if (dropped > 0)
        say(std::to_string(dropped) +
            " anchor(s) left out: they read layers the material does not "
            "include");
    const auto dir = user_smart_material_dir();
    std::error_code error;
    std::filesystem::create_directories(dir, error);
    std::string stem;
    for (const char c : material.name)
        stem += std::isalnum(static_cast<unsigned char>(c)) != 0
                    ? static_cast<char>(
                          std::tolower(static_cast<unsigned char>(c)))
                    : '_';
    const auto path = dir / (stem + ".json");
    std::ofstream file(path, std::ios::binary);
    file << dcc::smart_material_to_json(material);
    if (!file) {
        say("Could not write " + path.string());
        return;
    }
    say("Saved smart material " + path.string());
}

void Viewport::toggle_mask_enabled() {
    auto *layer = paint.layer();
    if (layer == nullptr || !layer->has_mask()) {
        say("No mask on this layer (Ctrl+M adds one)");
        return;
    }
    layer->mask_enabled = !layer->mask_enabled;
    paint.composite_dirty = true;
    paint_unsaved = true;
    say(layer->name +
        (layer->mask_enabled ? ": mask on" : ": mask off (bypassed)"));
}

void Viewport::cycle_layer_blend(bool back) {
    auto *layer = paint.layer();
    if (layer == nullptr)
        return;
    if (layer->folder) {
        say("Folders pass through: blend the layers inside");
        return;
    }
    const auto before = layer_procedural_state(*layer);
    const auto count = static_cast<int>(dcc::LayerBlend::count);
    layer->blend = static_cast<dcc::LayerBlend>(
        (static_cast<int>(layer->blend) + (back ? count - 1 : 1)) % count);
    paint.composite_dirty = true;
    paint_unsaved = true;
    record_layer_edit("Layer blend", before);
    say(layer->name + ": " + dcc::layer_blend_name(layer->blend));
}

void Viewport::step_layer_opacity(bool up) {
    auto *layer = paint.layer();
    if (layer == nullptr)
        return;
    const auto before = layer_procedural_state(*layer);
    layer->opacity = std::clamp(
        std::round((layer->opacity + (up ? 0.1F : -0.1F)) * 10.F) / 10.F, 0.F,
        1.F);
    paint.composite_dirty = true;
    paint_unsaved = true;
    record_layer_edit("Layer opacity", before);
    char buffer[64];
    std::snprintf(buffer, sizeof buffer, ": %.0f%% opacity",
                  static_cast<double>(layer->opacity) * 100.0);
    say(layer->name + buffer);
}

// Opens a paint session on the object the outliner cursor selects, seeding
// the base layer from that object's authored material so entering paint mode
// never wipes what is already there.
void Viewport::publish_painted_material() {
    if (!paint.active() || paint.object < 0 || paint.object >= object_count())
        return;
    dcc::PaintedTextureSet set;
    set.object = scene.objects[static_cast<std::size_t>(paint.object)].name;
    set.resolution = static_cast<std::uint32_t>(paint.resolution);
    set.layers.reserve(paint.layers.size());
    for (const auto &layer : paint.layers)
        set.layers.push_back(read_painted_layer(layer));
    set.shared = paint_shared;
    const dcc::PaintedTextureSet sets[]{std::move(set)};
    if (dcc::apply_painted_materials(scene, sets) == 0)
        return;
    // The textures now show paint the saved stacks do not have yet.
    painted_textures_bound = false;
    refresh_preview_textures();
    rehash_preview();
    evaluation_render_hash = 0;
}

void Viewport::sync_paint_shading() {
    if (paint.painting()) {
        if (!paint_shade_switched && shade == Shade::solid) {
            shade = Shade::material;
            paint_shade_switched = true;
            say("Material Preview while painting -- Z changes it");
        } else if (paint_shade_switched && shade != Shade::material) {
            paint_shade_switched = false; // chosen by hand: leave it
        }
        return;
    }
    if (paint_shade_switched) {
        paint_shade_switched = false;
        if (shade == Shade::material)
            shade = Shade::solid;
    }
}

void Viewport::begin_paint(int object) {
    // As with sculpt: painting is not UV editing, so the atlas and the island
    // overlay close with the mode that owns them.
    leave_mesh_edit();
    set_edit_mode(false);
    // The session about to be replaced has to leave its channels on the mesh.
    // Otherwise only the object being painted shows its strokes.
    publish_painted_material();
    destroy_paint_session(paint);
    paint_history.clear(paint_tiles);
    paint_unsaved = false;
    if (object < 0 || object >= object_count()) {
        say("No object selected");
        return;
    }
    const auto &node = scene.objects[static_cast<std::size_t>(object)];
    if (node.draw_count == 0 || node.first_draw >= scene.draws.size()) {
        say(node.name + " has no geometry to paint");
        return;
    }
    const int size =
        kPaintResolutions[static_cast<std::size_t>(paint_resolution_choice)];
    paint.object = object;
    paint.resolution = size;
    // A Game-Ready Copy's masks come from the sculpt it was made from; a
    // saved stack's own source, restored below, still wins.
    paint.bake_source = game_copy_source(object);
    prepare_paint_coverage();
    for (std::size_t c = 0; c < kChannelCount; ++c)
        paint.tex[c] = make_paint_channel_texture(size, channel_is_wide(c));
    paint.fbo = make_page_fbo(paint.tex, 0, false);
    paint.fbo_extra = make_page_fbo(paint.tex, 1, false);
    const bool complete = paint.fbo != 0 && paint.fbo_extra != 0;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    PaintLayer base;
    if (!complete || !make_paint_layer(base, "Base", size)) {
        destroy_paint_session(paint);
        say("Paint targets unavailable on this driver");
        return;
    }
    const auto &draw = scene.draws[node.first_draw];
    glUseProgram(seed_pipe);
    glUniform1i(glGetUniformLocation(seed_pipe, "source"), 0);
    glViewport(0, 0, size, size);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glActiveTexture(GL_TEXTURE0);
    glBindVertexArray(blur_vao);
    // The subchannels start transparent: where no layer paints them the
    // renderers read the material's own strength and radius, exactly.
    for (std::size_t c = 0; c < kCoreChannelCount; ++c) {
        glBindFramebuffer(GL_FRAMEBUFFER, page_fbo(base.fbo, base.fbo_extra,
                                                   c / kPageChannels));
        const GLenum attachment =
            static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + c % kPageChannels);
        glDrawBuffers(1, &attachment);
        // Every channel the draw has a map for starts from that map -- a
        // bake's roughness, metallic and normals as much as its colour --
        // so painting adds to what the object shows instead of flattening
        // it back to the material's constants.
        const std::int32_t map =
            c < dcc::kPreviewChannelCount ? draw.textures[c] : -1;
        const bool from_texture =
            map >= 0 && static_cast<std::size_t>(map) < textures.size();
        glBindTexture(GL_TEXTURE_2D,
                      from_texture ? textures[static_cast<std::size_t>(map)]
                                   : 0);
        glUniform1i(glGetUniformLocation(seed_pipe, "has_source"),
                    from_texture ? 1 : 0);
        const auto value = channel_default(draw, c);
        glUniform4f(glGetUniformLocation(seed_pipe, "constant_value"), value.r,
                    value.g, value.b, 1.F);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    for (std::size_t page = 0; page < kPageCount; ++page) {
        glBindFramebuffer(GL_FRAMEBUFFER,
                          page_fbo(base.fbo, base.fbo_extra, page));
        page_draw_buffers(page);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glEnable(GL_DEPTH_TEST);
    base.id = paint.next_layer_id++;
    paint.layers.push_back(std::move(base));
    paint.active_layer = 0;
    // A Game-Ready Copy keeps what Base was seeded from, so a refresh can
    // tell strokes on Base from its bake. A saved stack brings its own
    // (restore_painted); one saved without leaves none -- the maps now may
    // already hold its published paint.
    if (game_copy_source(object) >= 0)
        paint.seed = seed_channels(draw, scene.textures);
    composite_paint_layers();
    paint_shared.clear();
    if (opened_project)
        if (const auto *saved = painted_set_for(*opened_project, object);
            saved != nullptr && !saved->layers.empty() &&
            restore_painted(*saved)) {
            say("Painting " + node.name + "  " +
                std::to_string(paint.layers.size()) + " layer(s)" +
                (paint_shared.empty()
                     ? std::string{}
                     : "  shared with " + std::to_string(paint_shared.size()) +
                           " object(s)"));
            return;
        }
    say("Painting " + node.name + "  " + std::to_string(size) + "px");
}

// Undo and redo are tile restores, so the composite has to be rebuilt.
void Viewport::undo_paint(bool redo) {
    if (!paint.active())
        return;
    if (paint_history.stroke_open())
        return; // never mid-stroke
    bool moved = false;
    try {
        moved = redo ? paint_history.redo(paint_tiles)
                     : paint_history.undo(paint_tiles);
    } catch (const std::exception &error) {
        say(std::string("Undo failed: ") + error.what());
        return;
    }
    if (!moved) {
        say(redo ? "Nothing to redo" : "Nothing to undo");
        return;
    }
    paint.composite_dirty = true;
    // A restored fill comes back as parameters; its channels follow.
    for (auto &layer : paint.layers)
        if (layer.fill_dirty && !render_fill_layer(layer))
            layer.fill_dirty = false; // render_fill_layer said why
    // A restored mask-paint tile or stack changes what the mask flattens to.
    refresh_all_masks();
    // Undoing the mask being painted leaves nothing to paint on; strokes go
    // back to the layer, as the panel will say.
    if (paint.mask_target &&
        (paint.layer() == nullptr || !paint.layer()->has_mask()))
        paint.mask_target = false;
    // Stepping the history moves the layer texels, so it moves them away from
    // whatever is on disk just as painting does.
    paint_unsaved = true;
    const auto *moved_record =
        redo ? paint_history.last_undo() : paint_history.last_redo();
    char buffer[160];
    std::snprintf(buffer, sizeof buffer, "%s %s  %zu undo / %zu redo",
                  redo ? "Redid" : "Undid",
                  moved_record != nullptr ? moved_record->label.c_str()
                                          : "stroke",
                  paint_history.undo_count(), paint_history.redo_count());
    say(buffer);
}

// Reads one layer's channel targets back to CPU texels. Painted work has to
// leave the GPU to survive the process.
dcc::PaintedLayer Viewport::read_painted_layer(const PaintLayer &layer) {
    dcc::PaintedLayer out;
    out.name = layer.name;
    out.visible = layer.visible;
    out.opacity = layer.opacity;
    out.blend = layer.blend;
    out.mask_enabled = layer.mask_enabled;
    out.fill = layer.fill;
    out.fill_scale = layer.fill_scale;
    out.fill_projection = layer.fill_projection;
    out.fill_sharpness = layer.fill_sharpness;
    if (layer.filter)
        out.filter = dcc::layer_filter_to_json(*layer.filter);
    out.id = layer.id;
    out.folder = layer.folder;
    out.parent = layer.parent;
    out.channel_on = layer.channel_on;
    out.influence = layer.influence;
    if (layer.folder) {
        // No texels: a transparent constant per channel.
        for (auto &channel : out.channels) {
            channel.width = channel.height = 1;
            channel.rgba.assign(4, 0);
        }
        return out;
    }
    const auto size = static_cast<std::uint32_t>(paint.resolution);
    if (layer.has_mask() && layer.mask_paint != 0) {
        out.mask_stack = dcc::mask_stack_to_json(*layer.mask_stack);
        out.mask_paint.width = size;
        out.mask_paint.height = size;
        out.mask_paint.authored = true;
        out.mask_paint.rgba.assign(static_cast<std::size_t>(size) * size * 4,
                                   0);
        glBindTexture(GL_TEXTURE_2D, layer.mask_paint);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                      out.mask_paint.rgba.data());
    }
    if (layer.has_mask()) {
        out.mask.width = size;
        out.mask.height = size;
        out.mask.authored = true;
        out.mask.rgba.assign(static_cast<std::size_t>(size) * size * 4, 0);
        glBindTexture(GL_TEXTURE_2D, layer.mask);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                      out.mask.rgba.data());
    }
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    for (std::size_t c = 0; c < kChannelCount; ++c) {
        auto &channel = out.channels[c];
        channel.authored = layer.authored[c];
        // A subchannel nobody painted is transparent: a constant, not a
        // full-size read and save.
        if (c >= kCoreChannelCount && !layer.authored[c]) {
            channel.width = channel.height = 1;
            channel.rgba.assign(4, 0);
            continue;
        }
        channel.width = size;
        channel.height = size;
        channel.rgba.assign(static_cast<std::size_t>(size) * size * 4, 0);
        if (channel_is_wide(c))
            channel.rgba16.assign(static_cast<std::size_t>(size) * size * 4,
                                  0);
        // A channel never written has no texture: it is the zeros above.
        if (layer.tex[c] == 0)
            continue;
        glBindTexture(GL_TEXTURE_2D, layer.tex[c]);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                      channel.rgba.data());
        if (channel_is_wide(c))
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_SHORT,
                          channel.rgba16.data());
    }
    return out;
}

dcc::Scene Viewport::snapshot_project_scene() {
    dcc::Scene snapshot;
    dcc::Transaction transaction;
    const auto &durable_objects = bridge.history().scene().objects();
    // Source vertex to its index in the object's mesh, reset after each
    // object: a map here cost seconds on a multi-million-vertex import.
    constexpr std::uint32_t kUnmapped = 0xFFFFFFFFU;
    std::vector<std::uint32_t> remap(scene.vertices.size(), kUnmapped);
    std::vector<std::uint32_t> touched;
    for (std::size_t oi = 0; oi < scene.objects.size(); ++oi) {
        const auto object_id = bridge.id_at(oi);
        const auto object_it = durable_objects.find(object_id);
        if (!object_id || object_it == durable_objects.end())
            continue;
        auto object = object_it->second;
        const auto &preview_object = scene.objects[oi];
        if (preview_object.draw_count != 0) {
            const auto mesh_id =
                dcc::MeshId{static_cast<std::uint64_t>(oi + 1)};
            std::vector<dcc::Vertex> vertices;
            std::vector<std::uint32_t> indices;
            touched.clear();
            const auto first_draw =
                static_cast<std::size_t>(preview_object.first_draw);
            const auto last_draw = std::min(
                first_draw + preview_object.draw_count, scene.draws.size());
            for (std::size_t di = first_draw; di < last_draw; ++di) {
                const auto &draw = scene.draws[di];
                const auto first = static_cast<std::size_t>(draw.first_index);
                const auto last =
                    std::min(first + draw.index_count, scene.indices.size());
                for (std::size_t ii = first; ii < last; ++ii) {
                    const auto source_index = scene.indices[ii];
                    if (source_index >= scene.vertices.size())
                        continue;
                    auto &mapped = remap[source_index];
                    if (mapped == kUnmapped) {
                        mapped = static_cast<std::uint32_t>(vertices.size());
                        touched.push_back(source_index);
                        const auto &source = scene.vertices[source_index];
                        vertices.push_back({source.position, source.normal});
                    }
                    indices.push_back(mapped);
                }
            }
            for (const auto source_index : touched)
                remap[source_index] = kUnmapped;
            if (!indices.empty()) {
                transaction.commands.emplace_back(dcc::CreateMesh{
                    dcc::Mesh{mesh_id, object.name, std::move(vertices),
                              std::move(indices)}});
                object.mesh = mesh_id;
            }
        }
        transaction.commands.emplace_back(
            dcc::CreateObject{std::move(object)});
    }
    if (const auto error = snapshot.apply(transaction))
        throw std::runtime_error("cannot snapshot project scene: " +
                                 error->message);
    return snapshot;
}

// The current state as a project, written to `path` on a worker behind a
// card titled `title`. Paint layers are read back from the GPU here, on the
// GL thread. With `bind_paint` the live paint session's stack is also bound
// to the preview textures, as a save does; a recording's snapshot leaves the
// scene alone, since opening it binds paint anyway. Throws when it fails.
// The open paint session's layers, read back from the GPU: main thread.
std::optional<dcc::PaintedTextureSet> Viewport::read_paint_session() {
    std::optional<dcc::PaintedTextureSet> session;
    if (paint.active()) {
        dcc::PaintedTextureSet set;
        set.object =
            scene.objects[static_cast<std::size_t>(paint.object)].name;
        set.resolution = static_cast<std::uint32_t>(paint.resolution);
        for (const auto &layer : paint.layers)
            set.layers.push_back(read_painted_layer(layer));
        set.shared = paint_shared;
        set.seed = paint.seed;
        if (paint.bake_source >= 0 && paint.bake_source < object_count() &&
            paint.bake_source != paint.object)
            set.bake_source =
                scene.objects[static_cast<std::size_t>(paint.bake_source)]
                    .name;
        session = std::move(set);
    }
    return session;
}

// Everything the project file holds, copied out of the session. Nothing in
// it is shared with the live scene, so write_snapshot can run on another
// thread while the user carries on.
dcc::Project
Viewport::snapshot_project(std::optional<dcc::PaintedTextureSet> session,
                           bool bind_paint, bool &textures_changed) {
    dcc::Project project = opened_project ? *opened_project : dcc::Project{};
    // The transactional scene is the durable project scene. Paint is an
    // optional attachment to it, so saving works both in and out of paint
    // mode.
    project.scene = snapshot_project_scene();
    if (session) {
        auto set = std::move(*session);
        // The stack this object shows, stored under whichever object held
        // it.
        std::erase_if(
            project.painted, [&](const dcc::PaintedTextureSet &saved) {
                if (saved.object == set.object)
                    return true;
                return std::find(saved.shared.begin(), saved.shared.end(),
                                 set.object) != saved.shared.end();
            });
        project.painted.push_back(std::move(set));
        // The stack is what a later session edits. The preview textures
        // are what Material mode samples with no session open.
        if (bind_paint)
            textures_changed =
                dcc::apply_painted_materials(scene, project.painted) > 0;
    }
    project.preview_scene = scene;
    // Recorded so opening skips the binding. With a session the textures
    // match only once they are bound above; without one they match when
    // nothing was published since the stacks were last bound.
    project.painted_bound = session ? bind_paint : painted_textures_bound;
    for (std::size_t i = 0; i < project.preview_scene->objects.size(); ++i)
        project.preview_scene->objects[i].persistent_id =
            bridge.id_at(i).value;
    project.seams = scene.seams;
    project.seam_source = seam_source;
    project.world = project_world();
    std::vector<std::uint64_t> open_rows;
    for (std::size_t i = 0;
         i < expanded.size() && i < project.preview_scene->objects.size(); ++i)
        if (expanded[i] != 0)
            open_rows.push_back(
                project.preview_scene->objects[i].persistent_id);
    project.outliner_expanded = std::move(open_rows);
    if (recent_colors[0].empty() && recent_colors[1].empty())
        project.extensions.erase("paint.recent_colors");
    else
        project.extensions["paint.recent_colors"] = recent_colors_block();
    save_voxel_records(project);
    if (project_credits.empty()) {
        project.extensions.erase("stamp.credits");
    } else {
        const auto text = dcc::stamp_credits_text(project_credits);
        project.extensions["stamp.credits"] =
            std::vector<std::uint8_t>(text.begin(), text.end());
    }
    return project;
}

// The slow half of a save, touching only `project`: unused preview geometry
// dropped (objects keep their order, so the ids above still match), the
// meshes' voxel paint packed, then compressed and written atomically.
void Viewport::write_snapshot(const std::filesystem::path &path,
                              dcc::Project &project, LoadState *state) {
    if (state != nullptr)
        state->set_stage("Removing unused preview geometry");
    dcc::compact_preview_geometry(*project.preview_scene);
    // Custom relief layers the remaining vertices name, renumbered, each a
    // blob "scene_relief/<n>" (from 1, as vertices name them) with their
    // objects' names, one a line, in "scene.relief_objects".
    dcc::compact_preview_reliefs(*project.preview_scene);
    std::erase_if(project.volumes, [](const auto &entry) {
        return entry.first.starts_with("scene_relief/");
    });
    {
        std::string names;
        const auto &reliefs = project.preview_scene->reliefs;
        for (std::size_t i = 0; i < reliefs.size(); ++i) {
            project.volumes["scene_relief/" + std::to_string(i + 1)] =
                reliefs[i].field->encode();
            names += reliefs[i].object + '\n';
        }
        if (names.empty())
            project.extensions.erase("scene.relief_objects");
        else
            project.extensions["scene.relief_objects"] =
                std::vector<std::uint8_t>(names.begin(), names.end());
    }
    // Meshes' voxel paint, one PreviewVertexMaterial per vertex of the
    // compacted scene, as a compressed blob older builds keep unread.
    if (dcc::has_vertex_materials(*project.preview_scene)) {
        const auto &carried = project.preview_scene->vertex_materials;
        const auto *bytes =
            reinterpret_cast<const std::uint8_t *>(carried.data());
        project.volumes[std::string(kVertexPaintBlob)].assign(
            bytes, bytes + carried.size() * sizeof(carried.front()));
    } else {
        project.volumes.erase(std::string(kVertexPaintBlob));
    }
    if (state != nullptr)
        state->set_stage("Compressing and writing");
    dcc::save_project_atomic(path, project);
    // Written; the copy of the scene is not kept. `scene` is the scene,
    // and the next save takes it from there again.
    project.preview_scene.reset();
}

dcc::Project Viewport::write_project(const std::filesystem::path &path,
                                     const std::string &title,
                                     bool bind_paint) {
    auto session = read_paint_session();
    bool textures_changed = false;
    dcc::Project project;
    run_blocking(title, [&](LoadState &state) {
        state.set_stage("Snapshotting the scene");
        project =
            snapshot_project(std::move(session), bind_paint, textures_changed);
        write_snapshot(path, project, &state);
    });
    if (textures_changed) {
        refresh_preview_textures();
        rehash_preview();
        evaluation_render_hash = 0;
    }
    return project;
}

bool Viewport::save_painted() {
    // An untitled session saves where the user says, never silently into
    // whatever folder the app was started from.
    if (project_untitled) {
        save_as();
        return !project_untitled && !paint_unsaved;
    }
    // A recovery copy still being written would land after the save
    // removes it below, a stale copy beside a saved project.
    settle_recovery_job(true);
    write_surface_docs();
    try {
        const std::size_t layer_count =
            paint.active() ? paint.layers.size() : 0;
        opened_project = write_project(
            paint_project_path,
            "Saving " + paint_project_path.filename().string(), true);
        painted_textures_bound = opened_project->painted_bound;
        paint_unsaved = false;
        record_action("save");
        // Saved: the recovery copy is behind the project now.
        {
            std::error_code ignored;
            std::filesystem::remove(recovery_path(), ignored);
        }
        autosaved_key = unsaved_key();
        autosave_ticks = formwright_sdl::ticks();
        opened_recovery = false;
        remember_recent(paint_project_path);
        const auto settings_error = persist_viewport_preferences();
        if (!settings_error.empty())
            say_error("Viewport settings: " + settings_error);
        say("Saved project" +
            (layer_count
                 ? " and " + std::to_string(layer_count) + " paint layer(s)"
                 : "") +
            " to " + paint_project_path.filename().string());
    } catch (const std::exception &error) {
        say_error(std::string("Save failed: ") + error.what() + ". " +
                  paint_project_path.filename().string() +
                  " was not changed.");
        refresh_window_title();
        return false;
    }
    refresh_window_title();
    return true;
}

std::filesystem::path Viewport::recovery_path() const {
    return paint_project_path.parent_path() /
           (paint_project_path.stem().string() + ".recovery.andcc");
}

// What a recovery copy would hold, as a number that moves with every edit:
// the scene's undo record, geometry and transforms, the sculpt and its
// paint, and the paint session's strokes.
std::uint64_t Viewport::unsaved_key() const {
    std::uint64_t h = 1469598103934665603ULL;
    const auto add = [&h](std::uint64_t v) { h = (h ^ v) * 1099511628211ULL; };
    add(undo_kinds.size());
    add(redo_kinds.size());
    add(geometry_revision);
    add(transform_revision);
    add(outliner_revision);
    add(live_paint_epoch);
    add(paint_unsaved ? 1U : 0U);
    add(sculpt_unsaved ? 1U : 0U);
    if (sculpt) {
        add(sculpt->revision());
        add(sculpt->material_revision());
    }
    return h;
}

bool Viewport::write_recovery(const char *why) {
    // Two writers of one path would share its .tmp.
    settle_recovery_job(true);
    try {
        (void)write_project(recovery_path(), why, false);
        autosaved_key = unsaved_key();
        autosave_ticks = formwright_sdl::ticks();
        return true;
    } catch (const std::exception &error) {
        autosave_ticks = formwright_sdl::ticks(); // not again at once
        say_error(std::string("Could not write a recovery copy: ") +
                  error.what());
        return false;
    }
}

// The pause's recovery copy, without the pause: the session is copied out
// in this frame and compressed and written on a worker while the user
// carries on. Edits made meanwhile are after the copy's key, so they are
// still unsaved and the next pause writes them.
void Viewport::start_recovery_job() {
    try {
        const auto started = formwright_sdl::ticks();
        const auto key = unsaved_key();
        bool textures_changed = false;
        auto project =
            snapshot_project(read_paint_session(), false, textures_changed);
        recovery_job.path = recovery_path();
        recovery_job.started = started;
        recovery_job.snapshot_ms = formwright_sdl::ticks() - started;
        recovery_job.result = std::async(
            std::launch::async, [path = recovery_job.path,
                                 project = std::move(project)]() mutable {
                write_snapshot(path, project, nullptr);
            });
        autosaved_key = key;
        autosave_ticks = formwright_sdl::ticks();
    } catch (const std::exception &error) {
        autosave_ticks = formwright_sdl::ticks(); // not again at once
        say_error(std::string("Could not write a recovery copy: ") +
                  error.what());
    }
}

// A finished recovery copy says so; `wait` blocks until one under way is
// done (before a save, a synchronous copy, or the end of the session).
void Viewport::settle_recovery_job(bool wait) {
    if (!recovery_job.result.valid())
        return;
    if (!wait && recovery_job.result.wait_for(std::chrono::seconds(0)) !=
                     std::future_status::ready)
        return;
    try {
        recovery_job.result.get();
        const auto total = formwright_sdl::ticks() - recovery_job.started;
        std::cout << "Recovery copy: " << recovery_job.snapshot_ms
                  << " ms snapshot in the frame, " << total << " ms in all\n"
                  << std::flush;
        say("Recovery copy written (" + recovery_job.path.filename().string() +
            ")");
    } catch (const std::exception &error) {
        // Unwritten: the edits it held are unsaved again, for the next
        // pause to retry.
        autosaved_key = 0;
        autosave_ticks = formwright_sdl::ticks();
        say_error(std::string("Could not write a recovery copy: ") +
                  error.what());
    }
}

// Every frame: a recovery copy when something is unsaved, the user has
// paused (no input for five seconds, no stroke or drag under way) and the
// last was a while ago -- or at once when input has stopped reaching the
// app, which is when work is about to be lost.
void Viewport::autosave_tick() {
    // FORMWRIGHT_AUTOSAVE_SECONDS: another interval, and autosave in agent
    // sessions too (which otherwise drive themselves and save when told).
    static const std::uint64_t kEveryMs = [] {
        const char *set = SDL_getenv("FORMWRIGHT_AUTOSAVE_SECONDS");
        return set != nullptr
                   ? static_cast<std::uint64_t>(std::max(1, std::atoi(set))) *
                         1000U
                   : std::uint64_t{3 * 60 * 1000};
    }();
    static const bool kForced =
        SDL_getenv("FORMWRIGHT_AUTOSAVE_SECONDS") != nullptr;
    if ((headless || !agent_dir.empty()) && !kForced)
        return;
    const std::uint64_t kIdleMs = kForced ? 1500 : 5000;
    settle_recovery_job(false);
    const auto now = formwright_sdl::ticks();
    const bool changed = unsaved_key() != autosaved_key;
    if (formwright_crash::take_input_stall()) {
        if (changed &&
            write_recovery("Input stopped: writing a recovery copy"))
            say_error("Formwright stopped hearing input; a recovery copy of "
                      "this session is at " +
                      recovery_path().filename().string());
        return;
    }
    if (!changed || now - autosave_ticks < kEveryMs ||
        now - last_input_ticks < kIdleMs || stroke_active || bucket_pending ||
        editing_in_progress() || recovery_job.result.valid())
        return;
    start_recovery_job();
}

// A stroke's button release can be lost -- a stutter, a pen driver -- and
// a stroke left open takes every drag that follows as its own. When the
// button and the pen have both been up for a quarter of a second while a
// stroke is open, the release the app missed is put back in the queue.
void Viewport::release_lost_stroke() {
    // Strokes an agent or a replay drives hold no button down: theirs are
    // never lost, and the physical mouse says nothing about them.
    if (headless || !agent_dir.empty() || replay || !replay_pen.empty() ||
        (!stroke_active && !sculpt_stroke)) {
        stroke_up_since = 0;
        return;
    }
#if !FORMWRIGHT_SDL3
    int x{}, y{};
    const auto buttons = SDL_GetGlobalMouseState(&x, &y);
#if FORMWRIGHT_HAS_PEN
    const bool pen_down = tablet.pen;
#else
    const bool pen_down = false;
#endif
    const bool down = (buttons & SDL_BUTTON_LMASK) != 0 || pen_down;
    const auto now = formwright_sdl::ticks();
    if (down) {
        stroke_up_since = 0;
        return;
    }
    if (stroke_up_since == 0) {
        stroke_up_since = now;
        return;
    }
    if (now - stroke_up_since < 250)
        return;
    stroke_up_since = 0;
    int wx{}, wy{};
    SDL_GetWindowPosition(window, &wx, &wy);
    SDL_Event up{};
    up.type = SDL_MOUSEBUTTONUP;
    up.button.windowID = SDL_GetWindowID(window);
    up.button.button = SDL_BUTTON_LEFT;
    up.button.state = SDL_RELEASED;
    up.button.clicks = 1;
    up.button.x = x - wx;
    up.button.y = y - wy;
    SDL_PushEvent(&up);
    formwright_crash::step("released a stroke whose release was lost");
#endif
}

void Viewport::save_as() {
    auto suggested = paint_project_path;
    if (project_untitled)
        suggested = default_project_folder() / "Untitled.andcc";
    const auto chosen = ask_for_save_project_file(suggested);
    if (chosen.empty())
        return;
    // The untitled session's recovery copy is not the new project's.
    const auto old_recovery = recovery_path();
    paint_project_path = dcc::with_project_extension(chosen);
    project_untitled = false;
    if (save_painted() && old_recovery != recovery_path()) {
        std::error_code ignored;
        std::filesystem::remove(old_recovery, ignored);
    }
}

// Where Save As starts for a project that has no file yet:
// Documents\Formwright, made on first use. Falls back to the dialog's own
// default.
std::filesystem::path Viewport::default_project_folder() {
#if defined(_WIN32)
    const char *home = SDL_getenv("USERPROFILE");
#else
    const char *home = SDL_getenv("HOME");
#endif
    if (home == nullptr)
        return {};
    const auto documents = std::filesystem::path(home) / "Documents";
    if (!std::filesystem::is_directory(documents))
        return {};
    const auto folder = documents / "Formwright";
    std::error_code ignored;
    std::filesystem::create_directories(folder, ignored);
    return std::filesystem::is_directory(folder) ? folder
                                                 : std::filesystem::path{};
}

void Viewport::refresh_window_title() {
    if (window == nullptr)
        return;
    const auto label = project_untitled
                           ? std::string("Untitled")
                           : dcc::project_status_label(paint_project_path);
    std::string title = "Formwright";
    if (kBuildLabel[0] != '\0')
        title += std::string(" ") + kBuildLabel;
    if (!label.empty())
        title += " — " + label;
    SDL_SetWindowTitle(window, title.c_str());
}

// The whole scene as glTF: every object with its node transform (the rest
// pose it was imported with, plus whatever has been moved here since), its
// mesh in its own space, its painted channels, in the units of the file it
// came from. Deleted objects are left out.
void Viewport::export_scene_gltf() {
    if (sculpt_on)
        static_cast<void>(commit_sculpt_to_scene());
    // Paint reaches the draw textures only once it is published.
    publish_painted_material();
    auto suggested = paint_project_path;
    suggested.replace_extension(".glb");
    const auto chosen = ask_for_save_gltf_file(suggested);
    if (chosen.empty())
        return;
    if (models_dirty)
        rebuild_models();
    auto snapshot = scene;
    // glTF core has no height channel. Leaving it out, and saying so, beats
    // refusing to export the scene at all.
    std::size_t height_maps = 0;
    for (auto &draw : snapshot.draws)
        if (draw.textures[4] >= 0) {
            draw.textures[4] = -1;
            ++height_maps;
        }
    dcc::GltfExportOptions options;
    options.object_models.reserve(snapshot.objects.size());
    options.excluded.assign(snapshot.objects.size(), 0);
    for (std::size_t i = 0; i < snapshot.objects.size(); ++i) {
        options.object_models.push_back(
            i < object_model.size() ? object_model[i].m : Mat4{}.m);
        if (i < object_deleted.size() && object_deleted[i] != 0)
            options.excluded[i] = 1;
    }
    // glTF has no collection instance here: each copy goes as a mesh of its
    // own.
    const auto skip = std::vector<std::uint8_t>(options.excluded.begin(),
                                                options.excluded.end());
    dcc::outliner_realize_instances(snapshot, options.object_models, skip);
    options.excluded.resize(snapshot.objects.size(), 0);
    try {
        dcc::export_gltf(chosen, snapshot, options);
        // The kitbash parts' credits beside it, when any ask for one.
        std::string credited;
        if (const auto text = dcc::stamp_attribution_text(project_credits);
            !text.empty()) {
            auto credits = chosen;
            credits.replace_extension(".credits.txt");
            std::ofstream out(credits, std::ios::binary | std::ios::trunc);
            out << text;
            if (out)
                credited =
                    "  (credits in " + credits.filename().string() + ")";
        }
        say("Exported " + chosen.filename().string() +
            (height_maps != 0
                 ? "  (height maps left out: glTF has no height channel)"
                 : std::string{}) +
            credited);
    } catch (const std::exception &error) {
        say_error(std::string("glTF export failed: ") + error.what());
    }
}

// The way painted work leaves Formwright. Ctrl+S writes .andcc, which only
// Formwright reads; this writes one PNG per painted channel next to it, which
// Blender, Substance and any renderer read. The bytes go out exactly as the
// session holds them -- base colour and emissive are sRGB-encoded, the other
// four are linear, which is what a PBR set is expected to be -- so nothing
// here applies a transfer function.
void Viewport::export_painted() {
    if (!paint.active()) {
        say("Nothing to export: no paint session");
        return;
    }
    if (export_job.result.valid()) {
        say("Export already running");
        return;
    }
    try {
        // What must happen here: the layers read back from the GPU, and the
        // bake made if the preset packs occlusion. Everything after runs on
        // a worker over these copies.
        auto set = std::make_shared<dcc::PaintedTextureSet>();
        set->object =
            scene.objects[static_cast<std::size_t>(paint.object)].name;
        set->resolution = static_cast<std::uint32_t>(paint.resolution);
        for (const auto &layer : paint.layers)
            set->layers.push_back(read_painted_layer(layer));
        const auto presets = dcc::export_presets();
        const auto preset = presets[paint_export_preset % presets.size()];
        const bool wants_ao = std::ranges::any_of(
            preset.targets, [](const dcc::ExportTarget &packed) {
                return std::ranges::any_of(packed.rgba, [](const auto &p) {
                    return p.source == dcc::ExportSource::ambient_occlusion;
                });
            });
        std::shared_ptr<dcc::GraphImage> ao;
        if (wants_ao && ensure_paint_bake())
            if (const auto it = paint.bake.find("ambient_occlusion");
                it != paint.bake.end())
                ao = std::make_shared<dcc::GraphImage>(it->second);
        export_job.progress = std::make_shared<std::atomic<float>>(0.F);
        export_job.preset = preset.name;
        export_job.resolution = set->resolution;
        export_job.started = formwright_sdl::ticks();
        export_job.result = std::async(
            std::launch::async,
            [directory = paint_project_path.parent_path(),
             stem = paint_project_path.stem().string(), set, preset, ao,
             progress = export_job.progress] {
                return dcc::export_painted_preset(
                    directory, stem, *set, preset, ao.get(), progress.get());
            });
        say("Exporting textures...");
    } catch (const std::exception &error) {
        say(std::string("Export failed: ") + error.what());
    }
}

// Once a frame: a finished export says what it wrote and where.
void Viewport::poll_export() {
    if (!export_job.result.valid() ||
        export_job.result.wait_for(std::chrono::seconds(0)) !=
            std::future_status::ready)
        return;
    try {
        const auto written = export_job.result.get();
        if (written.empty()) {
            say("Nothing painted yet: no channel differs from its flat "
                "starting value");
        } else {
            // Naming what landed where, because an export the user cannot
            // find is an export that did not happen.
            std::string names;
            for (const auto &file : written) {
                if (!names.empty())
                    names += ", ";
                names += file.channel;
            }
            const auto folder = written.front().path.parent_path();
            std::cout << "Exported " << written.size() << " texture(s) to "
                      << (folder.empty() ? std::filesystem::current_path()
                                         : folder)
                      << ":\n";
            for (const auto &file : written)
                std::cout << "  " << file.path.filename().string() << "  "
                          << export_job.resolution << "px  "
                          << file.png.size() / 1024 << " KB\n";
            std::cout << std::flush;
            char took[32];
            std::snprintf(took, sizeof took, " in %.1f s",
                          static_cast<double>(formwright_sdl::ticks() -
                                              export_job.started) /
                              1000.0);
            say("Exported " + std::to_string(written.size()) + " PNG(s) for " +
                export_job.preset + took + ": " + names);
        }
    } catch (const std::exception &error) {
        say_error(std::string("Export failed: ") + error.what());
    }
    export_job.progress.reset();
}

void Viewport::draw_job_progress(std::vector<UiVertex> &ui, int width,
                                 int height) {
    if (!export_job.result.valid() || !export_job.progress)
        return;
    const float done = std::clamp(export_job.progress->load(), 0.F, 1.F);
    char text[64];
    std::snprintf(text, sizeof text, "Exporting textures...  %.0f%%",
                  static_cast<double>(done) * 100.0);
    const float w = 280.F;
    const float x = (static_cast<float>(width) - w) * 0.5F;
    const float y = static_cast<float>(height) - kStatusH - 126.F;
    ui_round_rect(ui, x, y, w, 38.F, 8.F, kElevated.r, kElevated.g,
                  kElevated.b, 0.92F, 2.F);
    ui_text(ui, x + 14.F, y + 7.F, text, kFg.r, kFg.g, kFg.b, 1.F, 0.8F);
    ui_rect(ui, x + 14.F, y + 29.F, w - 28.F, 4.F, kBorder.r, kBorder.g,
            kBorder.b, 1.F);
    ui_rect(ui, x + 14.F, y + 29.F, (w - 28.F) * done, 4.F, kAccent.r,
            kAccent.g, kAccent.b, 1.F);
}

void Viewport::load_painted() {
    if (!paint.active())
        return;
    try {
        auto loaded = dcc::load_project(paint_project_path);
        const auto *set = painted_set_for(loaded.project, paint.object);
        if (set == nullptr || set->layers.empty()) {
            say(paint_project_path.filename().string() +
                " holds no painted layers");
            return;
        }
        if (restore_painted(*set))
            say("Loaded " + std::to_string(paint.layers.size()) +
                " layer(s) from " + paint_project_path.filename().string() +
                (loaded.recovered_from_backup ? " (backup)" : ""));
    } catch (const std::exception &error) {
        say(std::string("Load failed: ") + error.what());
    }
}

// The stack `object` shows: its own, or one it shares with other objects.
const dcc::PaintedTextureSet *
Viewport::painted_set_for(const dcc::Project &project, int object) const {
    if (object < 0 || object >= static_cast<int>(scene.objects.size()))
        return nullptr;
    const auto &name = scene.objects[static_cast<std::size_t>(object)].name;
    for (const auto &set : project.painted)
        if (set.object == name ||
            std::find(set.shared.begin(), set.shared.end(), name) !=
                set.shared.end())
            return &set;
    return nullptr;
}

// Replaces the session's layers with a stored stack. A 1x1 channel is a
// constant and fills the layer.
bool Viewport::restore_painted(const dcc::PaintedTextureSet &set) {
    const auto size = static_cast<int>(set.resolution);
    if (size <= 0) {
        say("Saved paint has an invalid resolution");
        return false;
    }
    const auto &painted_name =
        scene.objects[static_cast<std::size_t>(paint.object)].name;
    paint_shared.clear();
    if (set.object != painted_name)
        paint_shared.push_back(set.object);
    for (const auto &other : set.shared)
        if (other != painted_name)
            paint_shared.push_back(other);
    // The high-poly the Baked details layer follows: without it the next
    // bake after reopening would come from the object itself and the layer
    // would no longer track its source. A source since deleted or renamed
    // leaves the self bake -- or, for a Game-Ready Copy, its sculpt.
    paint.bake_source = game_copy_source(paint.object);
    if (!set.bake_source.empty())
        for (int o = 0; o < object_count(); ++o)
            if (o != paint.object &&
                scene.objects[static_cast<std::size_t>(o)].name ==
                    set.bake_source &&
                !(static_cast<std::size_t>(o) < object_deleted.size() &&
                  object_deleted[static_cast<std::size_t>(o)] != 0)) {
                paint.bake_source = o;
                break;
            }
    paint.seed = set.seed;
    std::vector<PaintLayer> restored;
    std::vector<std::uint8_t> fill;
    for (const auto &stored : set.layers) {
        PaintLayer layer;
        if (!make_paint_layer(layer, stored.name, stored.folder ? 1 : size,
                              !stored.folder)) {
            for (auto &built : restored)
                destroy_paint_layer(built);
            say("Layer targets unavailable on this driver");
            return false;
        }
        layer.visible = stored.visible;
        layer.opacity = stored.opacity;
        layer.blend = stored.blend;
        layer.channel_on = stored.channel_on;
        layer.influence = stored.influence;
        layer.mask_enabled = stored.mask_enabled;
        layer.baked_details = stored.name == "Baked details";
        layer.fill = stored.fill;
        layer.fill_scale = stored.fill_scale;
        layer.fill_projection = stored.fill_projection;
        layer.fill_sharpness = stored.fill_sharpness;
        layer.folder = stored.folder;
        layer.parent = stored.parent;
        if (layer.folder) {
            layer.id = stored.id;
            paint.next_layer_id = std::max(paint.next_layer_id, stored.id + 1);
            restored.push_back(std::move(layer));
            continue;
        }
        if (!stored.filter.empty())
            try {
                layer.filter = dcc::layer_filter_from_json(stored.filter);
            } catch (const std::exception &error) {
                say(std::string("Filter unreadable: ") + error.what());
            }
        if (!stored.fill.empty())
            try {
                layer.fill_name =
                    dcc::material_graph_from_json(stored.fill).name;
            } catch (const std::exception &) {
                layer.fill_name = "fill";
            }
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        if (stored.mask.width == set.resolution &&
            stored.mask.height == set.resolution &&
            make_layer_mask(layer, size)) {
            // The flattened mask as saved: shown at once, whatever the
            // generators would need to re-run.
            glBindTexture(GL_TEXTURE_2D, layer.mask);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, size, size, GL_RGBA,
                            GL_UNSIGNED_BYTE, stored.mask.rgba.data());
            dcc::MaskStack stack;
            const std::uint8_t *paint_pixels = nullptr;
            try {
                if (!stored.mask_stack.empty())
                    stack = dcc::mask_stack_from_json(stored.mask_stack);
            } catch (const std::exception &error) {
                say(std::string("Mask stack unreadable: ") + error.what());
            }
            if (stored.mask_stack.empty()) {
                // Format 21: the mask was one painted texture, which is a
                // paint effect covering everything.
                stack.effects.push_back({});
                paint_pixels = stored.mask.rgba.data();
            } else if (stored.mask_paint.width == set.resolution &&
                       stored.mask_paint.height == set.resolution) {
                paint_pixels = stored.mask_paint.rgba.data();
            }
            if (paint_pixels != nullptr) {
                glBindTexture(GL_TEXTURE_2D, layer.mask_paint);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, size, size, GL_RGBA,
                                GL_UNSIGNED_BYTE, paint_pixels);
            }
            layer.mask_stack = std::move(stack);
            layer.effect_dirty = true;
        }
        for (std::size_t c = 0; c < kChannelCount; ++c) {
            const auto &channel = stored.channels[c];
            layer.authored[c] = channel.authored;
            const std::uint8_t *pixels = nullptr;
            if (channel.width == set.resolution &&
                channel.height == set.resolution) {
                pixels = channel.rgba.data();
            } else if (channel.width == 1 && channel.height == 1 &&
                       channel.rgba.size() >= 4) {
                fill.resize(static_cast<std::size_t>(size) *
                            static_cast<std::size_t>(size) * 4);
                for (std::size_t i = 0; i < fill.size(); i += 4)
                    std::copy_n(channel.rgba.begin(), 4,
                                fill.begin() + static_cast<std::ptrdiff_t>(i));
                pixels = fill.data();
            }
            if (pixels == nullptr)
                continue;
            // A channel saved empty stays unmade: it reads as the same zero.
            if (layer.tex[c] == 0) {
                const auto zero = [](const auto &values) {
                    return std::ranges::all_of(values,
                                               [](auto v) { return v == 0; });
                };
                if (zero(channel.rgba) && zero(channel.rgba16))
                    continue;
                if (!ensure_layer_channels(layer, 1U << c, size)) {
                    for (auto &built : restored)
                        destroy_paint_layer(built);
                    destroy_paint_layer(layer);
                    say("Layer targets unavailable on this driver");
                    return false;
                }
            }
            glBindTexture(GL_TEXTURE_2D, layer.tex[c]);
            if (channel_is_wide(c) &&
                channel.rgba16.size() ==
                    static_cast<std::size_t>(channel.width) * channel.height *
                        4) {
                if (channel.width == 1) {
                    std::vector<std::uint16_t> wide_fill(
                        static_cast<std::size_t>(size) *
                        static_cast<std::size_t>(size) * 4);
                    for (std::size_t i = 0; i < wide_fill.size(); i += 4)
                        std::copy_n(channel.rgba16.begin(), 4,
                                    wide_fill.begin() +
                                        static_cast<std::ptrdiff_t>(i));
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, size, size,
                                    GL_RGBA, GL_UNSIGNED_SHORT,
                                    wide_fill.data());
                } else {
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, size, size,
                                    GL_RGBA, GL_UNSIGNED_SHORT,
                                    channel.rgba16.data());
                }
            } else {
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, size, size, GL_RGBA,
                                GL_UNSIGNED_BYTE, pixels);
            }
        }
        // The saved id, which anchors name the layer by; ids go on from the
        // largest.
        layer.id = stored.id;
        paint.next_layer_id = std::max(paint.next_layer_id, stored.id + 1);
        restored.push_back(std::move(layer));
    }
    // Tile records point at the textures that are about to go away.
    paint_history.clear(paint_tiles);
    for (auto *pool : {&paint.layers, &paint.removed})
        for (auto &layer : *pool)
            destroy_paint_layer(layer);
    paint.removed.clear();
    paint.layers = std::move(restored);
    paint.active_layer = paint.layers.size() - 1;
    if (paint.resolution != size) {
        // Rebuild the composite targets so they match the loaded stack.
        for (std::size_t c = 0; c < kChannelCount; ++c) {
            if (paint.tex[c] != 0)
                glDeleteTextures(1, &paint.tex[c]);
            paint.tex[c] =
                make_paint_channel_texture(size, channel_is_wide(c));
        }
        for (std::size_t page = 0; page < kPageCount; ++page) {
            glBindFramebuffer(GL_FRAMEBUFFER,
                              page_fbo(paint.fbo, paint.fbo_extra, page));
            for (std::size_t i = 0; i < page_size(page); ++i)
                glFramebufferTexture2D(
                    GL_FRAMEBUFFER,
                    static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + i),
                    GL_TEXTURE_2D, paint.tex[page_first(page) + i], 0);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        paint.resolution = size;
    }
    composite_paint_layers();
    paint_unsaved = false;
    return true;
}

void Viewport::remember_colors() {
    for (const std::size_t slot : {std::size_t{0}, std::size_t{1}}) {
        const auto c = slot == 0 ? kChBase : kChEmissive;
        if (!channel_armed[c])
            continue;
        auto &list = recent_colors[slot];
        const auto hsv = channel_hsv[c];
        const auto rgb = dcc::hsv_to_rgb(hsv);
        // One swatch per colour: painting it again brings it to the front.
        std::erase_if(list, [&](const dcc::ColorHsv &other) {
            const auto o = dcc::hsv_to_rgb(other);
            return std::abs(o.r - rgb.r) < 0.002F &&
                   std::abs(o.g - rgb.g) < 0.002F &&
                   std::abs(o.b - rgb.b) < 0.002F;
        });
        list.insert(list.begin(), hsv);
        if (list.size() > kRecentColors)
            list.resize(kRecentColors);
    }
}

// "paint.recent_colors": text, one line per list -- "base" or "emissive"
// then h s v triples -- after a version line, so it can grow.
std::vector<std::uint8_t> Viewport::recent_colors_block() const {
    std::string out = "1\n";
    const char *names[]{"base", "emissive"};
    for (std::size_t slot = 0; slot < 2; ++slot) {
        out += names[slot];
        for (const auto &c : recent_colors[slot]) {
            char buffer[64];
            std::snprintf(buffer, sizeof buffer, " %.9g %.9g %.9g",
                          static_cast<double>(c.h), static_cast<double>(c.s),
                          static_cast<double>(c.v));
            out += buffer;
        }
        out += "\n";
    }
    return {out.begin(), out.end()};
}

void Viewport::load_recent_colors(const std::vector<std::uint8_t> &block) {
    // Best effort: a block this build cannot read leaves the lists empty,
    // and the project opens all the same.
    recent_colors = {};
    std::istringstream in(std::string(block.begin(), block.end()));
    std::string version;
    if (!std::getline(in, version) || version != "1")
        return;
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream row(line);
        std::string name;
        row >> name;
        const std::size_t slot = name == "base"       ? 0
                                 : name == "emissive" ? 1
                                                      : 2;
        if (slot > 1)
            continue;
        dcc::ColorHsv c;
        while (row >> c.h >> c.s >> c.v &&
               recent_colors[slot].size() < kRecentColors)
            if (std::isfinite(c.h) && std::isfinite(c.s) && std::isfinite(c.v))
                recent_colors[slot].push_back({std::clamp(c.h, 0.F, 360.F),
                                               std::clamp(c.s, 0.F, 1.F),
                                               std::clamp(c.v, 0.F, 1.F)});
    }
}

} // namespace formwright_viewport
