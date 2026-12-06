// The 2D pass of a frame: panels, readouts, the console and the status bar.
#include "crash_log.hpp"
#include "viewport_app.hpp"

#include "dcc/layer_folders.hpp"
#include <algorithm>
#include <cmath>

namespace formwright_viewport {

void Viewport::render_ui(FrameLocals &locals) {
    ui_timer.begin();
    ui_marks.mark(0);
    {
        const auto now = formwright_sdl::ticks();
        if (last_frame_ticks != 0) {
            frame_ms_history[frame_ms_at % frame_ms_history.size()] =
                static_cast<float>(now - last_frame_ticks);
            ++frame_ms_at;
        }
        last_frame_ticks = now;
    }
    int &width = locals.width;
    int &height = locals.height;
    auto &reticle_hit = locals.reticle_hit;
    auto &reticle = locals.reticle;
    const bool have_cursor = locals.have_cursor;
    const auto cursor_index = locals.cursor_index;
    // The glass blurs the rendered frame, so it works in physical pixels; the
    // panels over it are laid out in logical ones.
    int fb_w{}, fb_h{};
    framebuffer_size(fb_w, fb_h);
    if (fb_w != glass_w || fb_h != glass_h) {
        glass_w = fb_w;
        glass_h = fb_h;
        make_color_target(glass_fbo[0], glass_tex[0], fb_w, fb_h);
        const int bw = std::max(1, fb_w / 4);
        const int bh = std::max(1, fb_h / 4);
        make_color_target(glass_fbo[1], glass_tex[1], bw, bh);
        make_color_target(glass_fbo[2], glass_tex[2], std::max(1, fb_w / 16),
                          std::max(1, fb_h / 16));
        make_color_target(glass_fbo[3], glass_tex[3], std::max(1, fb_w / 16),
                          std::max(1, fb_h / 16));
        glass_blur_made = -1.F;
    }
    // A reused scene came from glass_tex[0], and its blur is still current.
    if (!scene_reused) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, glass_fbo[0]);
        glBlitFramebuffer(0, 0, fb_w, fb_h, 0, 0, fb_w, fb_h,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }
    const int bw = std::max(1, fb_w / 4);
    const int bh = std::max(1, fb_h / 4);
    const int soft_w = std::max(1, fb_w / 16);
    const int soft_h = std::max(1, fb_h / 16);
    auto blur_pass = [&](GLuint src, int sw, int sh, GLuint dst_fbo, int dw,
                         int dh, float offset, bool box = false,
                         bool horizontal = true) {
        glBindFramebuffer(GL_FRAMEBUFFER, dst_fbo);
        glViewport(0, 0, dw, dh);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glUseProgram(blur_pipe);
        glUniform1i(glGetUniformLocation(blur_pipe, "src"), 0);
        glUniform2f(glGetUniformLocation(blur_pipe, "texel"),
                    1.F / static_cast<float>(sw),
                    1.F / static_cast<float>(sh));
        glUniform1f(glGetUniformLocation(blur_pipe, "offset"), offset);
        glUniform2f(glGetUniformLocation(blur_pipe, "axis"),
                    horizontal ? 1.F : 0.F, horizontal ? 0.F : 1.F);
        glUniform1i(glGetUniformLocation(blur_pipe, "box"), box ? 1 : 0);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, src);
        glBindVertexArray(blur_vao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    };
    // The step down to a quarter averages every pixel of each 4x4 block:
    // sampling only some of them broke a one-pixel grid line under a panel
    // into jagged, crawling dashes. A mipmap chain did this before, at
    // nearly a millisecond a frame at 4K; one pass of four taps does it.
    const float blur_radius = std::clamp(kGlass.blur, 1.F, 4.F);
    if (!scene_reused || blur_radius != glass_blur_made) {
        glass_blur_made = blur_radius;
        blur_pass(glass_tex[0], fb_w, fb_h, glass_fbo[1], bw, bh, 0.F, true);
        // Average the full footprint before wide diffusion. Spacing taps far
        // apart on a detailed quarter-size image leaves displaced ghosts.
        blur_pass(glass_tex[1], bw, bh, glass_fbo[2], soft_w, soft_h, 0.F,
                  true);
        // Keep diffusion the same apparent size on high-DPI displays.
        const float pixel_scale =
            static_cast<float>(fb_w) / static_cast<float>(std::max(width, 1));
        blur_pass(glass_tex[2], soft_w, soft_h, glass_fbo[1], bw, bh,
                  1.25F * pixel_scale);
        blur_pass(glass_tex[1], bw, bh, glass_fbo[2], soft_w, soft_h,
                  5.F * pixel_scale, false, false);
        // A wider radius repeats that pair at the sixteenth size. Gaussian
        // spreads add in quadrature, so radius r takes r*r - 1 more pairs at
        // the same tap spacing: wider taps would leave displaced ghosts.
        // Fifteen pairs at most, on a target a 256th of the frame.
        const int extra =
            static_cast<int>(std::lround(blur_radius * blur_radius)) - 1;
        for (int i = 0; i < extra; ++i) {
            blur_pass(glass_tex[2], soft_w, soft_h, glass_fbo[3], soft_w,
                      soft_h, 1.25F * pixel_scale);
            blur_pass(glass_tex[3], soft_w, soft_h, glass_fbo[2], soft_w,
                      soft_h, 1.25F * pixel_scale, false, false);
        }
    }
    ui_marks.mark(1);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, fb_w, fb_h);
    std::vector<UiVertex> ui;
    ui.reserve(4096);
    // The gizmo readouts first, so every panel draws over them.
    draw_gizmo_labels(ui);
    float left_stack_bottom = static_cast<float>(height) - kStatusH - 16.F;
    const float panel_h = static_cast<float>(height) - kStatusH;
    const float outliner_h = panel_h - kWorkspacePanelTop;
    constexpr float mode_y = 40.F, mode_h = 32.F;
    // The outliner is laid out from x = 0 and moved to its side afterwards.
    const auto outliner_first = ui.size();
    if (show_memory && outliner_open &&
        (memory_report.at == 0 ||
         formwright_sdl::ticks() - memory_report.at >= 1000))
        refresh_memory_report();
    if (outliner_open) {
        clamp_outliner();
        const int n = object_count();
        const int nvis = static_cast<int>(visible.size());
        const int rows = list_rows();
        const int first = scroll;
        const int last = std::min(nvis, first + rows);
        const bool query_hit = query.empty() || name_matches(cursor);
        const float text_pad =
            (kRowH - static_cast<float>(kFontLine) * 0.8F) * 0.5F;
        // Only the exposed vertical edge is bevelled; the header join is flat.
        ui_glass_quad(ui, 0.F, -kWorkspacePanelTop, outliner_width,
                      outliner_h + kWorkspacePanelTop, 0.F, kSurface.r,
                      kSurface.g, kSurface.b, 0.5F,
                      right_handed ? kGlassLeftEdge : kGlassRightEdge);
        // Objects that still exist, not display slots. A deleted object keeps
        // its slot (draw ranges and parent indices are baked offsets) but it
        // is gone, and a header that went on counting it contradicted the
        // empty row below.
        int alive = 0;
        for (int i = 0; i < n; ++i)
            if (i >= static_cast<int>(object_deleted.size()) ||
                object_deleted[static_cast<std::size_t>(i)] == 0)
                ++alive;
        // The Scene Collection: the root, a row of its own and not an object.
        if (outliner_tree_mode()) {
            const float sy = kHeaderH - kRowH;
            if (outliner_drag.moved && outliner_drag.into_scene &&
                outliner_drag.valid)
                ui_round_rect(ui, 8.F, sy + 1.F, outliner_width - 16.F,
                              kRowH - 2.F, 4.F, kAccent.r, kAccent.g,
                              kAccent.b, 0.3F, kRaisedUiGlass);
            const float icon_y = sy + (kRowH - kTypeIcon) * 0.5F;
            const float icon_x = kTreePad + kChevSlot + kChevIconGap - 18.F;
            if (active_collection_index() < 0)
                ui_round_rect(ui, icon_x - 3.F, icon_y - 3.F, kTypeIcon + 6.F,
                              kTypeIcon + 6.F, 4.F, kAccent.r, kAccent.g,
                              kAccent.b, 0.4F);
            ui_icon(ui, icon_x, icon_y, kTypeIcon, kIcon_OUTLINER_COLLECTION,
                    kFgSecondary);
            ui_text(ui, icon_x + kTypeIcon + 10.F,
                    sy + (kRowH - static_cast<float>(kFontLine) * 0.8F) * 0.5F,
                    "Scene Collection", kFgSecondary.r, kFgSecondary.g,
                    kFgSecondary.b, 1.F, 0.8F);
        }
        const auto count = std::to_string(alive);
        ui_text(ui, outliner_width - 168.F - text_width(count, 0.7F), 11.F,
                count, kMuted.r, kMuted.g, kMuted.b, 1.F, 0.7F);
        // Right-aligned RAM / VRAM columns, sitting left of the visibility
        // icons.
        constexpr float kMemColW = 74.F;
        const float vram_right = outliner_columns_left() - 10.F;
        const float ram_right = vram_right - kMemColW;
        if (show_memory) {
            ui_text(ui, ram_right - text_width("RAM", 0.85F, kMonoGlyphs), 10,
                    "RAM", kMuted.r, kMuted.g, kMuted.b, 1.F, 0.85F,
                    kMonoGlyphs);
            ui_text(ui, vram_right - text_width("VRAM", 0.85F, kMonoGlyphs),
                    10, "VRAM", kMuted.r, kMuted.g, kMuted.b, 1.F, 0.85F,
                    kMonoGlyphs);
        }
        if (outliner_open && outliner_tree_mode()) {
            for (int row = first; row < last; ++row) {
                const int i = visible[static_cast<std::size_t>(row)];
                const float y =
                    kHeaderH + static_cast<float>(row - first) * kRowH;
                const bool active = selected_objects.contains(i);
                const int depth =
                    visible_depth[static_cast<std::size_t>(row)] + 1;
                // A mesh's contents: a row of its own, under it.
                if (const auto kind =
                        visible_kind[static_cast<std::size_t>(row)];
                    kind != 0) {
                    const float cx = kTreePad +
                                     static_cast<float>(depth) * kDepthStep +
                                     kChevSlot + kChevIconGap;
                    const float cy = y + kRowH * 0.5F;
                    const auto &owner =
                        scene.objects[static_cast<std::size_t>(i)];
                    if (kind == 1) {
                        ui_icon(ui, cx + 2.F, cy - 8.F, 16.F,
                                kIcon_OUTLINER_OB_MESH, kMuted);
                    } else {
                        const auto di =
                            std::size_t{owner.first_draw} +
                            static_cast<std::size_t>(
                                visible_slot[static_cast<std::size_t>(row)]);
                        const auto base = di < scene.draws.size()
                                              ? scene.draws[di].base_color
                                              : dcc::Vec3{};
                        ui_round_rect(ui, cx + 3.F, cy - 7.F, 14.F, 14.F, 7.F,
                                      base.x, base.y, base.z, 1.F);
                    }
                    ui_text(ui, cx + 26.F, y + text_pad,
                            clip_text(outliner_row_label(row),
                                      outliner_width - cx - 40.F, 0.76F),
                            kFgSecondary.r, kFgSecondary.g, kFgSecondary.b,
                            1.F, 0.76F);
                    continue;
                }
                const float indent =
                    kTreePad + static_cast<float>(depth) * kDepthStep;
                if (active)
                    ui_round_rect(ui, 8.F, y + 1.F, outliner_width - 16.F,
                                  kRowH - 2.F, 4.F, kHighlight.r, kHighlight.g,
                                  kHighlight.b, 0.5F, kRaisedUiGlass);
                for (int d = 0; d < depth; ++d) {
                    const float lx = kTreePad +
                                     static_cast<float>(d) * kDepthStep +
                                     kChevSlot * 0.5F;
                    ui_rect(ui, lx, y, 1.F, kRowH, kTreeLine.r, kTreeLine.g,
                            kTreeLine.b, 0.25F);
                }
                const auto &object =
                    scene.objects[static_cast<std::size_t>(i)];
                const bool has_children =
                    !outliner_children[static_cast<std::size_t>(i)].empty();
                const bool folder =
                    object.kind == dcc::PreviewNodeKind::collection ||
                    has_children ||
                    (outliner_show_contents &&
                     object.type == dcc::PreviewObjectType::mesh &&
                     object.draw_count > 0);
                const auto icon_c = active ? kFg : kFgSecondary;
                const float mid_y = y + kRowH * 0.5F;
                if (folder)
                    ui_chevron(ui, indent + kChevSlot * 0.5F, mid_y,
                               has_children ||
                                       object.kind ==
                                           dcc::PreviewNodeKind::collection
                                   ? expanded[static_cast<std::size_t>(i)] != 0
                                   : contents_open.contains(i),
                               icon_c);
                const float ix = indent + kChevSlot + kChevIconGap;
                const float type_y = y + (kRowH - kTypeIcon) * 0.5F;
                // The collection new objects go into is marked at its icon.
                if (i == active_collection_index())
                    ui_round_rect(ui, ix - 3.F, type_y - 3.F, kTypeIcon + 6.F,
                                  kTypeIcon + 6.F, 4.F, kAccent.r, kAccent.g,
                                  kAccent.b, 0.4F);
                if (object.kind == dcc::PreviewNodeKind::collection)
                    ui_icon(ui, ix, type_y, kTypeIcon,
                            kIcon_OUTLINER_COLLECTION,
                            object.color_tag > 0 && object.color_tag <= 8
                                ? kCollectionTags[object.color_tag - 1U]
                                : icon_c);
                else if (object.type == dcc::PreviewObjectType::mesh)
                    ui_icon(ui, ix, type_y, kTypeIcon, kIcon_OUTLINER_OB_MESH,
                            icon_c);
                else if (object.type == dcc::PreviewObjectType::light)
                    ui_icon(ui, ix, type_y, kTypeIcon, kIcon_OUTLINER_OB_LIGHT,
                            icon_c);
                else if (object.type == dcc::PreviewObjectType::camera)
                    ui_icon(ui, ix, type_y, kTypeIcon,
                            kIcon_OUTLINER_OB_CAMERA, icon_c);
                else
                    ui_icon(ui, ix, type_y, kTypeIcon, kIcon_OUTLINER_OB_EMPTY,
                            icon_c);
                const float name_x = ix + kTypeIcon + 10.F;
                const float max_name = outliner_columns_left() - name_x -
                                       24.F -
                                       (show_memory ? kMemColW * 2.F : 0.F);
                // What the view layer leaves out reads as out.
                const auto &name_c =
                    dcc::outliner_inherits(scene, i,
                                           &dcc::PreviewObject::exclude)
                        ? kMuted
                    : active ? kFg
                             : kFgSecondary;
                if (renaming && i == rename_object) {
                    // The field replaces the row's name in place, on its own
                    // ground so the row highlight underneath cannot be
                    // mistaken for the edit.
                    const auto typed = rename_all_selected
                                           ? rename_entry
                                           : rename_entry + "_";
                    ui_rect(ui, name_x - 4.F, y + 3.F, max_name + 8.F,
                            kRowH - 6.F, kCanvas.r, kCanvas.g, kCanvas.b, 0.5F,
                            2.F);
                    ui_rect(ui, name_x - 4.F, y + 3.F, max_name + 8.F, 1.F,
                            kAccent.r, kAccent.g, kAccent.b, 0.9F);
                    ui_rect(ui, name_x - 4.F, y + kRowH - 4.F, max_name + 8.F,
                            1.F, kAccent.r, kAccent.g, kAccent.b, 0.9F);
                    // Right-clipped from the left, so the caret stays visible
                    // on a long name.
                    const float typed_w = text_width(typed, 0.8F);
                    const float shift_x =
                        typed_w > max_name ? max_name - typed_w : 0.F;
                    if (rename_all_selected)
                        ui_round_rect(ui, name_x - 2.F, y + 5.F,
                                      std::min(typed_w, max_name) + 4.F,
                                      kRowH - 10.F, 2.F, kAccent.r, kAccent.g,
                                      kAccent.b, 0.4F);
                    ui_text(ui, name_x + shift_x, y + text_pad, typed,
                            rename_all_selected ? kFg.r : kAccent.r,
                            rename_all_selected ? kFg.g : kAccent.g,
                            rename_all_selected ? kFg.b : kAccent.b, 1.F,
                            0.8F);
                } else {
                    ui_text(ui, name_x, y + text_pad,
                            clip_text(object.name, max_name, 0.8F), name_c.r,
                            name_c.g, name_c.b, 1.F, 0.8F);
                }
                if (show_memory &&
                    static_cast<std::size_t>(i) < object_memory.size()) {
                    // Collections report their rolled-up subtree; leaves
                    // report their own.
                    const auto &mem =
                        object_memory[static_cast<std::size_t>(i)];
                    const bool rollup =
                        !outliner_children[static_cast<std::size_t>(i)]
                             .empty();
                    const auto ram_text =
                        format_bytes(rollup ? mem.total_ram : mem.ram);
                    const auto vram_text =
                        format_bytes(rollup ? mem.total_vram : mem.vram);
                    const auto &mem_c = active ? kFgSecondary : kMuted;
                    const float mem_y =
                        y + (kRowH - static_cast<float>(kMonoLine)) * 0.5F;
                    // Objects sharing a texture with another object are
                    // marked, because their figures deliberately overlap.
                    const auto &ram_c = mem.shared_ram > 0 ? kAccent : mem_c;
                    const auto &vram_c = mem.shared_vram > 0 ? kAccent : mem_c;
                    ui_text(ui,
                            ram_right -
                                text_width(ram_text, 0.85F, kMonoGlyphs),
                            mem_y, ram_text, ram_c.r, ram_c.g, ram_c.b, 1.F,
                            0.85F, kMonoGlyphs);
                    ui_text(ui,
                            vram_right -
                                text_width(vram_text, 0.85F, kMonoGlyphs),
                            mem_y, vram_text, vram_c.r, vram_c.g, vram_c.b,
                            1.F, 0.85F, kMonoGlyphs);
                }
                const float vis_y = y + (kRowH - kVisIcon) * 0.5F;
                const auto columns = outliner_columns();
                for (std::size_t c = 0; c < columns.size(); ++c) {
                    const float cx = outliner_columns_left() +
                                     static_cast<float>(c) * kOutlinerColumn +
                                     4.F;
                    const float mid = y + kRowH * 0.5F;
                    const float centre = cx + kVisIcon * 0.5F;
                    const float dim = 0.7F;
                    switch (columns[c]) {
                    case OutlinerColumn::exclude:
                        // On is in the view layer, as Blender's tick is.
                        if (object.kind == dcc::PreviewNodeKind::collection)
                            ui_switch(ui, cx - 2.F, mid - 6.F, 22.F, 12.F,
                                      !object.exclude);
                        break;
                    case OutlinerColumn::select: {
                        // An arrow pointer, drawn; faint when not selectable.
                        const float a = object.hide_select ? 0.35F : 1.F;
                        const float px = centre - 4.F, py = mid - 7.F;
                        ui_line(ui, px, py, px, py + 12.F, 1.5F, icon_c.r,
                                icon_c.g, icon_c.b, a);
                        ui_line(ui, px, py, px + 9.F, py + 9.F, 1.5F, icon_c.r,
                                icon_c.g, icon_c.b, a);
                        ui_line(ui, px, py + 12.F, px + 9.F, py + 9.F, 1.5F,
                                icon_c.r, icon_c.g, icon_c.b, a);
                        break;
                    }
                    case OutlinerColumn::eye:
                        // Hidden states have their own struck-through glyphs;
                        // dimmed so a hidden row still reads as off at a
                        // glance.
                        ui_icon(ui, cx, vis_y, kVisIcon,
                                object.hide_viewport ? kIcon_HIDE_ON
                                                     : kIcon_HIDE_OFF,
                                icon_c, object.hide_viewport ? dim : 1.F);
                        break;
                    case OutlinerColumn::camera:
                        ui_icon(ui, cx, vis_y, kVisIcon,
                                object.hide_render ? kIcon_RESTRICT_RENDER_ON
                                                   : kIcon_RESTRICT_RENDER_OFF,
                                icon_c, object.hide_render ? dim : 1.F);
                        break;
                    case OutlinerColumn::holdout:
                        // A disc when it cuts a hole; a ring when it does not.
                        if (object.holdout)
                            ui_round_rect(ui, centre - 6.F, mid - 6.F, 12.F,
                                          12.F, 6.F, kAccent.r, kAccent.g,
                                          kAccent.b, 1.F);
                        else
                            ui_ring(ui, centre, mid, 6.F, 1.5F, icon_c, 0.6F);
                        break;
                    case OutlinerColumn::indirect:
                        // A ring, with a centre when the camera cannot see it.
                        ui_ring(ui, centre, mid, 6.F, 1.5F,
                                object.indirect_only ? kAccent : icon_c,
                                object.indirect_only ? 1.F : 0.6F);
                        if (object.indirect_only)
                            ui_round_rect(ui, centre - 2.5F, mid - 2.5F, 5.F,
                                          5.F, 2.5F, kAccent.r, kAccent.g,
                                          kAccent.b, 1.F);
                        break;
                    default:
                        break;
                    }
                }
                if (outliner_drag.moved && outliner_drag.valid &&
                    outliner_drag.into_row == row) {
                    ui_round_rect(ui, 8.F, y + 1.F, outliner_width - 16.F,
                                  kRowH - 2.F, 4.F, kAccent.r, kAccent.g,
                                  kAccent.b, 0.3F, kRaisedUiGlass);
                }
            }
            if (outliner_box.active) {
                const float left = outliner_x(ui_screen()[0]);
                ui_round_rect(ui,
                              std::min(outliner_box.x0, outliner_box.x) - left,
                              std::min(outliner_box.y0, outliner_box.y) -
                                  kWorkspacePanelTop,
                              std::abs(outliner_box.x - outliner_box.x0),
                              std::abs(outliner_box.y - outliner_box.y0), 2.F,
                              kAccent.r, kAccent.g, kAccent.b, 0.18F);
            }
            if (outliner_drag.moved && outliner_drag.valid &&
                outliner_drag.line_row >= first &&
                outliner_drag.line_row <= last) {
                const float line_x =
                    kTreePad +
                    static_cast<float>(outliner_drag.line_depth) * kDepthStep;
                ui_rect(
                    ui, line_x,
                    kHeaderH +
                        static_cast<float>(outliner_drag.line_row - first) *
                            kRowH -
                        1.F,
                    outliner_width - 8.F - line_x, 2.F, kAccent.r, kAccent.g,
                    kAccent.b, 1.F);
            }
            if (outliner_drag.moved) {
                // What is being carried, at the pointer.
                const auto carried = outliner_drag_objects();
                const auto label =
                    carried.size() == 1
                        ? scene.objects[static_cast<std::size_t>(carried[0])]
                              .name
                        : std::to_string(carried.size()) + " items";
                const auto &ink = outliner_drag.valid ? kFg : kMuted;
                ui_text(ui,
                        outliner_drag.x -
                            outliner_x(static_cast<float>(width)) + 14.F,
                        outliner_drag.y - kWorkspacePanelTop + 6.F,
                        clip_text(label, outliner_width * 0.6F, 0.8F), ink.r,
                        ink.g, ink.b, 0.9F, 0.8F);
            }
        }
        const float footer_y = outliner_h - kFooterH;
        if (show_memory)
            draw_memory_card(ui, footer_y - memory_card_height(),
                             outliner_width);
        if (searching) {
            const auto ink = query_hit ? kAccent : kDanger;
            ui_text(ui, 12.F, footer_y + 2.F,
                    clip_text("/" + query + "_", outliner_width - 24.F, 0.8F),
                    ink.r, ink.g, ink.b, 1.F, 0.8F);
            ui_text(ui, 12.F, footer_y + 24.F,
                    query_hit ? "Enter confirms; Escape clears"
                              : "No matching objects",
                    kMuted.r, kMuted.g, kMuted.b, 1.F, 0.7F);
        } else if (show_memory) {
            ui_text(ui, 12.F, footer_y + 4.F,
                    "Geometry and textures; blue means shared", kMuted.r,
                    kMuted.g, kMuted.b, 1.F, 0.7F);
            ui_text(ui, 12.F, footer_y + 23.F,
                    "Whole process above; M hides memory", kMuted.r, kMuted.g,
                    kMuted.b, 1.F, 0.7F);
        } else {
            ui_text(ui, 12.F, footer_y + 12.F,
                    "Click to select; right-click for actions", kMuted.r,
                    kMuted.g, kMuted.b, 1.F, 0.7F);
        }
    }
    for (auto i = outliner_first; i < ui.size(); ++i) {
        ui[i].x += outliner_x(static_cast<float>(width));
        ui[i].y += kWorkspacePanelTop;
    }
    if (workspace_details &&
        (paint.painting() || sculpt_on || edit_mode || show_uv_islands ||
         show_help || formwright_sdl::ticks() < paint_note_until)) {
        char buffer[96];
        // Inter at full size, laid out as label/value columns. The panel used
        // a mono font with space-padded columns, which read as cramped and
        // clipped long layer names against a width chosen for the padding
        // rather than the text.
        const float hud_w = theme.readout.width;
        const float hud_row = theme.readout.row_height;
        const float hud_value_x = theme.readout.label_column;
        // Right-hand columns, measured from the panel's right edge rather than
        // laid out left to right. A number that grows -- 8 px to 512 px --
        // used to push its own slider off the panel; anchored here it cannot,
        // and the four sliders line up with each other whatever they read.
        const float hud_pad_right = theme.readout.margin_right;
        constexpr float hud_number_w = 66.F; // right-justified figure column
        const float hud_track_w = theme.readout.track_width; // fixed slider
        const float hud_chip_w = theme.readout.swatch_width; // colour chip
        struct HudRow {
            std::string label;
            std::string value;
            // 0..1 draws a fixed-width track left of the figure. Negative is
            // an ordinary text row.
            float amount = -1.F;
            Rgb fill = kFgSecondary;
            // Channel rows lay themselves out as three fixed columns rather
            // than one packed string: a proportional font turns "on  base
            // 0.50" into three ragged columns the moment two channel names
            // differ in width.
            bool channel = false;
            std::size_t channel_index = 0;
            // What gives way when the panel is taller than the window: the
            // layer list first, then minor readouts.
            dcc::PanelRowKind kind = dcc::PanelRowKind::normal;
        };
        std::vector<HudRow> rows;
        const auto add_slider = [&](std::string label, std::string value,
                                    float amount, Rgb fill) {
            rows.push_back({std::move(label), std::move(value), amount, fill});
        };
        // A readout that can go when the window is short.
        const auto add_minor = [&](std::string label, std::string value) {
            rows.push_back({std::move(label), std::move(value)});
            rows.back().kind = dcc::PanelRowKind::minor;
        };
        if (paint.painting()) {
            // One row per channel, because "which channels does this stroke
            // write" is now a six-way answer rather than a one-way one. The
            // marker column says which one the picker edits; the box says
            // whether the brush writes it at all.
            rows.emplace_back("channels", "1-7 edit   S+1-0 arm   k pick");
            for (std::size_t c = 0; c < kChannelCount; ++c)
                rows.push_back(
                    {(paint_channel == c ? ">" : " ") + channel_key_name(c),
                     channel_value_text(c), -1.F, kFgSecondary, true, c});
            std::snprintf(buffer, sizeof buffer, "%.0f px",
                          static_cast<double>(brush_radius));
            // Radius is logarithmic because the useful range is 2 px to 512 px
            // and a linear track spends four fifths of itself above 100.
            std::snprintf(buffer, sizeof buffer, "%.2f",
                          static_cast<double>(brush_hardness));
            add_slider("hardness", buffer, brush_hardness, kFgSecondary);
            std::snprintf(buffer, sizeof buffer, "%.2f",
                          static_cast<double>(brush_opacity));
            add_slider("opacity", buffer, brush_opacity, kAccent);
            std::snprintf(buffer, sizeof buffer, "%.2f",
                          static_cast<double>(brush_spacing));
            // Spacing shared the hardness row and so had no track of its own;
            // it is the same kind of quantity and now reads the same way.
            add_slider(
                "spacing", buffer,
                std::log(std::clamp(brush_spacing, 0.02F, 2.F) / 0.02F) /
                    std::log(2.F / 0.02F),
                kFgSecondary);
            // The key reference lives in the F1 overlay: listed here it
            // made the panel taller than a laptop screen, pushing the channel
            // rows off the top.
            add_minor("keys", "F1 lists them");
            std::snprintf(buffer, sizeof buffer, "%d / %d",
                          static_cast<int>(paint_swatch) + 1,
                          static_cast<int>(kPaintSwatchCount));
            add_minor("swatch", buffer);
            std::snprintf(buffer, sizeof buffer, "%zu / %zu     %zu MB",
                          paint_history.undo_count(),
                          paint_history.redo_count(),
                          paint_history.byte_size() / (1024 * 1024));
            add_minor("undo/redo", buffer);
            if (paint_strokes_finished != 0) {
                std::snprintf(
                    buffer, sizeof buffer, "#%llu  %llu dabs  %s",
                    static_cast<unsigned long long>(paint_strokes_finished),
                    static_cast<unsigned long long>(paint_last_stroke.dabs),
                    paint_last_stroke_landed ? "wrote texels"
                                             : "WROTE NOTHING");
                add_minor("last stroke", buffer);
            }
            if (show_paint_timing) {
                std::snprintf(
                    buffer, sizeof buffer,
                    "%.2f ms   %llu dabs / %llu batches",
                    paint_frame_time.total_ms,
                    static_cast<unsigned long long>(paint_frame_time.dabs),
                    static_cast<unsigned long long>(paint_frame_time.batches));
                add_minor("last flush", buffer);
                std::snprintf(
                    buffer, sizeof buffer,
                    "cov %.2f  undo %.2f  dab %.2f  comp %.2f",
                    paint_frame_time.coverage_ms, paint_frame_time.undo_ms,
                    paint_frame_time.submit_ms, paint_frame_time.composite_ms);
                add_minor("split ms", buffer);
            }
            rows.emplace_back(
                "tool",
                std::string(
                    kPaintToolNames[static_cast<std::size_t>(paint_tool)]) +
                    "   (B, Shift+B)");
            {
                std::string axes;
                for (std::size_t a = 0; a < 3; ++a)
                    if (paint_mirror[a])
                        axes += "XYZ"[a];
                rows.emplace_back("symmetry",
                                  (axes.empty() ? std::string("off") : axes) +
                                      "   (X, S-X/Y/Z)");
            }
            {
                std::snprintf(buffer, sizeof buffer,
                              "%s  scatter %.0f%%%s   (A, J, S-J)",
                              sculpt_brush.alpha.empty() ? "round" : "alpha",
                              static_cast<double>(paint_scatter) * 100.0,
                              paint_random_turn ? "  turn" : "");
                add_minor("tip", buffer);
                add_minor("stencil",
                          sculpt_stencil.empty()
                              ? "N load"
                              : (sculpt_stencil.visible
                                     ? "on   S-N hide   A-g/r/s place"
                                     : "hidden   S-N show"));
            }
            add_minor(
                "bake",
                (paint.bake_source >= 0 && paint.bake_source < object_count()
                     ? "from " + scene
                                     .objects[static_cast<std::size_t>(
                                         paint.bake_source)]
                                     .name
                     : std::string("self")) +
                    "   (C-A-b source)");
            if (const auto *active = paint.layer();
                active != nullptr && active->mask_stack) {
                std::snprintf(buffer, sizeof buffer, "starts %s",
                              active->mask_stack->start > 0.5F ? "white"
                                                               : "black");
                rows.emplace_back("mask stack", buffer);
                for (const auto &effect : active->mask_stack->effects) {
                    std::snprintf(buffer, sizeof buffer, "%s%s  %s  %.0f%%",
                                  effect.enabled ? "" : "(off) ",
                                  effect.label.c_str(),
                                  dcc::mask_op_name(effect.op),
                                  static_cast<double>(effect.opacity) * 100.0);
                    add_minor("", buffer);
                }
            }
            // The active layer's own values, one track each, so a filter or
            // an anchor is tuned rather than only picked from presets.
            if (const auto params = layer_params(); !params.empty()) {
                rows.emplace_back("parameters", "C-; C-' pick   C-[ C-] set");
                const auto chosen = std::min(paint_param, params.size() - 1);
                for (std::size_t i = 0; i < params.size(); ++i) {
                    const auto &p = params[i];
                    auto label = (i == chosen ? "> " : "  ") + p.name;
                    if (p.amount >= 0.F)
                        add_slider(std::move(label), p.value,
                                   std::clamp(p.amount, 0.F, 1.F),
                                   i == chosen ? kAccent : kFgSecondary);
                    else
                        rows.emplace_back(std::move(label), p.value);
                }
            }
            add_minor("export",
                      dcc::export_presets()[paint_export_preset %
                                            dcc::export_presets().size()]
                              .name +
                          "   (C-A-e)");
            if (paint.mask_target)
                rows.emplace_back("painting", paint.mask_white
                                                  ? "MASK white (reveal)"
                                                  : "MASK black (hide)");
            if (paint.freezing())
                rows.emplace_back(
                    "freeze",
                    paint.freeze_regions.empty()
                        ? std::string("everything")
                        : std::to_string(paint.freeze_regions.size()) +
                              (paint.freeze_invert ? " regions, inverted"
                                                   : " regions"));
            // Top of the stack first, the order painters expect.
            for (std::size_t i = paint.layers.size(); i-- > 0;) {
                const auto &layer = paint.layers[i];
                // Members indent under their folder, two spaces a level.
                std::string indent;
                for (std::uint32_t p = layer.parent;
                     p != 0 && indent.size() < 2 * dcc::kMaxFolderDepth;) {
                    indent += "  ";
                    std::uint32_t next = 0;
                    for (const auto &l : paint.layers)
                        if (l.id == p)
                            next = l.parent;
                    p = next;
                }
                std::snprintf(
                    buffer, sizeof buffer, "%s%s%s%s  %.0f%%  %s%s",
                    indent.c_str(), layer.folder ? "[+] " : "",
                    layer.visible ? "" : "(hidden) ", layer.name.c_str(),
                    static_cast<double>(layer.opacity) * 100.0,
                    layer.folder ? "pass" : dcc::layer_blend_name(layer.blend),
                    !layer.has_mask()    ? ""
                    : layer.mask_enabled ? "  [mask]"
                                         : "  [mask off]");
                rows.push_back({i == paint.active_layer ? ">" : "", buffer});
                rows.back().kind = dcc::PanelRowKind::layer;
            }
        }
        if (sculpt_on && surface_mode && surface) {
            rows.emplace_back("brush", "B palette   1-8   Ctrl or V add/sub");
            if (const auto box = surface->surface().bounds()) {
                const auto ext = sub(box->second, box->first);
                const float dims[3]{ext.x, ext.y, ext.z};
                const auto cost =
                    dcc::estimate_remesh(dims, active_remesh_voxel());
                if (cost.valid) {
                    std::snprintf(buffer, sizeof buffer,
                                  "%.4g world  %llu across  %s",
                                  static_cast<double>(active_remesh_voxel()),
                                  static_cast<unsigned long long>(
                                      cost.longest_axis_cells),
                                  dcc::remesh_risk_name(cost.risk));
                    rows.emplace_back("remesh", buffer);
                    if (cost.longest_axis_cells > 129)
                        rows.emplace_back("guide",
                                          "dense grid directions hidden");
                }
            }
            rows.emplace_back("remesh",
                              "Ctrl+R run  Ctrl+[/] size  Ctrl+Shift+R guide");
            rows.emplace_back("mode", "D returns to voxel sculpting");
            rows.emplace_back(
                "mode", std::string("surface  ") +
                            dcc::kSurfaceBrushNames[static_cast<std::size_t>(
                                surface_brush.mode)]);
            const auto span = [](float value, float low, float high) {
                return high > low
                           ? std::clamp((value - low) / (high - low), 0.F, 1.F)
                           : 0.F;
            };
            const auto [radius_low, radius_high] = surface_radius_limits();
            std::snprintf(buffer, sizeof buffer, "%.3g",
                          static_cast<double>(surface_brush.radius));
            std::snprintf(buffer, sizeof buffer, "%.2f",
                          static_cast<double>(surface_brush.strength));
            const auto &detail = surface->detail();
            if (detail.mode == dcc::DetailMode::relative)
                std::snprintf(buffer, sizeof buffer,
                              "%.2f x radius   (Q, Shift+,/.)",
                              static_cast<double>(detail.relative));
            else if (detail.mode == dcc::DetailMode::constant)
                std::snprintf(buffer, sizeof buffer, "%.3g   (Q, Shift+,/.)",
                              static_cast<double>(detail.constant));
            else if (detail.mode == dcc::DetailMode::screen)
                std::snprintf(buffer, sizeof buffer,
                              "%.1f px   (Q, Shift+,/.)",
                              static_cast<double>(detail.pixels));
            else
                std::snprintf(buffer, sizeof buffer, "off   (Q)");
            rows.emplace_back("detail", buffer);
            rows.emplace_back(
                "refine",
                std::string(detail.refine ==
                                    dcc::RefineMode::split_and_collapse
                                ? "subdivide + collapse"
                            : detail.refine == dcc::RefineMode::split_only
                                ? "subdivide only"
                                : "collapse only") +
                    "   (Shift+Q)");
            std::snprintf(buffer, sizeof buffer, "%zu tris",
                          surface->surface().triangle_count());
            rows.emplace_back("surface", buffer);
            {
                const auto axes = shown_mirrors(surface_brush.symmetry_x,
                                                surface_brush.symmetry_y,
                                                surface_brush.symmetry_z);
                rows.emplace_back("symmetry",
                                  (axes.empty() ? std::string("off") : axes) +
                                      "   radial " + radial_label() +
                                      "   (X/Shift+YZ, O, Alt+XYZ)");
            }
            if (surface_brush.mode == dcc::SurfaceBrushMode::pose) {
                std::snprintf(buffer, sizeof buffer, "%zu vertices",
                              surface->pose_vertex_count());
                rows.emplace_back("pose", buffer);
                rows.emplace_back(
                    "pose", "drag marks   Ctrl erases   Shift+S smooths");
                rows.emplace_back(
                    "pose", "G/R/S transform   W invert   Shift+W clear");
                rows.emplace_back("pose",
                                  "Shift+R bend   T twist   Shift+T warp");
            } else {
                rows.emplace_back("mask", "W invert   Shift+W clear   Shift+S "
                                          "smooth   Shift+M shapes");
                rows.emplace_back(
                    "filter",
                    filter_tool.armed
                        ? std::string(
                              dcc::kMeshFilterNames[static_cast<std::size_t>(
                                  filter_tool.filter)]) +
                              ": drag sideways   Shift+F next   Esc done"
                        : "Shift+F smooth, inflate, scale, sphere, relax..");
                rows.emplace_back("auto-mask",
                                  auto_mask_label() + "   (Shift+C cycles)");
                std::snprintf(
                    buffer, sizeof buffer,
                    "jitter %.0f%%  spin %.0f%%   (J, Shift+J)",
                    static_cast<double>(surface_brush.jitter * 100.F),
                    static_cast<double>(surface_brush.random_rotation *
                                        100.F));
                rows.emplace_back("scatter", buffer);
                if (surface_brush.noise > 0.F)
                    std::snprintf(
                        buffer, sizeof buffer,
                        "%.0f%%  lumps %.2f r   (Alt+J, Alt+Shift+J)",
                        static_cast<double>(surface_brush.noise * 100.F),
                        static_cast<double>(surface_brush.noise_scale));
                else
                    std::snprintf(buffer, sizeof buffer, "off   (Alt+J mud)");
                rows.emplace_back("noise", buffer);
                rows.emplace_back("pose", "Pose brush (B) marks for G/R/S");
            }
            // What the hand sculpted, which the agent's strokes leave alone.
            if (const auto marked = surface->surface().hand_count();
                marked != 0)
                rows.emplace_back("hand", format_count(marked) +
                                              " tris   Alt+M shows, "
                                              "Ctrl+Alt+M clears");
            rows.emplace_back("switch", "D back to voxels");
        } else if (sculpt_on && sculpt) {
            // The same label/value panel, because sculpt answers the same
            // questions painting does: which brush, how big, how far back can
            // I go.
            rows.emplace_back("brush", "B palette   1-8   Ctrl or V add/sub");
            // Surface sculpting is one key away and nobody finds it by
            // accident.
            rows.emplace_back(
                "mode", "D switches to surface sculpting (dynamic topology)");
            rows.emplace_back(
                "mode",
                sculpt_tool == SculptTool::brush
                    ? kSculptBrushNames[static_cast<std::size_t>(
                          sculpt_brush.mode)]
                    : kSculptToolNames[static_cast<std::size_t>(sculpt_tool)]);
            if (sculpt_tool == SculptTool::tube) {
                rows.emplace_back("tube", "stabilized path + shape preview");
                rows.emplace_back(
                    "thickness", sculpt_brush.pressure_size
                                     ? "pressure, gradual taper (0 toggles)"
                                     : "constant radius (0 toggles pressure)");
            }
            // The same tracks the paint brush gets, against each value's own
            // clamped range, so "how far up is this" is one glance in both
            // modes.
            const auto span = [](float value, float low, float high) {
                return high > low
                           ? std::clamp((value - low) / (high - low), 0.F, 1.F)
                           : 0.F;
            };
            std::snprintf(buffer, sizeof buffer, "%.2f",
                          static_cast<double>(sculpt_brush.spacing));
            add_slider(
                "spacing", buffer,
                span(sculpt_brush.spacing, 0.05F, dcc::kSculptMaxSpacing),
                kFgSecondary);
            std::snprintf(buffer, sizeof buffer, "%d tris",
                          static_cast<int>(sculpt_index_count / 3));
            rows.emplace_back("surface", buffer);
            constexpr const char *falloff_names[] = {"linear", "smoothstep",
                                                     "constant"};
            rows.emplace_back(
                "falloff", std::string(falloff_names[static_cast<std::size_t>(
                               sculpt_brush.falloff)]) +
                               "   (F cycles)");
            rows.emplace_back("symmetry", symmetry_names(sculpt_brush));
            std::snprintf(buffer, sizeof buffer, "curve %.1f  size %s",
                          static_cast<double>(sculpt_brush.pressure_gamma),
                          sculpt_brush.pressure_size ? "on" : "off");
            rows.emplace_back("pen", buffer);
            rows.emplace_back("keys",
                              "right-drag: across radius, up strength");
            rows.emplace_back("", "[/] strength   ,/. radius");
            rows.emplace_back("", ";/' spacing   X/Shift+XYZ symmetry");
            rows.emplace_back(
                "stroke",
                std::string(kSculptStrokeNames[static_cast<std::size_t>(
                    sculpt_stroke_mode)]) +
                    "   (M cycles)");
            rows.emplace_back("", "9 pen curve   0 pen sizes brush");
            rows.emplace_back(
                "tool",
                std::string(
                    kSculptToolNames[static_cast<std::size_t>(sculpt_tool)]) +
                    (sculpt_tool == SculptTool::stamp
                         ? std::string("  ") + stamp_name()
                         : std::string()) +
                    "   (T cycles)");
            rows.emplace_back(
                "",
                "stamp: 1-5 shape, drag size+turn, Ctrl cut, RMB/Esc cancel");
            rows.emplace_back(
                "", "tube: drag draws, Ctrl carves, keeps going off the mesh");
            std::snprintf(buffer, sizeof buffer, "%.4g  (%d across)",
                          static_cast<double>(sculpt_voxel_size),
                          sculpt_resolution);
            rows.emplace_back("remesh voxel", buffer);
            if (sculpt) {
                std::snprintf(
                    buffer, sizeof buffer, "%.4g%s",
                    static_cast<double>(sculpt->volume().voxel_size()),
                    show_voxel_size ? "  overlay on" : "");
                rows.emplace_back("active voxel", buffer);
            }
            rows.emplace_back("voxel view", "Ctrl+Shift+R toggles cell size");
            rows.emplace_back("density", "-/= coarser / finer");
            rows.emplace_back("undo", "C-z back   C-S-z fwd");
            rows.emplace_back("export",
                              "C-e writes " +
                                  sculpt_export_path.filename().string());
        }
        if (show_uv_islands) {
            ensure_uv_layout();
            if (uv_layout.textured_triangles == 0) {
                // The one answer that is not a number. An empty atlas and a
                // mesh with no unwrap look identical on screen, and only one
                // of them is a bug the user can do something about.
                rows.emplace_back("unwrap", "none on this mesh");
            } else {
                std::size_t open = 0;
                std::set<std::uint32_t> bordered;
                std::size_t cut_sides = 0;
                for (const auto &edge : uv_layout.edges) {
                    if (edge.seam)
                        ++cut_sides;
                    else
                        ++open;
                    bordered.insert(edge.island);
                }
                std::snprintf(buffer, sizeof buffer, "%.1f%% of the atlas",
                              static_cast<double>(uv_layout_coverage) * 100.0);
                rows.emplace_back("coverage", buffer);
                if (bordered.size() < uv_layout.islands)
                    std::snprintf(buffer, sizeof buffer,
                                  "%zu   (%zu overlapped)", uv_layout.islands,
                                  uv_layout.islands - bordered.size());
                else
                    std::snprintf(buffer, sizeof buffer, "%zu",
                                  uv_layout.islands);
                rows.emplace_back("islands", buffer);
                std::snprintf(buffer, sizeof buffer, "%zu cut   %zu open",
                              uv_seams.edges.size(), open);
                rows.emplace_back("edges", buffer);
                if (!uv_path_active)
                    rows.emplace_back("seam tool",
                                      edit_mode ? "E starts it"
                                                : "Ctrl+Alt+E starts it");
            }
        }
        // The tool's own rows say what it is doing now, not what it can do, so
        // the anchor state is readable without hunting for the green square.
        if (uv_path_active) {
            // Values are kept inside the value column's width on purpose: a
            // hint that ends in ".." is worse than a shorter hint that does
            // not.
            rows.emplace_back("anchor", uv_path_has_anchor
                                            ? "set -- green square"
                                            : "none -- click a vertex");
            std::snprintf(buffer, sizeof buffer, "%zu marked, %zu previewed",
                          uv_path_segments.size(),
                          uv_path_preview.empty()
                              ? std::size_t{0}
                              : uv_path_preview.size() - 1);
            rows.emplace_back("segments", buffer);
            rows.emplace_back("add", "LMB      erase  Ctrl+LMB");
            rows.emplace_back("undo", "Backspace");
            rows.emplace_back("finish", "RMB / Enter / Esc");
        }
        if (formwright_sdl::ticks() < paint_note_until && !paint_note.empty()) {
            // Wrapped, not clipped: the end of a message is often the part
            // that says what went wrong.
            const float note_w = hud_w - hud_value_x - hud_pad_right;
            std::string line;
            std::size_t start = 0;
            while (start < paint_note.size()) {
                auto end = paint_note.find(' ', start);
                if (end == std::string::npos)
                    end = paint_note.size();
                const auto word = paint_note.substr(start, end - start);
                const auto joined = line.empty() ? word : line + " " + word;
                if (!line.empty() && text_width(joined) > note_w) {
                    rows.push_back({"", line});
                    rows.back().kind = dcc::PanelRowKind::note;
                    line = word;
                } else {
                    line = joined;
                }
                start = end + 1;
            }
            if (!line.empty()) {
                rows.push_back({"", line});
                rows.back().kind = dcc::PanelRowKind::note;
            }
        }
        {
            // Taller than the window, the panel ran off the top, taking the
            // channel rows with it. The layer list gives way first.
            std::vector<dcc::PanelRowKind> kinds;
            std::size_t active_row = rows.size();
            for (std::size_t i = 0; i < rows.size(); ++i) {
                kinds.push_back(rows[i].kind);
                if (rows[i].kind == dcc::PanelRowKind::layer &&
                    rows[i].label == ">")
                    active_row = i;
            }
            // Below the mode tabs, not over them.
            const float top = mode_y + mode_h + 8.F;
            const auto plan = dcc::fit_panel_rows(
                kinds, active_row,
                static_cast<std::size_t>(std::max(
                    (left_stack_bottom - top - 32.F) / hud_row, 1.F)));
            if (plan.size() != rows.size() ||
                !std::ranges::all_of(plan, [](const dcc::PanelRow &r) {
                    return r.hidden == 0;
                })) {
                std::vector<HudRow> fitted;
                for (const auto &r : plan) {
                    if (r.hidden == 0) {
                        fitted.push_back(std::move(rows[r.source]));
                        continue;
                    }
                    std::snprintf(buffer, sizeof buffer, "... %zu more",
                                  r.hidden);
                    fitted.push_back({"", buffer});
                }
                rows = std::move(fitted);
            }
        }
        const auto &rl = theme.readout;
        const float hud_h = rl.title_gap + rl.margin_bottom +
                            static_cast<float>(rows.size()) * hud_row;
        // The picker is above this readout on the left, so the menu keeps its
        // normal position while the picker is open.
        // Keep the picker in the left-hand control area. When the outliner is
        // closed, move the paint readout beside an open picker so the two
        // panels do not cover each other.
        // Past the tool shelf, which docks on the same side.
        const bool shelf = workspace_shelf_shown();
        const float hud_x =
            dock_x(hud_w, shelf ? 16.F + workspace_shelf_width : 16.F,
                   static_cast<float>(width));
        const float hud_y = left_stack_bottom - hud_h;
        ui_round_rect(ui, hud_x, hud_y, hud_w, hud_h, 8.F, kElevated.r,
                      kElevated.g, kElevated.b, theme.readout.opacity, 2.F);
        // The same order as the status bar, for the same reason: this panel
        // used to title itself "UV layout" whenever the seam overlay was on,
        // which made a display toggle look like a fourth mode next to Edit and
        // Sculpt.
        const auto title =
            sculpt_on ? std::string("Sculpt")
            : paint.painting()
                ? std::string("Paint  ") +
                      scene.objects[static_cast<std::size_t>(paint.object)]
                          .name
            : edit_mode
                ? (uv_path_active ? std::string("UV Edit  |  Seam Path")
                                  : std::string("UV Edit"))
            : paint.active()  ? std::string("Object  |  Paint held")
            : show_uv_islands ? std::string("Object  |  UV overlay")
                              : std::string("Object");
        ui_text(ui, hud_x + rl.margin_left, hud_y + rl.title_top,
                clip_text(title, hud_w - 60.F, rl.title_size), kFg.r, kFg.g,
                kFg.b, 1.F, rl.title_size);
        invert_pill = {};
        if (sculpt_on) {
            // Add or subtract at a glance, in colour, and clickable: what the
            // next stroke does. A Ctrl tap, V or a click flips it.
            const bool subtract = sculpt_invert;
            const std::string label = subtract ? "-  SUBTRACT" : "+  ADD";
            const Rgb tone = subtract ? kDanger : kAccent;
            const float pill_w = text_width(label) + 24.F, pill_h = 24.F;
            const float pill_x = hud_x + hud_w - 10.F - pill_w,
                        pill_y = hud_y + 4.F;
            ui_round_rect(ui, pill_x, pill_y, pill_w, pill_h, 12.F, tone.r,
                          tone.g, tone.b, 0.95F);
            // Centred on the capitals: the baseline sits half a cap height
            // below the pill's middle (Inter's capitals are 0.727 of the em).
            const float cap = 0.727F * kUiTextPx;
            const float line_top = pill_y + pill_h * 0.5F + cap * 0.5F -
                                   static_cast<float>(kFontAscent);
            ui_text(ui, pill_x + 12.F, line_top, label, kOverlayInk.r,
                    kOverlayInk.g, kOverlayInk.b);
            invert_pill = {pill_x, pill_y, pill_w, pill_h};
        }
        // One set of column edges for the whole panel, so the figures in every
        // row -- slider values, channel values -- share an axis instead of
        // each starting wherever the text before them happened to end.
        const float number_right = hud_x + hud_w - hud_pad_right;
        const float track_right = number_right - hud_number_w;
        const float track_x = track_right - hud_track_w;
        const float chip_x = hud_x + hud_w - hud_pad_right - hud_chip_w -
                             theme.readout.swatch_inset;
        const float channel_number_right = chip_x - theme.readout.swatch_gap;
        float row_y = hud_y + rl.title_gap;
        const float ts = rl.text_size;
        std::size_t row_index = 0;
        for (const auto &row : rows) {
            if ((row_index & 1U) != 0U)
                ui_rect(ui, hud_x + std::max(rl.margin_left - 4.F, 0.F),
                        row_y - 4.F,
                        hud_w - 2.F * std::max(rl.margin_left - 4.F, 0.F),
                        hud_row, kZebra.r, kZebra.g, kZebra.b,
                        theme.readout.stripe);
            if (!row.label.empty())
                ui_text(ui, hud_x + rl.margin_left, row_y, row.label, kMuted.r,
                        kMuted.g, kMuted.b, 1.F, ts);
            if (row.channel) {
                const bool armed = channel_armed[row.channel_index];
                const bool current = paint_channel == row.channel_index;
                const auto name = kChannelShort[row.channel_index];
                ui_switch(ui, hud_x + hud_value_x, row_y + 1.F, 27.F * ts,
                          15.F * ts, armed);
                ui_text(ui, hud_x + hud_value_x + 36.F * ts, row_y, name,
                        current ? kFg.r : kFgSecondary.r,
                        current ? kFg.g : kFgSecondary.g,
                        current ? kFg.b : kFgSecondary.b, 1.F, ts);
                const auto text = clip_text(row.value, 150.F, ts);
                ui_text(ui, channel_number_right - text_width(text, ts), row_y,
                        text, kFgSecondary.r, kFgSecondary.g, kFgSecondary.b,
                        1.F, ts);
            } else if (row.amount >= 0.F) {
                // Track first, figure right-justified after it. The figure
                // never moves and the track never grows, so neither can reach
                // the other.
                const auto &look = theme.readout;
                const float th = look.track_height;
                const float ty = row_y + 10.5F - th * 0.5F;
                const float amount = std::clamp(row.amount, 0.F, 1.F);
                ui_round_rect(ui, track_x, ty, hud_track_w, th, th * 0.5F,
                              kHighlight.r, kHighlight.g, kHighlight.b, 0.5F,
                              2.F);
                ui_round_rect(ui, track_x, ty, hud_track_w * amount, th,
                              th * 0.5F, row.fill.r, row.fill.g, row.fill.b,
                              0.95F);
                // A knob at the fill's end: a bare bar reads as a progress
                // meter, and this is a value the keys move.
                ui_round_rect(
                    ui,
                    track_x + hud_track_w * amount - look.knob_width * 0.5F,
                    ty + th * 0.5F - look.knob_height * 0.5F, look.knob_width,
                    look.knob_height, look.knob_width * 0.5F, kFg.r, kFg.g,
                    kFg.b, 1.F);
                const auto text = clip_text(row.value, hud_number_w - 8.F, ts);
                ui_text(ui, number_right - text_width(text, ts), row_y, text,
                        kFg.r, kFg.g, kFg.b, 1.F, ts);
            } else {
                ui_text(ui, hud_x + hud_value_x, row_y,
                        clip_text(row.value,
                                  hud_w - hud_value_x - hud_pad_right, ts),
                        kFgSecondary.r, kFgSecondary.g, kFgSecondary.b, 1.F,
                        ts);
            }
            row_y += hud_row;
            ++row_index;
        }
        if (paint.painting()) {
            const auto tint = channel_paint_value(paint_channel);
            ui_round_rect(ui, chip_x, hud_y + rl.title_top, hud_chip_w,
                          rl.title_swatch_height, rl.swatch_round, tint.r,
                          tint.g, tint.b, 1.F);
            // Small per-channel chips make the armed/value state readable at a
            // glance without turning the HUD into a column of color codes.
            for (std::size_t c = 0; c < kChannelCount; ++c) {
                const auto value = channel_paint_value(c);
                // Centred on the row's text, then raised as the theme says.
                const float chip_y = hud_y + rl.title_gap +
                                     hud_row * static_cast<float>(c + 1U) +
                                     9.F - rl.swatch_height * 0.5F -
                                     rl.swatch_raise;
                ui_round_rect(ui, chip_x, chip_y, hud_chip_w, rl.swatch_height,
                              rl.swatch_round, value.r, value.g, value.b,
                              channel_armed[c] ? 1.F : rl.swatch_dim);
                if (channel_armed[c] && rl.armed_mark > 0.F)
                    ui_rect(ui, chip_x - rl.armed_mark, chip_y - 1.F,
                            rl.armed_mark, rl.swatch_height + 2.F, kAccent.r,
                            kAccent.g, kAccent.b, 1.F);
            }
        }
    }
    // The colour picker. A hue strip and a saturation/value square for the two
    // colour channels; for roughness, metallic and height a wheel would be
    // meaningless, so those get one 0..1 track and a number instead, and the
    // normal channel keeps its tilt ramp rather than pretending to be a
    // colour.
    draw_workspace(ui, width, height);
    if ((sculpt_on && sculpt_brush_menu) ||
        (lookdev_open &&
         lookdev_element == static_cast<int>(LookdevElement::palette))) {
        constexpr float menu_y = 120.F;
        constexpr float row_h = 34.F;
        const int palette_count =
            surface_mode ? static_cast<int>(dcc::kSurfaceBrushCount)
                         : static_cast<int>(dcc::kSculptBrushModeCount);
        const float menu_w = dcc::kPaletteColumnWidth *
                             static_cast<float>(dcc::sculpt_palette_columns(
                                 surface_mode, palette_count));
        const float menu_x = dock_x(menu_w, 16.F, static_cast<float>(width));
        const int palette_rows =
            surface_mode ? dcc::kPaletteColumnRows : palette_count;
        const float menu_h =
            48.F + row_h * static_cast<float>(palette_rows) + 24.F;
        ui_glass_quad(ui, menu_x, menu_y, menu_w, menu_h, 10.F, kSurface.r,
                      kSurface.g, kSurface.b, theme.palette.opacity);
        ui_text(ui, menu_x + 18.F, menu_y + 14.F,
                surface_mode ? "Surface brushes" : "Sculpt brushes", kFg.r,
                kFg.g, kFg.b);
        for (int i = 0; i < palette_count; ++i) {
            const int column = surface_mode ? i / dcc::kPaletteColumnRows : 0;
            const int row = surface_mode ? i % dcc::kPaletteColumnRows : i;
            const float column_x = menu_x + static_cast<float>(column) * 280.F;
            const float y = menu_y + 48.F + static_cast<float>(row) * row_h;
            const bool active = surface_mode
                                    ? static_cast<int>(surface_brush.mode) == i
                                    : static_cast<int>(sculpt_brush.mode) == i;
            if (active)
                ui_round_rect(ui, column_x + 10.F, y - 5.F, 260.F, row_h - 2.F,
                              6.F, kHighlight.r, kHighlight.g, kHighlight.b,
                              (theme.palette.highlight) * 0.5F, 2.F);
            const IconRect icon =
                surface_mode ? kIconSurfaceBrush[i] : kIconVoxelBrush[i];
            const auto label_c = active ? kFg : kFgSecondary;
            const float icon_px = theme.palette.icon_size;
            // Icon and name both centre on the highlight's middle.
            const float middle = y - 5.F + (row_h - 2.F) * 0.5F;
            ui_icon(ui, column_x + 27.F - icon_px * 0.5F,
                    middle - icon_px * 0.5F + theme.palette.icon_nudge,
                    icon_px, icon, Rgb{1.F, 1.F, 1.F});
            ui_text(ui, column_x + 44.F,
                    text_top_centred(middle) + theme.palette.text_nudge,
                    (i < 8 ? std::to_string(i + 1) : std::string(" ")) + "  " +
                        (surface_mode ? dcc::kSurfaceBrushNames[i]
                                      : kSculptBrushNames[i]),
                    label_c.r, label_c.g, label_c.b);
        }
        ui_text(ui, menu_x + 18.F, menu_y + menu_h - 24.F,
                "click or press 1-8   B closes", kMuted.r, kMuted.g, kMuted.b);
    }
    // Adjust last operation. Placed top-right, opposite the sculpt brush
    // palette, so it never sits on top of the readout panel it complements.
    // With Properties on screen its Data tab holds these instead.
    if (adjust_open && !properties_on_screen && adjust_object >= 0 &&
        adjust_object < static_cast<int>(scene.objects.size())) {
        const auto fields = dcc::primitive_fields(adjust_kind);
        constexpr float panel_w = 372.F;
        constexpr float row_h = 32.F;
        const float panel_x = dock_x(panel_w, 16.F, static_cast<float>(width));
        constexpr float panel_y = 120.F;
        const float adjust_h =
            58.F + static_cast<float>(fields.size()) * row_h + 34.F;
        ui_glass_quad(ui, panel_x, panel_y, panel_w, adjust_h, 10.F,
                      kSurface.r, kSurface.g, kSurface.b, 0.5F);
        ui_text(ui, panel_x + 18.F, panel_y + 14.F,
                std::string("Adjust ") + dcc::primitive_name(adjust_kind),
                kFg.r, kFg.g, kFg.b);
        // Same column rule as the paint sliders: track of fixed width, figure
        // right-justified against the panel edge, both measured from that
        // edge.
        constexpr float number_w = 62.F;
        constexpr float track_w = 110.F;
        const float number_right = panel_x + panel_w - 16.F;
        const float track_x = number_right - number_w - track_w;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            const auto &field = fields[i];
            const float row_y = panel_y + 52.F + static_cast<float>(i) * row_h;
            const bool active = static_cast<int>(i) == adjust_field;
            if (active)
                ui_round_rect(ui, panel_x + 10.F, row_y - 6.F, panel_w - 20.F,
                              row_h - 4.F, 6.F, kHighlight.r, kHighlight.g,
                              kHighlight.b, 0.5F, 2.F);
            ui_text(ui, panel_x + 20.F, row_y,
                    clip_text(field.name, track_x - panel_x - 28.F),
                    active ? kFg.r : kMuted.r, active ? kFg.g : kMuted.g,
                    active ? kFg.b : kMuted.b);
            char value[32];
            float amount = 0.F;
            if (field.real != nullptr) {
                const float v = adjust_params.*(field.real);
                std::snprintf(value, sizeof value, "%.3g",
                              static_cast<double>(v));
                // Log position, because these ranges span four decades and a
                // linear track would pin every useful value against the left
                // stop.
                amount = std::log(std::max(v, field.low) / field.low) /
                         std::log(field.high / field.low);
            } else {
                const auto v = adjust_params.*(field.integer);
                std::snprintf(value, sizeof value, "%u", v);
                amount = (static_cast<float>(v) - field.low) /
                         (field.high - field.low);
            }
            const float ty = row_y + 8.F;
            amount = std::clamp(amount, 0.F, 1.F);
            // A field being typed shows the text, not the track: the track
            // would still be showing the old value and reads as though nothing
            // changed.
            if (active && adjust_typing) {
                const auto typed = adjust_entry + "_";
                ui_rect(ui, track_x, row_y - 3.F, track_w + number_w, 22.F,
                        kCanvas.r, kCanvas.g, kCanvas.b, 0.5F, 2.F);
                ui_text(ui, number_right - text_width(typed), row_y, typed,
                        kAccent.r, kAccent.g, kAccent.b);
            } else {
                ui_rect(ui, track_x, ty, track_w, 5.F, kHighlight.r,
                        kHighlight.g, kHighlight.b, 0.5F, 2.F);
                ui_rect(ui, track_x, ty, track_w * amount, 5.F, kAccent.r,
                        kAccent.g, kAccent.b, 0.95F);
                ui_rect(ui, track_x + track_w * amount - 1.5F, ty - 4.F, 3.F,
                        13.F, kFg.r, kFg.g, kFg.b, 1.F);
                ui_text(ui, number_right - text_width(value), row_y, value,
                        kFg.r, kFg.g, kFg.b);
            }
        }
        ui_text(ui, panel_x + 18.F, panel_y + adjust_h - 24.F,
                adjust_typing
                    ? "type a value   Enter commits   Esc cancels"
                    // Every nudge is already applied, so there is nothing
                    // to confirm -- but the panel never said how to leave
                    // it, which reads as a dialog waiting for an OK.
                    : "j k field   , . nudge   Enter types   F9 done",
                kMuted.r, kMuted.g, kMuted.b);
    }
    // The Data tab in Properties holds these when Properties is on screen.
    if (!properties_on_screen)
        draw_fixture_panel(ui, width);
    draw_browser(ui);
    draw_stamp_browser(ui);
    draw_alpha_browser(ui);
    draw_material_library(ui);
    if (picker_available() && picker_open) {
        const auto box = current_picker_layout();
        ui_round_rect(ui, box.x, box.y, box.w, box.h, 8.F, kElevated.r,
                      kElevated.g, kElevated.b, 0.78F, 2.F);
        const auto current = channel_paint_value(paint_channel);
        ui_text(ui, box.x + 14.F, box.y + 8.F,
                clip_text(kChannelNames[paint_channel], box.w - 70.F), kFg.r,
                kFg.g, kFg.b);
        ui_rect(ui, box.x + box.w - 44.F, box.y + 8.F, 30.F, 15.F, current.r,
                current.g, current.b, 1.F);
        if (box.color) {
            const auto hsv = channel_hsv[paint_channel];
            const auto pure = dcc::hsv_to_rgb({hsv.h, 1.F, 1.F});
            ui_sv_square(ui, box.square_x, box.square_y, box.square_size,
                         {pure.r, pure.g, pure.b});
            ui_hue_strip(ui, box.hue_x, box.square_y, box.hue_w,
                         box.square_size);
            // A dark ring reads on the pale corner of the square and a light
            // one on the rest, so the handle never disappears into the colour
            // it names.
            const float handle_x =
                dcc::slider_position(hsv.s, box.square_x, box.square_size);
            const float handle_y = dcc::slider_position(
                1.F - hsv.v, box.square_y, box.square_size);
            ui_ring(ui, handle_x, handle_y, 6.F, 1.8F,
                    (hsv.v > 0.6F && hsv.s < 0.55F) ? kCanvas : kFg, 0.95F);
            const float hue_y = dcc::slider_position(
                hsv.h / 360.F, box.square_y, box.square_size);
            ui_rect(ui, box.hue_x - 3.F, hue_y - 1.5F, box.hue_w + 6.F, 3.F,
                    kFg.r, kFg.g, kFg.b, 0.95F);
            // H, S and V as rows: each track shows what moving it would do
            // to this colour, the handle where it stands, and its number --
            // the one being typed, when it is.
            const auto rgb = [](dcc::ColorHsv c) {
                const auto o = dcc::hsv_to_rgb(c);
                return Rgb{o.r, o.g, o.b};
            };
            constexpr const char *kLabels[3]{"H", "S", "V"};
            for (int k = 0; k < 3; ++k) {
                const float row_y =
                    box.hsv_y + static_cast<float>(k) * box.hsv_pitch;
                ui_text(ui, box.hsv_label_x, row_y, kLabels[k], kFgSecondary.r,
                        kFgSecondary.g, kFgSecondary.b, 1.F, 0.85F);
                const float sx = box.hsv_slider_x, sw = box.hsv_slider_w;
                if (k == 0) {
                    // Six spans, the hue strip laid on its side.
                    const float step = sw / 6.F;
                    for (int i = 0; i < 6; ++i) {
                        const auto a =
                            rgb({static_cast<float>(i) * 60.F, hsv.s, hsv.v});
                        const auto b = rgb(
                            {static_cast<float>(i + 1) * 60.F, hsv.s, hsv.v});
                        ui_grad_quad(ui, sx + static_cast<float>(i) * step,
                                     row_y, step, box.hsv_row_h, a, b, b, a);
                    }
                } else {
                    auto from = hsv, to = hsv;
                    if (k == 1) {
                        from.s = 0.F;
                        to.s = 1.F;
                    } else {
                        from.v = 0.F;
                        to.v = 1.F;
                    }
                    const auto a = rgb(from), b = rgb(to);
                    ui_grad_quad(ui, sx, row_y, sw, box.hsv_row_h, a, b, b, a);
                }
                const float f =
                    k == 0 ? hsv.h / 360.F : (k == 1 ? hsv.s : hsv.v);
                const float hx = dcc::slider_position(f, sx, sw);
                ui_rect(ui, hx - 1.5F, row_y - 3.F, 3.F, box.hsv_row_h + 6.F,
                        kFg.r, kFg.g, kFg.b, 0.95F);
                const bool typing_here =
                    picker_typing && picker_entry_target == k + 1;
                char number[16];
                if (k == 0)
                    std::snprintf(number, sizeof number, "%d",
                                  static_cast<int>(std::lround(hsv.h)) % 360);
                else
                    std::snprintf(number, sizeof number, "%d%%",
                                  static_cast<int>(std::lround(f * 100.F)));
                ui_rect(ui, box.hsv_value_x, row_y - 2.F, box.hsv_value_w,
                        box.hsv_row_h + 4.F, kHighlight.r, kHighlight.g,
                        kHighlight.b, typing_here ? 0.48F : 0.22F, 2.F);
                ui_text(ui, box.hsv_value_x + 6.F, row_y,
                        typing_here ? picker_entry + "_" : std::string(number),
                        typing_here ? kAccent.r : kFgSecondary.r,
                        typing_here ? kAccent.g : kFgSecondary.g,
                        typing_here ? kAccent.b : kFgSecondary.b, 1.F, 0.85F);
            }
        } else {
            const auto low = channel_paint_rgb(paint_channel, {}, 0.F);
            const auto high = channel_paint_rgb(paint_channel, {}, 1.F);
            ui_grad_quad(ui, box.track_x, box.track_y, box.track_w,
                         box.track_h, low, high, high, low);
            const float handle_x = dcc::slider_position(
                channel_scalar[paint_channel], box.track_x, box.track_w);
            ui_rect(ui, handle_x - 1.5F, box.track_y - 3.F, 3.F,
                    box.track_h + 6.F, kFg.r, kFg.g, kFg.b, 0.95F);
        }
        // The eight presets stay, as quick picks under whichever widget is
        // showing.
        for (std::size_t i = 0; i < kPaintSwatchCount; ++i) {
            const float sx =
                box.swatch_x +
                static_cast<float>(i) * (box.swatch_w + box.swatch_gap);
            const auto preset =
                channel_is_color(paint_channel)
                    ? kPaintSwatches[i]
                    : channel_paint_rgb(paint_channel, {}, swatch_ramp(i));
            ui_rect(ui, sx - 1.F, box.swatch_y - 1.F, box.swatch_w + 2.F,
                    box.swatch_h + 2.F, kMuted.r, kMuted.g, kMuted.b, 0.45F);
            ui_rect(ui, sx, box.swatch_y, box.swatch_w, box.swatch_h, preset.r,
                    preset.g, preset.b, 1.F);
            if (i == paint_swatch)
                ui_rect(ui, sx, box.swatch_y + box.swatch_h, box.swatch_w, 2.F,
                        kAccent.r, kAccent.g, kAccent.b, 1.F);
        }
        const bool typing_field = picker_typing && picker_entry_target == 0;
        const auto field = typing_field ? picker_entry + "_"
                                        : channel_value_text(paint_channel);
        ui_rect(ui, box.x + 14.F, box.field_y, box.w - 28.F, 20.F,
                kHighlight.r, kHighlight.g, kHighlight.b,
                (typing_field ? 0.95F : 0.55F) * 0.5F, 2.F);
        ui_text(ui, box.x + 20.F, box.field_y + 2.F,
                clip_text(field, box.w - 40.F),
                typing_field ? kAccent.r : kFgSecondary.r,
                typing_field ? kAccent.g : kFgSecondary.g,
                typing_field ? kAccent.b : kFgSecondary.b);
        ui_text(ui, box.x + 14.F, box.hint_y,
                clip_text(box.color ? "Click a number to type"
                                    : "Drag to pick   Enter: type 0-1",
                          box.w - 28.F, 0.8F),
                kMuted.r, kMuted.g, kMuted.b, 1.F, 0.8F);
    }
    if (console_open && console_kind == 5) {
        draw_render_settings(ui, width, height);
    } else if (console_open) {
        float cx{}, cy{}, cw{}, ch{};
        console_rect(cx, cy, cw, ch);
        ui_rect(ui, 0, 0, static_cast<float>(width), panel_h, 0.F, 0.F, 0.F,
                0.45F);
        ui_glass_quad(ui, cx, cy, cw, ch, 10.F, kSurface.r, kSurface.g,
                      kSurface.b, 0.5F);
        const char *title =
            console_kind == 1   ? "Shading"
            : console_kind == 2 ? "Paint Channel"
            : console_kind == 3
                ? (console_link ? "Link to Collection" : "Move to Collection")
            : console_kind == 4 ? "Delete"
            : console_page == 1 ? "Add Mesh"
                                : "Add";
        ui_text(ui, cx + 20.F, cy + 16.F, title, kFg.r, kFg.g, kFg.b);
        // A vector rather than an array sized by the channel count: the mesh
        // page lists nine primitives and that array held six.
        std::vector<std::string> items;
        const int nitem = console_nitem();
        if (console_kind == 1) {
            items = {"1  Wireframe", "2  Solid", "3  Material Preview",
                     "4  Render Preview", "5  Path Traced"};
        } else if (console_kind == 2) {
            for (std::size_t c = 0; c < kChannelCount; ++c)
                items.push_back(std::to_string(c + 1) + "  " +
                                kChannelNames[c]);
        } else if (console_kind == 3) {
            items.push_back("Scene Root");
            const auto collections = collection_indices();
            for (std::size_t c = 0; c < collections.size(); ++c)
                items.push_back(
                    scene.objects[static_cast<std::size_t>(collections[c])]
                        .name);
            items.push_back("New Collection");
        } else if (console_kind == 4) {
            items = {"Delete", "Cancel"};
        } else if (console_page == 0) {
            items = {"Mesh", "Empty", "Collection", "Light", "Camera"};
        } else if (console_page == 1) {
            for (int k = 0; k < static_cast<int>(dcc::PrimitiveKind::count);
                 ++k)
                items.push_back(
                    dcc::primitive_name(static_cast<dcc::PrimitiveKind>(k)));
        } else {
            items.push_back(console_note.empty()
                                ? "Done  (Enter for another add)"
                                : console_note);
        }
        if (console_kind == 4 && !console_note.empty())
            ui_text(ui, cx + 20.F, cy + 44.F,
                    clip_text(console_note, cw - 40.F, 0.9F), kFgSecondary.r,
                    kFgSecondary.g, kFgSecondary.b, 1.F, 0.9F);
        for (int i = 0; i < nitem && i < static_cast<int>(items.size()); ++i) {
            const float iy = cy + 56.F + static_cast<float>(i) * 36.F +
                             (console_kind == 4 ? 20.F : 0.F);
            if (i == console_sel)
                ui_round_rect(ui, cx + 12.F, iy - 6.F, cw - 24.F, 32.F, 6.F,
                              kHighlight.r, kHighlight.g, kHighlight.b, 0.5F,
                              2.F);
            // The destructive choice is the only red text in this console, so
            // it cannot be confirmed by muscle memory alone.
            const bool danger = console_kind == 4 && i == 0;
            const Rgb tint =
                danger ? kDanger : (i == console_sel ? kFg : kFgSecondary);
            float text_x = cx + 24.F;
            if (console_kind == 2 && i < static_cast<int>(kChannelCount)) {
                ui_icon(ui, cx + 16.F, iy - 2.F, 22.F,
                        kIconPaintChannel[channel_icon_index(
                            static_cast<std::size_t>(i))],
                        tint);
                text_x = cx + 44.F;
            }
            ui_text(ui, text_x, iy,
                    clip_text(items[static_cast<std::size_t>(i)],
                              cw - (text_x - cx) - 24.F),
                    tint.r, tint.g, tint.b);
        }
        ui_text(ui, cx + 20.F, cy + ch - 32.F,
                console_kind == 2   ? "j k  1-7  Enter  Esc"
                : console_kind == 3 ? "j k  Enter  Esc"
                : console_kind == 4 ? "j k  Enter confirms   Esc cancels"
                : console_page == 1 || console_page == 3
                    ? "j k  Enter adds   Esc backs out"
                    : "j k  Enter  Esc",
                kMuted.r, kMuted.g, kMuted.b);
    }
    if (command_palette.open) {
        const auto hits = dcc::filter_viewport_commands(
            dcc::viewport_command_catalog(command_palette_mode()),
            command_palette.query);
        const int shown = std::min(12, static_cast<int>(hits.size()));
        const int selected =
            hits.empty() ? 0
                         : std::clamp(command_palette.selection, 0,
                                      static_cast<int>(hits.size()) - 1);
        command_palette.selection = selected;
        float cw = 520.F;
        float ch = 88.F + static_cast<float>(std::max(shown, 1)) * 28.F + 36.F;
        float cx = (static_cast<float>(width) - cw) * 0.5F;
        float cy = 72.F;
        ui_rect(ui, 0, 0, static_cast<float>(width), panel_h, 0.F, 0.F, 0.F,
                0.35F);
        ui_glass_quad(ui, cx, cy, cw, ch, 10.F, kSurface.r, kSurface.g,
                      kSurface.b, 0.5F);
        ui_text(ui, cx + 20.F, cy + 14.F, "Command", kFg.r, kFg.g, kFg.b);
        const auto typed = command_palette.query + "_";
        ui_rect(ui, cx + 16.F, cy + 40.F, cw - 32.F, 24.F, kCanvas.r,
                kCanvas.g, kCanvas.b, 0.5F, 2.F);
        ui_text(ui, cx + 22.F, cy + 42.F, clip_text(typed, cw - 48.F),
                kAccent.r, kAccent.g, kAccent.b);
        if (hits.empty()) {
            ui_text(ui, cx + 22.F, cy + 78.F, "No matching command", kMuted.r,
                    kMuted.g, kMuted.b);
        } else {
            const int first = std::max(0, selected - shown + 1);
            for (int i = 0; i < shown; ++i) {
                const auto index = first + i;
                if (index >= static_cast<int>(hits.size()))
                    break;
                const auto &hit = hits[static_cast<std::size_t>(index)];
                const float iy = cy + 76.F + static_cast<float>(i) * 28.F;
                if (index == selected)
                    ui_round_rect(ui, cx + 12.F, iy - 4.F, cw - 24.F, 26.F,
                                  6.F, kHighlight.r, kHighlight.g,
                                  kHighlight.b, 0.5F, 2.F);
                ui_text(ui, cx + 22.F, iy, clip_text(hit.name, cw - 140.F),
                        kFg.r, kFg.g, kFg.b);
                ui_text(ui, cx + cw - 110.F, iy,
                        clip_text(hit.key, 90.F, 0.85F, kMonoGlyphs), kMuted.r,
                        kMuted.g, kMuted.b, 1.F, 0.85F, kMonoGlyphs);
            }
        }
        ui_text(ui, cx + 20.F, cy + ch - 28.F,
                "Ctrl+P  type to filter   Enter runs   Esc closes", kMuted.r,
                kMuted.g, kMuted.b);
    }
    if ((sculpt_on ||
         (paint.painting() && paint_image_enabled && paint_profile_stencil)) &&
        sculpt_stencil.visible && !sculpt_stencil.empty()) {
        const float aspect =
            sculpt_stencil.height > 0
                ? static_cast<float>(sculpt_stencil.width) /
                      static_cast<float>(sculpt_stencil.height)
                : 1.F;
        const float hx = 0.5F * sculpt_stencil.scale;
        const float hy = paint.painting() && paint_stencil_height > 0.F
                             ? 0.5F * paint_stencil_height
                             : 0.5F * sculpt_stencil.scale / aspect;
        const float c = std::cos(sculpt_stencil.rotation);
        const float s = std::sin(sculpt_stencil.rotation);
        float px[4], py[4];
        const float rx[4] = {-hx, hx, hx, -hx};
        const float ry[4] = {-hy, -hy, hy, hy};
        for (int i = 0; i < 4; ++i) {
            const float ratio = paint.painting()
                                    ? float(width) / float(std::max(height, 1))
                                    : 1.F;
            const float dx = rx[i] * c - ry[i] * s / ratio;
            const float dy = rx[i] * s * ratio + ry[i] * c;
            const float u = sculpt_stencil.center_x + dx;
            const float v = sculpt_stencil.center_y + dy;
            px[i] = u * static_cast<float>(width);
            py[i] = (1.F - v) * static_cast<float>(height);
        }
        // The image itself is drawn on the surface it paints
        // (draw_stencil_overlay); here, its frame and handles.
        for (int i = 0; i < 4; ++i)
            ui_line(ui, px[i], py[i], px[(i + 1) % 4], py[(i + 1) % 4], 1.5F,
                    kAccent.r, kAccent.g, kAccent.b, 0.8F);
        for (int i = 0; i < 4; ++i)
            ui_rect(ui, px[i] - 4.F, py[i] - 4.F, 8.F, 8.F, kAccent.r,
                    kAccent.g, kAccent.b, 0.85F);
        const float cx = sculpt_stencil.center_x * static_cast<float>(width);
        const float cy =
            (1.F - sculpt_stencil.center_y) * static_cast<float>(height);
        ui_rect(ui, cx - 6.F, cy - 1.F, 12.F, 2.F, kAccent.r, kAccent.g,
                kAccent.b, 0.85F);
        ui_rect(ui, cx - 1.F, cy - 6.F, 2.F, 12.F, kAccent.r, kAccent.g,
                kAccent.b, 0.85F);
    }
    {
        static std::uint32_t usage_tick = 0, prev_ticks = 0;
        static std::uint64_t ram_bytes = 0, ram_total = 0, gpu_used = 0,
                             gpu_budget = 0;
        static float fps = 0.F;
        const auto now = formwright_sdl::ticks();
        // Idle, the loop waits up to 100 ms a frame on purpose
        // (viewport.cpp): the status bar says so rather than showing a rate
        // sinking to 10, and the count starts afresh on waking.
        const bool idle = quiet_frames > 30;
        if (idle) {
            fps = 0.F;
            prev_ticks = 0;
        }
        if (prev_ticks != 0) {
            const auto dt = now - prev_ticks;
            if (dt > 0) {
                const float inst = 1000.F / static_cast<float>(dt);
                fps = fps < 1.F ? inst : fps * 0.9F + inst * 0.1F;
            }
        }
        if (!idle)
            prev_ticks = now;
        if (usage_tick == 0 || now - usage_tick >= 250) {
            usage_tick = now;
            ram_bytes = process_ram_bytes();
            ram_total = system_ram_bytes();
#if defined(_WIN32)
            query_gpu_memory(gpu_adapter, gpu_used, gpu_budget);
#endif
        }
        // Panels stack from the lower edges of their respective control
        // columns. Keeping this budget explicit prevents the transform
        // inspector from covering the main HUD when it is active.
        float right_stack_y = kWorkspacePanelTop + 12.F;
        // Transform / bounds inspector, anchored lower-left with the other
        // interaction readouts.
        if (have_cursor && !sculpt_on &&
            (show_bounds || show_remesh_guide || xf != Xf::none)) {
            auto num = [](float value, int decimals = 3) {
                // A value that rounds to zero is shown unsigned: "-0.000"
                // reads as a sign error.
                if (std::abs(value) <
                    0.5F * std::pow(10.F, static_cast<float>(-decimals)))
                    value = 0.F;
                char buffer[48];
                std::snprintf(buffer, sizeof buffer, "%.*f", decimals,
                              static_cast<double>(value));
                return std::string(buffer);
            };
            auto triple = [&](dcc::Vec3 v, int decimals = 3) {
                return num(v.x, decimals) + "  " + num(v.y, decimals) + "  " +
                       num(v.z, decimals);
            };
            const auto &frame = object_frames[cursor_index];
            const auto &transform = object_xform[cursor_index];
            // A row is a label and either three values in X/Y/Z columns or
            // one line of text. During a gesture only what it changes is
            // shown; the full table and the remesh figures are for when
            // their toggles are on and nothing is moving.
            struct Row {
                std::string label;
                std::array<std::string, 3> xyz{};
                std::string text;
                Rgb ink = kFgSecondary;
            };
            struct Section {
                std::string title;
                std::vector<Row> rows;
            };
            std::vector<Section> sections;
            std::string heading, hint;
            const auto columns = [&](dcc::Vec3 v, int decimals,
                                     const char *unit = "") {
                return std::array<std::string, 3>{num(v.x, decimals) + unit,
                                                  num(v.y, decimals) + unit,
                                                  num(v.z, decimals) + unit};
            };
            // All shown in Blender's Z-up frame.
            const auto location = shown_from_stored(transform.translation);
            const auto turned = shown_rotation(cursor_index);
            const dcc::Vec3 rotation{turned.x * 57.29578F,
                                     turned.y * 57.29578F,
                                     turned.z * 57.29578F};
            const dcc::Vec3 scaled{transform.scale.x, transform.scale.z,
                                   transform.scale.y};
            dcc::Vec3 size{};
            if (frame.has_bounds) {
                // The edit scales the resting bounds; report what the object
                // measures now.
                const auto base = sub(frame.hi, frame.lo);
                size = {base.x * std::fabs(transform.scale.x),
                        base.z * std::fabs(transform.scale.z),
                        base.y * std::fabs(transform.scale.y)};
            }
            const char *kAxisLabel[3]{"X", "Y", "Z"};
            dcc::RemeshEstimate cost{};
            if (xf != Xf::none) {
                heading = xf == Xf::grab     ? "Move"
                          : xf == Xf::rotate ? "Rotate"
                                             : "Scale";
                if (xf_axis >= 0)
                    heading += std::string("  ") +
                               kAxisLabel[static_cast<std::size_t>(xf_axis)] +
                               (xf == Xf::scale ? ""
                                : xf_local      ? " local"
                                                : " global");
                else if (xf_plane >= 0) {
                    heading += "  ";
                    for (int a = 0; a < 3; ++a)
                        if (a != xf_plane)
                            heading += kAxisLabel[a];
                } else if (xf == Xf::rotate)
                    heading += "  view";
                if (!xf_numeric.empty())
                    heading += "  [" + xf_numeric + "]";
                Section moving_rows;
                if (xf == Xf::grab) {
                    moving_rows.rows.push_back(
                        {"Location", columns(location, 3)});
                    moving_rows.rows.push_back(
                        {"Moved",
                         columns(sub(location,
                                     shown_from_stored(xf_start.translation)),
                                 3)});
                } else if (xf == Xf::rotate) {
                    moving_rows.rows.push_back(
                        {"Rotation", columns(rotation, 1)});
                } else {
                    moving_rows.rows.push_back({"Scale", columns(scaled, 3)});
                    if (frame.has_bounds)
                        moving_rows.rows.push_back({"Size", columns(size, 3)});
                }
                sections.push_back(std::move(moving_rows));
                // Only the keys this gesture takes.
                if (xf == Xf::grab && snap_surface)
                    hint = snap_align_normal
                               ? "Onto surfaces (F), on the normal (N)"
                               : "Onto surfaces (F), upright (N)";
                else if (xf_snapping())
                    hint = xf == Xf::rotate ? "Degrees; snapping to 15 (Tab "
                                              "or Ctrl frees)"
                                            : "Snapping (Tab or Ctrl frees)";
                else
                    hint = xf == Xf::grab ? "Ctrl snaps, Tab keeps it on, F "
                                            "lands on surfaces"
                           : xf == Xf::rotate
                               ? "Degrees; Ctrl snaps to 15, Tab keeps it on"
                               : "Ctrl snaps to tenths, Tab keeps it on";
            } else {
                heading = scene.objects[cursor_index].name;
                if (show_bounds) {
                    Section table;
                    if (frame.has_bounds) {
                        table.rows.push_back({"Size", columns(size, 3)});
                        table.rows.push_back(
                            {"Center",
                             columns(shown_from_stored(add(
                                         frame.center, transform.translation)),
                                     3)});
                    }
                    table.rows.push_back({"Location", columns(location, 3)});
                    table.rows.push_back({"Rotation", columns(rotation, 1)});
                    table.rows.push_back({"Scale", columns(scaled, 3)});
                    sections.push_back(std::move(table));
                }
                // Voxel-remesh cost of the object at its current size.
                if (show_remesh_guide && frame.has_bounds) {
                    const auto local = sub(frame.hi, frame.lo);
                    const float local_dims[3]{local.x, local.y, local.z};
                    cost = dcc::estimate_remesh(local_dims, remesh_voxel);
                }
                if (cost.valid) {
                    Section remesh;
                    remesh.title = "Voxel remesh";
                    remesh.rows.push_back(
                        {"Voxel", {}, num(remesh_voxel, 3) + " local units"});
                    const auto &m = object_model[cursor_index].m;
                    const auto axis_length = [&](int axis) {
                        const auto j = static_cast<std::size_t>(axis) * 4;
                        return remesh_voxel *
                               std::sqrt(m[j] * m[j] + m[j + 1] * m[j + 1] +
                                         m[j + 2] * m[j + 2]);
                    };
                    remesh.rows.push_back(
                        {"World cell", columns({axis_length(0), axis_length(2),
                                                axis_length(1)},
                                               3)});
                    remesh.rows.push_back(
                        {"Cells",
                         {},
                         format_count(cost.longest_axis_cells) +
                             " on the long side, " +
                             format_count(cost.bounding_cells) + " in all"});
                    const auto advice =
                        remesh_advice_for(sub(frame.hi, frame.lo));
                    remesh.rows.push_back({"",
                                           {},
                                           dcc::remesh_advice_text(advice),
                                           remesh_advice_ink(advice)});
                    sections.push_back(std::move(remesh));
                    hint = "Ctrl+Alt+R remeshes; [ and ] change the voxel";
                }
            }
            // Fixed columns: a label, then X, Y and Z right-aligned so their
            // digits line up, each clipped to its own width.
            constexpr float kPad = 14.F, kLabelW = 92.F, kColW = 86.F;
            constexpr float kLineH = 24.F, kHeadH = 32.F, kAxisH = 20.F;
            constexpr float kTitleH = 26.F, kHintH = 24.F;
            constexpr float kValue = 0.9F, kLabel = 0.8F, kSmall = 0.72F;
            const float pw = kPad * 2.F + kLabelW + kColW * 3.F;
            bool any_xyz = false;
            float ph = kHeadH + 6.F;
            for (std::size_t i = 0; i < sections.size(); ++i) {
                if (!sections[i].title.empty())
                    ph += kTitleH + (i > 0 ? 6.F : 0.F);
                for (const auto &row : sections[i].rows) {
                    ph += kLineH;
                    any_xyz = any_xyz || row.text.empty();
                }
            }
            if (any_xyz)
                ph += kAxisH;
            if (!hint.empty())
                ph += kHintH;
            const float px = dock_x(pw, 16.F, static_cast<float>(width));
            const float py = left_stack_bottom - ph;
            left_stack_bottom = py - 12.F;
            ui_round_rect(ui, px, py, pw, ph, 8.F, kElevated.r, kElevated.g,
                          kElevated.b, 0.84F, 2.F);
            ui_text(ui, px + kPad, text_top_centred(py + kHeadH * 0.5F + 2.F),
                    clip_text(heading, pw - kPad * 2.F), kFg.r, kFg.g, kFg.b,
                    1.F, 1.F);
            float y = py + kHeadH + 2.F;
            const float col0 = px + kPad + kLabelW;
            const auto column_right = [&](int c) {
                return col0 + kColW * static_cast<float>(c + 1) - 6.F;
            };
            const auto mono_top = [&](float top, float h, float scale) {
                return top +
                       (h - static_cast<float>(kMonoLine) * scale) * 0.5F;
            };
            if (any_xyz) {
                const Rgb axis_ink[3]{theme.gizmo.x, theme.gizmo.y,
                                      theme.gizmo.z};
                for (int c = 0; c < 3; ++c) {
                    const std::string letter = kAxisLabel[c];
                    const auto &ink = axis_ink[c];
                    ui_text(ui, column_right(c) - text_width(letter, kSmall),
                            text_top_centred(y + kAxisH * 0.5F, kSmall),
                            letter, ink.r, ink.g, ink.b, 1.F, kSmall);
                }
                y += kAxisH;
            }
            for (std::size_t i = 0; i < sections.size(); ++i) {
                const auto &section = sections[i];
                if (!section.title.empty()) {
                    if (i > 0) {
                        ui_rect(ui, px + kPad, y + 3.F, pw - kPad * 2.F, 1.F,
                                kBorder.r, kBorder.g, kBorder.b, 0.6F);
                        y += 6.F;
                    }
                    ui_text(ui, px + kPad,
                            text_top_centred(y + kTitleH * 0.5F, kSmall),
                            section.title, kFg.r, kFg.g, kFg.b, 1.F, kSmall);
                    y += kTitleH;
                }
                for (const auto &row : section.rows) {
                    const float mid = y + kLineH * 0.5F;
                    ui_text(ui, px + kPad, text_top_centred(mid, kLabel),
                            clip_text(row.label, kLabelW - 8.F, kLabel),
                            kMuted.r, kMuted.g, kMuted.b, 1.F, kLabel);
                    if (row.text.empty()) {
                        for (int c = 0; c < 3; ++c) {
                            const auto shown =
                                clip_text(row.xyz[static_cast<std::size_t>(c)],
                                          kColW - 8.F, kValue, kMonoGlyphs);
                            ui_text(ui,
                                    column_right(c) -
                                        text_width(shown, kValue, kMonoGlyphs),
                                    mono_top(y, kLineH, kValue), shown,
                                    row.ink.r, row.ink.g, row.ink.b, 1.F,
                                    kValue, kMonoGlyphs);
                        }
                    } else {
                        const float left =
                            row.label.empty() ? px + kPad : col0;
                        ui_text(
                            ui, left, text_top_centred(mid, kLabel),
                            clip_text(row.text, px + pw - kPad - left, kLabel),
                            row.ink.r, row.ink.g, row.ink.b, 1.F, kLabel);
                    }
                    y += kLineH;
                }
            }
            if (!hint.empty())
                ui_text(ui, px + kPad,
                        text_top_centred(y + kHintH * 0.5F, kSmall),
                        clip_text(hint, pw - kPad * 2.F, kSmall), kMuted.r,
                        kMuted.g, kMuted.b, 1.F, kSmall);
        }
        // The atlas itself. The 3D overlay says where the cuts are on the
        // model; this says how the unwrap uses the texture, which is the
        // question the model cannot answer -- packing and wasted space are
        // properties of the square, not of the surface.
        if (atlas_view != AtlasView::off) {
            // Its own buffers, uploaded when the unwrap changes: the panel
            // used to push one UI triangle per mesh triangle every frame,
            // which on a million-triangle mesh is about 100 MB of vertices a
            // frame.
            ensure_atlas_geometry();
            const auto &look = theme.atlas;
            const float pad = look.padding;
            const bool large = atlas_view == AtlasView::large;
            const float top = kWorkspacePanelTop + look.stack_gap;
            const float bottom =
                static_cast<float>(height) - kStatusH - look.stack_gap;
            const float available = std::max(1.F, bottom - top);
            const float shelf =
                workspace_shelf_shown() ? workspace_shelf_width : 0.F;
            const float rows = (outliner_open ? outliner_width : 0.F) +
                               (second_outliner ? outliner_width : 0.F);
            const bool inspector =
                workspace_properties &&
                static_cast<float>(width) -
                        (outliner_open ? outliner_width : 0.F) >=
                    600.F;
            const float canvas_width =
                static_cast<float>(width) -
                (large ? 0.F : rows + shelf + (inspector ? 350.F : 0.F));
            const float max_square =
                std::max(1.F, std::min(canvas_width - 2.F * pad -
                                           2.F * look.margin_right,
                                       available - look.header - look.footer));
            const float desired =
                large ? max_square - look.large_margin
                : atlas_user_side > 0.F
                    ? atlas_user_side
                    : std::clamp(
                          std::min(static_cast<float>(width) * look.size,
                                   static_cast<float>(height) * 0.55F),
                          look.min_size,
                          std::max(look.min_size, look.max_size));
            const float square = std::clamp(desired, 1.F, max_square);
            const float pw = square + pad * 2.F;
            const bool has_uvs = uv_layout.textured_triangles != 0;
            const float ph = has_uvs ? look.header + square + look.footer
                                     : look.header + 24.F;
            // Moved by its title bar, the panel leaves the right-hand stack
            // and stays where it was put, kept on screen by its title bar.
            const bool floating = !large && atlas_floating;
            const float px =
                large ? (static_cast<float>(width) - pw) * 0.5F
                : floating
                    ? std::clamp(atlas_float_x, 0.F,
                                 std::max(0.F, static_cast<float>(width) - pw))
                    : dock_x(pw, look.margin_right + shelf,
                             static_cast<float>(width));
            const float py =
                large      ? top + std::max(0.F, (available - ph) * 0.5F)
                : floating ? std::clamp(atlas_float_y, top,
                                        std::max(top, bottom - look.header))
                           : std::clamp(right_stack_y, top,
                                        std::max(top, bottom - ph));
            if (!large && !floating)
                right_stack_y += ph + look.stack_gap;
            atlas_panel_x = px;
            atlas_panel_y = py;
            atlas_panel_w = pw;
            atlas_panel_h = ph;
            ui_round_rect(ui, px, py, pw, ph, look.radius, kElevated.r,
                          kElevated.g, kElevated.b, look.opacity, 2.F);
            // The resize grip: a triangle of dots in the bottom-right corner.
            if (!large && has_uvs)
                for (int row = 0; row < 3; ++row)
                    for (int dot = 0; dot <= row; ++dot)
                        ui_rect(
                            ui, px + pw - 6.F - 4.F * static_cast<float>(dot),
                            py + ph - 6.F - 4.F * static_cast<float>(2 - row),
                            2.F, 2.F, kMuted.r, kMuted.g, kMuted.b, 1.F);
            const auto label =
                uv_layout_object >= 0
                    ? scene.objects[static_cast<std::size_t>(uv_layout_object)]
                          .name
                    : std::string("no object");
            ui_text(ui, px + pad, py + look.title_top,
                    clip_text("UV  " + label, pw - pad * 2.F, look.title_size),
                    kFg.r, kFg.g, kFg.b, 1.F, look.title_size);
            if (!has_uvs) {
                // Drawing an empty square here would look like a working view
                // of an empty atlas. It is neither, and only saying so is any
                // use.
                atlas_side = 0.F;
                ui_text(ui, px + pad, py + look.header,
                        clip_text("No UVs: mark seams then U, or use Alt+U",
                                  pw - pad * 2.F),
                        kMuted.r, kMuted.g, kMuted.b);
            } else {
                const float sx = px + pad, sy = py + look.header;
                // Remembered for the hit tests: a click, a drag and the wheel
                // all ask whether they are over this square before the camera
                // sees them.
                atlas_x = sx;
                atlas_y = sy;
                atlas_side = square;
                // The ground the atlas sits on. Everything inside it -- the
                // packed triangles, the island borders, the unit square and
                // the gizmo -- is drawn after this batch by the atlas program,
                // from buffers built when the unwrap changed.
                if (look.ground_round > 0.5F)
                    ui_round_rect(ui, sx, sy, square, square,
                                  look.ground_round, look.ground.r,
                                  look.ground.g, look.ground.b,
                                  look.ground_opacity);
                else
                    ui_rect(ui, sx, sy, square, square, look.ground.r,
                            look.ground.g, look.ground.b, look.ground_opacity);
                const float fs = look.footer_size;
                const auto footer_y = [&](int line) {
                    return sy + square + look.footer_top +
                           static_cast<float>(line) * look.footer_spacing;
                };
                char footer[192];
                if (selected_island < uv_layout.islands)
                    ensure_uv_diagnostics();
                const auto &displayed_metrics = uv_diagnostics_ready
                                                    ? uv_diagnostic_islands
                                                    : uv_island_metrics;
                const bool have_metrics =
                    selected_island < displayed_metrics.size() &&
                    displayed_metrics[selected_island].valid();
                if (selected_island ==
                    std::numeric_limits<std::uint32_t>::max()) {
                    std::snprintf(
                        footer, sizeof footer,
                        "%.1f%% covered   %zu island(s)   x%.1f",
                        static_cast<double>(uv_layout_coverage) * 100.0,
                        uv_layout.islands, static_cast<double>(atlas_zoom));
                } else if (selected_uv_islands.size() > 1) {
                    std::snprintf(footer, sizeof footer,
                                  "%zu islands selected; shared pivot",
                                  selected_uv_islands.size());
                } else if (have_metrics) {
                    const auto &metrics = displayed_metrics[selected_island];
                    const auto resolution = static_cast<std::uint32_t>(
                        paint.active()
                            ? paint.resolution
                            : kPaintResolutions[static_cast<std::size_t>(
                                  paint_resolution_choice)]);
                    std::snprintf(footer, sizeof footer,
                                  "#%u   %.1f tex/u   stretch %.2fx",
                                  selected_island,
                                  metrics.texels_per_unit(resolution),
                                  metrics.max_stretch);
                } else {
                    std::snprintf(footer, sizeof footer,
                                  "island %u   degenerate area",
                                  selected_island);
                }
                if (uv_visualization == dcc::UvVisualization::density) {
                    std::snprintf(
                        footer, sizeof footer, "%s %.1f tex/u @ %u px",
                        uv_density_target > 0.F ? "Target" : "Mesh average",
                        uv_density_reference() * uv_texture_resolution(),
                        uv_texture_resolution());
                } else if (uv_visualization == dcc::UvVisualization::stretch) {
                    std::snprintf(footer, sizeof footer,
                                  "Stretch: max %.2fx; %zu invalid triangles",
                                  uv_max_stretch, uv_invalid_triangles);
                }
                ui_text(ui, sx, footer_y(0),
                        clip_text(footer, pw - pad * 2.F, fs), kFgSecondary.r,
                        kFgSecondary.g, kFgSecondary.b, 1.F, fs);
                const bool diagnostic_legend =
                    uv_visualization == dcc::UvVisualization::density ||
                    uv_visualization == dcc::UvVisualization::stretch;
                if (diagnostic_legend) {
                    const float bar_width = std::min(120.F, square * 0.38F);
                    for (int step = 0; step < 24; ++step) {
                        const float f = static_cast<float>(step) / 23.F;
                        if (uv_visualization ==
                            dcc::UvVisualization::density) {
                            // 1/4x .. 4x of the reference, as on the model.
                            const auto tint = dcc::uv_density_tint(
                                std::exp2(4.0 * f - 2.0), 1.0);
                            ui_rect(ui, sx + bar_width * f, footer_y(1) + 2.F,
                                    bar_width / 23.F + 1.F, 10.F, tint[0],
                                    tint[1], tint[2], 1.F);
                            continue;
                        }
                        const float value = 1.F - 0.82F * f;
                        ui_rect(ui, sx + bar_width * f, footer_y(1) + 2.F,
                                bar_width / 23.F + 1.F, 10.F, value, value,
                                value, 1.F);
                    }
                    ui_text(ui, sx + bar_width + 8.F, footer_y(1),
                            clip_text(uv_visualization ==
                                              dcc::UvVisualization::density
                                          ? "1/4x  ..  1x  ..  4x"
                                          : "1x .. 16x",
                                      square - bar_width - 8.F, fs),
                            kFg.r, kFg.g, kFg.b, 1.F, fs);
                } else if (have_metrics) {
                    const auto &metrics = displayed_metrics[selected_island];
                    std::snprintf(footer, sizeof footer,
                                  "mesh area %.4g   UV area %.4g",
                                  metrics.surface_area, metrics.uv_area);
                    ui_text(ui, sx, footer_y(1),
                            clip_text(footer, pw - pad * 2.F, fs), kMuted.r,
                            kMuted.g, kMuted.b, 1.F, fs);
                } else if (look.footer_hints > 0.5F) {
                    ui_text(ui, sx, footer_y(1),
                            clip_text("Shift+T shows density on the model",
                                      pw - pad * 2.F, fs),
                            kMuted.r, kMuted.g, kMuted.b, 1.F, fs);
                }
                if (look.footer_hints > 0.5F)
                    ui_text(
                        ui, sx, footer_y(2),
                        clip_text(
                            diagnostic_legend
                                ? (uv_visualization ==
                                           dcc::UvVisualization::density
                                       ? "Blue = low, red = high density; "
                                         "magenta = invalid UVs"
                                       : "Dark = more stretch; magenta = "
                                         "invalid UVs")
                            : selected_island ==
                                    std::numeric_limits<std::uint32_t>::max()
                                ? "click picks   wheel zooms   drag pans   "
                                  "Home resets"
                                : "Shift+click adds   G/R/S   X/Y constrains  "
                                  " "
                                  "type a value",
                            pw - pad * 2.F, fs),
                        kMuted.r, kMuted.g, kMuted.b, 1.F, fs);
            }
        }
        if (show_help) {
            const float help_y = 72.F;
            std::vector<std::string> help;
            help.emplace_back("F1  close help");
            help.emplace_back("Ctrl+P  command palette   (: also opens it)");
            help.emplace_back("Ctrl+S save   Ctrl+Shift+S Save As "
                              "(choose path)   Ctrl+O open");
            help.emplace_back(
                "[ ]  move outliner item   Ctrl+M  collection / scene root");
            // Modes first, in the same words everywhere: there are four of
            // them, Tab always returns to Object, and the overlays are not
            // among them.
            help.emplace_back(
                "MODES   Tab Object/UV Edit   Y sculpt   P paint");
            help.emplace_back(
                "        Tab returns to Object from any of them");
            if (sculpt_on) {
                help.emplace_back("Sculpt: drag to edit   Tab or Y commits to "
                                  "the selected mesh");
                help.emplace_back("1-8 brushes   B palette   A load alpha   N "
                                  "stencil   Shift+N hide");
                help.emplace_back("Alt+G/R/S move/rotate/scale stencil");
                help.emplace_back("Right-drag: across radius, up strength   "
                                  ",/. radius   [/] strength");
                help.emplace_back("T tool: brush / stamp / tube   tube draws "
                                  "out into open space");
                help.emplace_back("D voxel <-> surface");
                help.emplace_back("Surface: Ctrl+R remesh   Ctrl+[/] size   "
                                  "Ctrl+Shift+R guide");
                help.emplace_back(";/' spacing   F falloff   X or Shift+X/Y/Z "
                                  "symmetry   -/= voxel size");
                help.emplace_back("M stroke: freehand, line, spline   "
                                  "(spline: click points, Enter lays it)");
                help.emplace_back(
                    "Ctrl+Z undo   Ctrl+Shift+Z redo   Ctrl+E export OBJ");
                help.emplace_back("Ctrl+Shift+E export scene as glTF");
            } else if (paint.painting()) {
                help.emplace_back("Paint: drag to paint   1-7 channels   "
                                  "Shift+1-0 arm channels");
                help.emplace_back("K picker   ,/. radius   Shift+,/. spacing  "
                                  " ;/' hardness");
                help.emplace_back("Right-drag: across radius, up opacity");
                help.emplace_back("9/0 opacity   Ctrl+Z undo   Ctrl+S save   "
                                  "Ctrl+Shift+S export");
                help.emplace_back(
                    "X or Shift+X/Y/Z symmetry, mirrored through "
                    "the object's origin");
                help.emplace_back("Layers: Ctrl+N add   Ctrl+J/K pick   "
                                  "Ctrl+H hide   Ctrl+Shift+J/K move");
                help.emplace_back("Ctrl+Delete delete   Ctrl+B blend   "
                                  "Ctrl+9/0 layer opacity");
                help.emplace_back("Folders: Ctrl+Alt+N new   Ctrl+Alt+K "
                                  "into the one above   Ctrl+Alt+J out");
                help.emplace_back("Filter: Ctrl+Shift+N add   Ctrl+Shift+F "
                                  "next preset   Ctrl+I anchor mask");
                help.emplace_back("Parameters: Ctrl+;/' pick   Ctrl+[/] set  "
                                  " Shift fine");
                help.emplace_back("Fill: Ctrl+F add   Ctrl+Shift+F material   "
                                  "Ctrl+U/Ctrl+Shift+U repeats");
                help.emplace_back("Ctrl+Alt+U fill projection: UV or "
                                  "tri-planar (sharpness in parameters)");
                help.emplace_back("Mask: Ctrl+M add/paint   Ctrl+Shift+M "
                                  "bypass   Ctrl+G/Ctrl+Shift+G generator");
                help.emplace_back("Ctrl+Alt+G combine   Ctrl+Shift+I ID "
                                  "mask: click a region, Shift+click adds");
                help.emplace_back("Ctrl+E material browser   Ctrl+Alt+F "
                                  "smart material");
                help.emplace_back("Ctrl+Alt+E export preset   Ctrl+Alt+B "
                                  "bake source   Ctrl+Alt+C clone source");
            } else if (edit_mode && uv_path_active) {
                help.emplace_back("Seam Path: LMB adds a point   Ctrl+LMB "
                                  "erases along the path");
                help.emplace_back("Green square is the anchor   white square "
                                  "is the vertex you get");
                help.emplace_back("Backspace undoes a segment   RMB / Enter / "
                                  "Esc ends the tool");
                help.emplace_back("MMB orbits, Shift+MMB pans -- the view "
                                  "still moves under the tool");
            } else if (edit_mode) {
                help.emplace_back(
                    "UV Edit:   U / Shift+U (xatlas) unwraps   E seam path   "
                    "I atlas");
                help.emplace_back("Atlas: click picks an island   G moves   R "
                                  "turns   S scales");
                help.emplace_back("       wheel zooms, drag pans, Home "
                                  "resets, Ctrl+Z undoes");
                help.emplace_back("Shift+T checks texel density on the model");
                help.emplace_back("Tab returns to Object mode");
            } else if (plane_cut) {
                help.emplace_back("Planar Cut: drag a line across the mesh");
                help.emplace_back("Enter cuts   Esc cancels   C toggles caps");
                help.emplace_back(
                    "X/Y/Z constrains the plane normal to an axis");
            } else if (mesh_edit) {
                help.emplace_back("Mesh edit: 1 vertices   2 edges   3 faces");
                help.emplace_back("Click selects   Shift adds   Ctrl removes");
                help.emplace_back("Drag paints   [ ] radius   L linked");
                help.emplace_back(
                    "A all   Alt+A none   Ctrl+I invert   P splits   K cuts");
                help.emplace_back("Esc leaves mesh edit");
            } else {
                help.emplace_back(
                    "Shift+A add   F2 rename   X delete   F9 adjust");
                help.emplace_back(
                    "F3 selects parts of a mesh, P splits them off");
                help.emplace_back("Click a light or camera   F9 edits it");
                help.emplace_back("Numpad 0 views the selected camera");
                help.emplace_back("Numpad +/- zoom   Numpad 0 again returns");
                help.emplace_back("OVERLAYS   Shift+I islands   Shift+T texel "
                                  "density   B bounds");
                help.emplace_back(
                    "Tab enters UV Edit: seams, unwrap and the atlas");
                help.emplace_back(
                    "Ctrl+Alt+R remesh   [ ] size   Ctrl+Shift+R guide");
                help.emplace_back(
                    "G/R/S transform   Ctrl+O open   Ctrl+S save");
                help.emplace_back(
                    "Ctrl+Shift+S Save As (choose the project path)");
                help.emplace_back(
                    "Shift+Tab outliner   Z shading   Shift+G grid");
            }
            // Size the panel to its longest line rather than to a fixed 500
            // px. A binding list that ends in ".." is worse than no list: the
            // reader cannot tell whether the key they want was on the clipped
            // end.
            float help_w = 240.F;
            for (const auto &line : help)
                help_w = std::max(help_w,
                                  text_width(line, 0.9F, kMonoGlyphs) + 36.F);
            help_w = std::min(
                help_w, std::max(240.F, static_cast<float>(width) - 32.F));
            const float help_x =
                std::max(16.F, (static_cast<float>(width) - help_w) * 0.5F);
            const float help_h = 42.F + static_cast<float>(help.size()) * 25.F;
            ui_round_rect(ui, help_x, help_y, help_w, help_h, 10.F,
                          kElevated.r, kElevated.g, kElevated.b, 0.94F, 2.F);
            ui_text(ui, help_x + 18.F, help_y + 14.F, "Formwright controls",
                    kFg.r, kFg.g, kFg.b);
            for (std::size_t i = 0; i < help.size(); ++i)
                ui_text(ui, help_x + 18.F,
                        help_y + 42.F + static_cast<float>(i) * 25.F,
                        clip_text(help[i], help_w - 36.F), kFgSecondary.r,
                        kFgSecondary.g, kFgSecondary.b, 1.F, 0.9F,
                        kMonoGlyphs);
        }
        std::string stats = "RAM " + format_bytes(ram_bytes);
        if (kBuildLabel[0] != '\0')
            stats = std::string(kBuildLabel) + "  |  " + stats;
        if (const auto pct = format_pct(ram_bytes, ram_total); !pct.empty())
            stats += " (" + pct + ")";
        // DXGI reports current usage for the whole adapter, including the
        // desktop compositor and other applications. It is not this scene's
        // asset footprint; the outliner memory columns report that separately.
        stats += "  |  GPU adapter ";
        if (gpu_used > 0 && gpu_budget > 0) {
            stats += format_bytes(gpu_used) + " / " + format_bytes(gpu_budget);
            if (const auto pct = format_pct(gpu_used, gpu_budget);
                !pct.empty())
                stats += " (" + pct + ")";
        } else if (gpu_used > 0) {
            stats += format_bytes(gpu_used);
        } else {
            stats += "--";
        }
        stats += "  |  ";
        if (idle) {
            stats += "idle";
        } else if (fps >= 1.F) {
            char fbuf[16];
            std::snprintf(fbuf, sizeof(fbuf), "%.0f fps", fps);
            stats += fbuf;
        } else {
            stats += "-- fps";
        }
        stats += "  |  " + format_count(scene.vertices.size()) +
                 " verts  |  " + format_count(scene.indices.size() / 3) +
                 " tris  |  " + kShadeNames[static_cast<int>(shade)];
        // Mode first, tool second, and overlays never. Sculpt and paint are
        // reported ahead of Edit because they are what the pointer is doing;
        // Edit with no tool running is still a mode and still says so.
        stats += "  |  mode ";
        if (sculpt_on)
            stats += "SCULPT";
        else if (paint.painting())
            stats += "PAINT";
        else if (plane_cut)
            stats += plane_cut_cap
                         ? "PLANAR CUT | caps on | Enter cuts, Esc cancels"
                         : "PLANAR CUT | caps off | Enter cuts, Esc cancels";
        else if (mesh_edit)
            stats += "MESH EDIT";
        else if (edit_mode)
            stats += uv_path_active ? "UV EDIT + Seam Path" : "UV EDIT";
        else
            stats += "OBJECT";
        if (shade == Shade::render)
            stats += shadows_on ? "  |  shadows on" : "  |  shadows off";
        if (shade == Shade::path)
            stats +=
                live_trace_error.empty()
                    ? std::string(gpu_tracing ? "  |  GPU  " : "  |  CPU  ") +
                          std::to_string(live_samples) + " samples"
                    : "  |  trace failed: " + live_trace_error;
        if (paint.painting())
            stats += "  |  paint " + std::to_string(armed_count()) + "/" +
                     std::to_string(kChannelCount) + " ch  " +
                     kChannelNames[paint_channel];
        else if (paint.active())
            stats +=
                "  |  paint held on " +
                scene.objects[static_cast<std::size_t>(paint.object)].name +
                "  p resumes";
        if (show_uv_islands) {
            if (uv_layout.textured_triangles == 0) {
                stats += "  |  no UV layout";
            } else {
                char ubuf[64];
                std::snprintf(ubuf, sizeof ubuf, "  |  uv %.0f%%  %zu islands",
                              static_cast<double>(uv_layout_coverage) * 100.0,
                              uv_layout.islands);
                stats += ubuf;
            }
        }
        if (sculpt_on && surface_mode && surface)
            stats += std::string("  |  surface sculpt ") +
                     dcc::kSurfaceBrushNames[static_cast<std::size_t>(
                         surface_brush.mode)] +
                     "  " +
                     format_count(static_cast<std::uint64_t>(
                         surface->surface().triangle_count())) +
                     " tris";
        else if (sculpt_on)
            stats += std::string("  |  sculpt ") +
                     kSculptBrushNames[static_cast<std::size_t>(
                         sculpt_brush.mode)] +
                     "  " +
                     format_count(
                         static_cast<std::uint64_t>(sculpt_index_count) / 3) +
                     " tris";
        if (sculpt_on && sculpt_stencil.visible && !sculpt_stencil.empty())
            stats += "  |  stencil";
        const auto file_label =
            project_untitled ? std::string("Untitled")
                             : dcc::project_status_label(paint_project_path);
        if (!file_label.empty())
            stats += "  |  " + file_label;
        const float sy = static_cast<float>(height) - kStatusH;
        ui_rect(ui, 0, sy, static_cast<float>(width), kStatusH, kElevated.r,
                kElevated.g, kElevated.b, 0.55F, 2.F);
        ui_rect(ui, 0, sy, static_cast<float>(width), 1.F, kBorder.r,
                kBorder.g, kBorder.b, 0.45F);
        const float status_pad =
            (kStatusH - static_cast<float>(kMonoLine)) * 0.5F;
        ui_text(ui, 16, sy + status_pad,
                clip_text(stats, static_cast<float>(width) - 32.F, 1.F,
                          kMonoGlyphs),
                kMuted.r, kMuted.g, kMuted.b, 1.F, 1.F, kMonoGlyphs);
    }
    // Journal activity toast. An external transaction has to be visible or the
    // agent loop is unverifiable from the window.
    if (formwright_sdl::ticks() < journal_note_until && !journal_note.empty()) {
        constexpr float note_w = 340.F;
        constexpr float note_h = 48.F;
        const float note_x = far_x(note_w, 16.F, static_cast<float>(width));
        const float note_y =
            static_cast<float>(height) - kStatusH - note_h - 16.F;
        ui_round_rect(ui, note_x, note_y, note_w, note_h, 8.F, kElevated.r,
                      kElevated.g, kElevated.b, 0.78F, 2.F);
        ui_text(ui, note_x + 12.F, note_y + 6.F, "Journal", kAccent.r,
                kAccent.g, kAccent.b, 1.F, 0.85F, kMonoGlyphs);
        ui_text(ui, note_x + 12.F, note_y + 26.F,
                clip_text(journal_note, note_w - 24.F, 0.85F, kMonoGlyphs),
                kFgSecondary.r, kFgSecondary.g, kFgSecondary.b, 1.F, 0.85F,
                kMonoGlyphs);
    }
    // The brush alpha where the next dab lands, as that dab lays it: four
    // screen corners for the image's (0,0), (1,0), (1,1), (0,1).
    const auto alpha_at_pointer = [&](const std::array<float, 8> &corner,
                                      float scale_x, float scale_y) {
        if (brush_thumb_tex[0] == 0 || brush_thumb_from[0].data == nullptr)
            return;
        const float gain = brush_thumb_gain(0);
        const float u[4]{0, 1, 1, 0}, v[4]{0, 0, 1, 1};
        const auto vertex = [&](int i) {
            UiVertex out{corner[std::size_t(i) * 2],
                         corner[std::size_t(i) * 2 + 1],
                         u[i],
                         v[i],
                         kAccent.r,
                         kAccent.g,
                         kAccent.b,
                         0.7F,
                         13.F};
            out.sx = gain;
            out.sy = scale_x;
            out.sr = scale_y;
            return out;
        };
        for (const int i : {0, 1, 2, 0, 2, 3})
            ui.push_back(vertex(i));
    };
    if (paint.painting()) {
        int raw_x{}, raw_y{}, cursor_x{}, cursor_y{};
        brush_cursor(raw_x, raw_y);
        scale_mouse(raw_x, raw_y, cursor_x, cursor_y);
        if (paint_image_enabled && !paint_profile_stencil &&
            !sculpt_brush.alpha.empty()) {
            // The dab shader's footprint (alpha_uv): the radius times the
            // image's X and Y scale, turned by its rotation, y up.
            const auto &alpha = sculpt_brush.alpha;
            const float sx = alpha.scale > 1e-3F ? alpha.scale : 1.F;
            const float sy = paint_alpha_scale_y;
            const float c = std::cos(alpha.rotation),
                        s = std::sin(alpha.rotation);
            std::array<float, 8> corner{};
            const float ux[4]{-1, 1, 1, -1}, uy[4]{-1, -1, 1, 1};
            for (int i = 0; i < 4; ++i) {
                const float qx = c * ux[i] * sx - s * uy[i] * sy;
                const float qy = s * ux[i] * sx + c * uy[i] * sy;
                corner[std::size_t(i) * 2] =
                    static_cast<float>(cursor_x) + brush_radius * qx;
                corner[std::size_t(i) * 2 + 1] =
                    static_cast<float>(cursor_y) - brush_radius * qy;
            }
            alpha_at_pointer(corner, sx, sy);
        }
        const auto tint = channel_paint_value(paint_channel);
        ui_ring(ui, static_cast<float>(cursor_x), static_cast<float>(cursor_y),
                brush_radius, 1.6F, kAccent, 0.85F);
        // The inner ring is where the falloff starts, so hardness is visible.
        ui_ring(ui, static_cast<float>(cursor_x), static_cast<float>(cursor_y),
                brush_radius * std::clamp(brush_hardness, 0.F, 0.999F), 1.F,
                tint, 0.55F);
    } else if (sculpt_on && !gesture.armed) {
        int raw_x{}, raw_y{}, cursor_x{}, cursor_y{};
        brush_cursor(raw_x, raw_y);
        scale_mouse(raw_x, raw_y, cursor_x, cursor_y);
        // The live readout: what one stroke will do, and what the last one
        // did.
        if (reticle_hit || stamp_dragging) {
            char readout[160];
            const auto effect =
                sculpt ? sculpt->last_effect() : dcc::SculptSession::Effect{};
            if (surface_mode && surface) {
                const auto surface_effect = surface->last_effect();
                std::snprintf(readout, sizeof readout,
                              "%s  r %.3g  %+.3g / stroke   last %zu verts, "
                              "%zu topology",
                              dcc::kSurfaceBrushNames[static_cast<std::size_t>(
                                  surface_brush.mode)],
                              static_cast<double>(reticle.radius),
                              static_cast<double>(reticle.stroke_displacement),
                              surface_effect.vertices,
                              surface_effect.topology.total());
            } else if (stamp_dragging)
                std::snprintf(readout, sizeof readout,
                              "stamp %s%s   %zu cells", stamp_name(),
                              stamp_subtract ? " (cut)" : "", effect.cells);
            else
                std::snprintf(
                    readout, sizeof readout,
                    "%s  r %.3g  %+.3g / stroke   last %zu cells, %.3g",
                    sculpt_tool == SculptTool::brush
                        ? kSculptBrushNames[static_cast<std::size_t>(
                              sculpt_brush.mode)]
                        : kSculptToolNames[static_cast<std::size_t>(
                              sculpt_tool)],
                    static_cast<double>(reticle.radius),
                    static_cast<double>(reticle.stroke_displacement),
                    effect.cells, static_cast<double>(effect.peak));
            ui_text(ui, static_cast<float>(cursor_x) + 18.F,
                    static_cast<float>(cursor_y) + 14.F, readout,
                    kFgSecondary.r, kFgSecondary.g, kFgSecondary.b, 0.95F,
                    0.8F, kMonoGlyphs);
        }
        // The alpha lying on the surface under the brush, on the axes the
        // dab lays it on (sculpt_alpha_axes, before any follow-stroke turn).
        const auto &shown_alpha =
            surface_mode ? surface_brush.alpha : sculpt_brush.alpha;
        const bool alpha_used =
            !shown_alpha.empty() &&
            (surface_mode || sculpt_tool == SculptTool::brush ||
             (sculpt_tool == SculptTool::paint && voxel_paint_alpha()));
        if (reticle_hit && alpha_used && reticle.radius > 0.F) {
            dcc::Vec3 along{}, across{};
            dcc::sculpt_alpha_axes(locals.reticle_normal, {}, false,
                                   shown_alpha.rotation, along, across);
            const float alpha_scale =
                shown_alpha.scale > 1e-6F ? shown_alpha.scale : 1.F;
            const float reach = reticle.radius * alpha_scale;
            const float ux[4]{-1, 1, 1, -1}, uy[4]{-1, -1, 1, 1};
            std::array<float, 8> corner{};
            bool seen = true;
            for (int i = 0; i < 4 && seen; ++i) {
                const auto p =
                    add(*reticle_hit, add(scale(along, ux[i] * reach),
                                          scale(across, uy[i] * reach)));
                seen = project_to_screen(p, corner[std::size_t(i) * 2],
                                         corner[std::size_t(i) * 2 + 1]);
            }
            if (seen)
                alpha_at_pointer(corner, alpha_scale, alpha_scale);
        }
        const Rgb tint = sculpt_brush_tint(sculpt_brush.mode);
        // The brush ring shows only over the sculpt, lying on its surface;
        // off it the pointer is just this dot. (A flat screen ring used to
        // stand in there, sized by a fixed camera scale, and could fill the
        // view.)
        ui_ring(ui, static_cast<float>(cursor_x), static_cast<float>(cursor_y),
                3.F, 1.2F, tint, 0.9F);
    }
    if (gesture.dragging && gesture.points.size() >= 2) {
        const Rgb ink = gesture.erase ? kAxisX : kAccent;
        const auto &points = gesture.points;
        const auto first = points.front();
        const auto last = points.back();
        const auto line = [&](dcc::GesturePixel a, dcc::GesturePixel b,
                              float alpha) {
            ui_line(ui, a.x, a.y, b.x, b.y, 2.F, ink.r, ink.g, ink.b, alpha);
        };
        switch (gesture.shape) {
        case dcc::GestureShape::box: {
            const dcc::GesturePixel b{last.x, first.y}, d{first.x, last.y};
            line(first, b, 0.95F);
            line(b, last, 0.95F);
            line(last, d, 0.95F);
            line(d, first, 0.95F);
            break;
        }
        case dcc::GestureShape::line: {
            line(first, last, 0.95F);
            // A tick from the middle toward the side that is masked.
            const float dx = last.x - first.x, dy = last.y - first.y;
            const float length = std::hypot(dx, dy);
            if (length > 1.F) {
                const dcc::GesturePixel mid{(first.x + last.x) * 0.5F,
                                            (first.y + last.y) * 0.5F};
                line(mid,
                     {mid.x + dy / length * 18.F, mid.y - dx / length * 18.F},
                     0.95F);
            }
            break;
        }
        case dcc::GestureShape::lasso:
        case dcc::GestureShape::polyline:
            for (std::size_t i = 1; i < points.size(); ++i)
                line(points[i - 1], points[i], 0.95F);
            // The closing edge, which the gesture adds itself.
            line(last, first, 0.4F);
            if (gesture.shape == dcc::GestureShape::polyline)
                ui_ring(ui, first.x, first.y, 10.F, 1.5F, ink, 0.8F);
            break;
        }
    }
    update_render_view();
    draw_render_view(ui, width, height);
    if (replay && !(replay->by_agent && frame_capture)) {
        const std::string label =
            "REPLAY   " +
            std::to_string(
                std::min(replay->next + 1, replay->strokes.size())) +
            " / " + std::to_string(replay->strokes.size()) +
            (replay->speed > 1.0 ? "   8x" : "") + "   Esc stops";
        const float tw = text_width(label, 0.85F);
        const float badge_w = tw + 44.F;
        const float bx = far_x(badge_w, 16.F, static_cast<float>(width)),
                    by = 14.F;
        ui_round_rect(ui, bx, by, badge_w, 30.F, 8.F, 0.F, 0.F, 0.F, 0.72F);
        ui_triangle(ui, bx + 12.F, by + 9.F, bx + 12.F, by + 21.F, bx + 22.F,
                    by + 15.F, kAccent, 1.F);
        ui_text(ui, bx + 30.F, by + 5.F, label, kFg.r, kFg.g, kFg.b, 1.F,
                0.85F);
    }
    if (rec_log) {
        // Recording is opt-in and costs disk; it should never be on unnoticed.
        const std::string label = "REC   " + std::to_string(rec_strokes) +
                                  (rec_strokes == 1 ? " stroke" : " strokes") +
                                  "   F10 stops";
        const float tw = text_width(label, 0.85F);
        const float badge_w = tw + 44.F, badge_h = 30.F;
        const float bx = far_x(badge_w, 16.F, static_cast<float>(width)),
                    by = 14.F;
        ui_round_rect(ui, bx, by, badge_w, badge_h, 8.F, 0.F, 0.F, 0.F, 0.72F);
        const float pulse =
            0.65F +
            0.35F *
                std::sin(static_cast<float>(formwright_sdl::ticks()) * 0.006F);
        ui_round_rect(ui, bx + 12.F, by + 10.F, 10.F, 10.F, 5.F, 0.93F, 0.23F,
                      0.23F, pulse);
        ui_text(ui, bx + 30.F, by + 5.F, label, kFg.r, kFg.g, kFg.b, 1.F,
                0.85F);
    }
    if (proposal.open) {
        // The agent's work, held: it must not be mistaken for the user's own
        // while it waits for a verdict.
        const std::string label = "PROPOSAL   " + proposal.label +
                                  "   Enter keeps   Ctrl+Backspace rejects";
        const float tw = text_width(label, 0.85F);
        const float badge_w = tw + 44.F, badge_h = 30.F;
        const float bx = far_x(badge_w, 16.F, static_cast<float>(width)),
                    by = rec_log ? 50.F : 14.F;
        ui_round_rect(ui, bx, by, badge_w, badge_h, 8.F, 0.F, 0.F, 0.F, 0.72F);
        ui_round_rect(ui, bx + 12.F, by + 10.F, 10.F, 10.F, 2.F, 0.20F, 0.62F,
                      0.80F, 1.F);
        ui_text(ui, bx + 30.F, by + 5.F, label, kFg.r, kFg.g, kFg.b, 1.F,
                0.85F);
    }
    const auto popup_begin = ui.size();
    workspace_dropdown(ui, width, height);
    draw_import_notes(ui);
    draw_tutorial(ui);
    draw_welcome(ui);
    // Last into the batch, so it covers every panel that went in before it.
    draw_confirm(ui);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(ui_pipe);
    const auto screen = ui_screen();
    glUniform2f(glGetUniformLocation(ui_pipe, "screen"), screen[0], screen[1]);
    glUniform2f(glGetUniformLocation(ui_pipe, "framebuffer"),
                static_cast<float>(fb_w), static_cast<float>(fb_h));
    glUniform1i(glGetUniformLocation(ui_pipe, "ui_atlas"), 0);
    glUniform1i(glGetUniformLocation(ui_pipe, "icon_atlas"), 1);
    glUniform1i(glGetUniformLocation(ui_pipe, "blur_map"), 2);
    glUniform1i(glGetUniformLocation(ui_pipe, "splash_map"), 3);
    // Unit 5: unit 4 is the glass's scene_map (bind_ui_glass), and sharing
    // it showed the material spheres through every glass panel.
    glUniform1i(glGetUniformLocation(ui_pipe, "preview_map"), 5);
    glUniform1i(glGetUniformLocation(ui_pipe, "alpha_thumb"), 6);
    glUniform1i(glGetUniformLocation(ui_pipe, "stencil_thumb"), 7);
    sync_brush_thumbs();
    glActiveTexture(GL_TEXTURE6);
    glBindTexture(GL_TEXTURE_2D, brush_thumb_tex[0]);
    glActiveTexture(GL_TEXTURE7);
    glBindTexture(GL_TEXTURE_2D, brush_thumb_tex[1]);
    glUniform1f(glGetUniformLocation(ui_pipe, "panel_dim"), kPanelDim);
    bind_ui_glass();
    glUniform1f(glGetUniformLocation(ui_pipe, "panel_opacity"), kPanelOpacity);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, ui_fonts_texture());
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, icon_atlas);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, glass_tex[2]);
    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_2D, brush_preview_atlas);
    glActiveTexture(GL_TEXTURE3);
    // The image slot holds the splash, or the render view that replaces it.
    glBindTexture(
        GL_TEXTURE_2D,
        render_view_open && render_view_texture != 0     ? render_view_texture
        : alpha_browser_open && alpha_browser_atlas != 0 ? alpha_browser_atlas
        : stamp_browser_open && stamp_browser_atlas != 0 ? stamp_browser_atlas
        : browser_open && browser_atlas != 0 &&
                formwright_sdl::ticks() >= splash_until
            ? browser_atlas
            : splash_texture);
    ui_marks.mark(2);
    glBindVertexArray(ui_vao);
    glBindBuffer(GL_ARRAY_BUFFER, ui_vbo);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(ui.size() * sizeof(UiVertex)),
                 ui.data(), GL_DYNAMIC_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(popup_begin));
    ui_marks.mark(3);
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    // The atlas contents, after the UI batch: the panel's own background is in
    // that batch and would otherwise be painted over them. Scissored to the
    // square, so a zoomed layout stays inside its frame.
    if (atlas_view != AtlasView::off && atlas_side > 0.F &&
        atlas_fill_vertices > 0) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDisable(GL_DEPTH_TEST);
        glEnable(GL_SCISSOR_TEST);
        // GL counts rows from the bottom, in physical pixels; the panel
        // rectangle is top-down, in logical ones.
        glScissor(
            static_cast<GLint>(std::lround(atlas_x * ui_scale)),
            static_cast<GLint>(std::lround(static_cast<float>(fb_h) -
                                           (atlas_y + atlas_side) * ui_scale)),
            static_cast<GLsizei>(std::lround(atlas_side * ui_scale)),
            static_cast<GLsizei>(std::lround(atlas_side * ui_scale)));
        glUseProgram(atlas_pipe);
        const auto uniform = [&](const char *name) {
            return glGetUniformLocation(atlas_pipe, name);
        };
        glUniform2f(uniform("screen"), screen[0], screen[1]);
        glUniform2f(uniform("panel_origin"), atlas_x, atlas_y);
        glUniform1f(uniform("panel_side"), atlas_side);
        glUniform2f(uniform("view_centre"), atlas_centre.x, atlas_centre.y);
        glUniform1f(uniform("view_zoom"), atlas_zoom);
        const bool have_selection =
            selected_island != std::numeric_limits<std::uint32_t>::max();
        glUniform1i(uniform("selected"),
                    have_selection ? static_cast<int>(selected_island) : -1);
        const auto &look = theme.atlas;
        glUniform1f(uniform("alpha"), theme.islands.fill_opacity);
        glUniform2f(uniform("fill_look"), look.picked_brighten,
                    look.picked_fill);
        glUniform1f(uniform("shade_step"), theme.islands.shade_step);
        glUniform4f(uniform("island_look"), theme.islands.hue_start,
                    theme.islands.hue_span, theme.islands.saturation,
                    theme.islands.value);
        // Islands + Density colours the atlas by island, as Islands does.
        glUniform1i(uniform("diagnostic_mode"),
                    uv_visualization == dcc::UvVisualization::islands_density
                        ? 0
                        : static_cast<int>(uv_visualization));
        glUniform1f(uniform("density_reference"),
                    static_cast<float>(uv_density_reference()));
        glUniform1f(uniform("point_size"), 4.F * ui_scale);
        glUniform1i(uniform("draw_mode"), 0);
        glBindVertexArray(atlas_vao);
        glDrawArrays(GL_TRIANGLES, 0, atlas_fill_vertices);
        glUniform1i(uniform("draw_mode"), 1);
        glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
        glDrawArrays(GL_TRIANGLES, 0, atlas_fill_vertices);
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        glUniform1i(uniform("draw_mode"), 0);
        // The lines, as quads: each pair of {u, v, key} entries in a buffer
        // is one instance.
        glUseProgram(atlas_line_pipe);
        const auto line_uniform = [&](const char *name) {
            return glGetUniformLocation(atlas_line_pipe, name);
        };
        glUniform2f(line_uniform("screen"), screen[0], screen[1]);
        glUniform2f(line_uniform("panel_origin"), atlas_x, atlas_y);
        glUniform1f(line_uniform("panel_side"), atlas_side);
        glUniform2f(line_uniform("view_centre"), atlas_centre.x,
                    atlas_centre.y);
        glUniform1f(line_uniform("view_zoom"), atlas_zoom);
        glUniform1f(line_uniform("soft"), look.line_soft);
        glUniform3f(line_uniform("cut_colour"), 0.F, 0.F, 0.F);
        glUniform3f(line_uniform("boundary_colour"), 0.F, 0.F, 0.F);
        glUniform3f(line_uniform("seam_colour"), 0.F, 0.F, 0.F);
        glUniform3f(line_uniform("line_opacity"), 1.F, 1.F, 1.F);
        if (atlas_segment_vao == 0)
            glGenVertexArrays(1, &atlas_segment_vao);
        const auto draw_segments = [&](GLuint buffer, GLsizei first,
                                       GLsizei vertices, int mode, Rgb tint,
                                       float line_width) {
            if (vertices < 2)
                return;
            glBindVertexArray(atlas_segment_vao);
            glBindBuffer(GL_ARRAY_BUFFER, buffer);
            constexpr auto entry = sizeof(std::array<float, 3>);
            constexpr auto stride = static_cast<GLsizei>(2 * entry);
            const auto at = [&](std::size_t bytes) {
                return reinterpret_cast<void *>(
                    static_cast<std::size_t>(first) * entry + bytes);
            };
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, stride, at(0));
            glVertexAttribPointer(1, 1, GL_FLOAT, GL_FALSE, stride,
                                  at(2 * sizeof(float)));
            glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, at(entry));
            for (GLuint a = 0; a < 3; ++a) {
                glEnableVertexAttribArray(a);
                glVertexAttribDivisor(a, 1);
            }
            glUniform1i(line_uniform("mode"), mode);
            glUniform3f(line_uniform("tint"), tint.r, tint.g, tint.b);
            glUniform1f(line_uniform("width"), line_width);
            glDrawArraysInstanced(GL_TRIANGLES, 0, 6, vertices / 2);
        };
        draw_segments(atlas_line_vbo, 0, atlas_line_vertices, 1, Rgb{},
                      look.line_width);
        glUseProgram(atlas_point_pipe);
        const auto point_uniform = [&](const char *name) {
            return glGetUniformLocation(atlas_point_pipe, name);
        };
        glUniform2f(point_uniform("screen"), screen[0], screen[1]);
        glUniform2f(point_uniform("panel_origin"), atlas_x, atlas_y);
        glUniform1f(point_uniform("panel_side"), atlas_side);
        glUniform2f(point_uniform("view_centre"), atlas_centre.x,
                    atlas_centre.y);
        glUniform1f(point_uniform("view_zoom"), atlas_zoom);
        glUniform1f(point_uniform("point_size"), 4.F * ui_scale);
        glBindVertexArray(atlas_vao);
        glEnable(GL_PROGRAM_POINT_SIZE);
        for (const int pass : {2, 3}) {
            glUniform1i(point_uniform("draw_mode"), pass);
            glDrawArrays(GL_POINTS, 0, atlas_fill_vertices);
        }
        glDisable(GL_PROGRAM_POINT_SIZE);
        glUseProgram(atlas_line_pipe);
        // The unit square and its grid, then the selected island's handles:
        // cardinal arrows move, a box scales, and curved arrows rotate.
        std::vector<std::array<float, 3>> gizmo;
        const auto segment = [&](float u0, float v0, float u1, float v1,
                                 float opacity) {
            gizmo.push_back({u0, v0, opacity});
            gizmo.push_back({u1, v1, opacity});
        };
        const int divisions =
            static_cast<int>(std::lround(std::max(look.grid_divisions, 0.F)));
        for (int k = 1; k < divisions; ++k) {
            const float at =
                static_cast<float>(k) / static_cast<float>(divisions);
            segment(at, 0.F, at, 1.F, look.grid_opacity);
            segment(0.F, at, 1.F, at, look.grid_opacity);
        }
        const float frame = look.frame_opacity;
        segment(0.F, 0.F, 1.F, 0.F, frame);
        segment(1.F, 0.F, 1.F, 1.F, frame);
        segment(1.F, 1.F, 0.F, 1.F, frame);
        segment(0.F, 1.F, 0.F, 0.F, frame);
        const auto frame_vertices = gizmo.size();
        const float bright = look.gizmo_opacity;
        const float dim = 0.6F * look.gizmo_opacity;
        const auto handle_centre =
            have_selection ? uv_selection_centre() : std::array<float, 2>{};
        if (have_selection) {
            const auto &centre = handle_centre;
            const float arm = kAtlasGizmoArmPx * look.gizmo_size /
                              std::max(atlas_side, 1.F) / atlas_zoom;
            const float cross = arm * .34F;
            // Four outward arrowheads make movement readable at a glance.
            const auto arrow = [&](float x, float y, float dx, float dy,
                                   float length) {
                const float tx = x + dx * length, ty = y + dy * length;
                const float head = arm * .13F;
                segment(x, y, tx, ty, bright);
                segment(tx, ty, tx - dx * head - dy * head * .7F,
                        ty - dy * head + dx * head * .7F, bright);
                segment(tx, ty, tx - dx * head + dy * head * .7F,
                        ty - dy * head - dx * head * .7F, bright);
            };
            for (const auto &direction : std::array<std::array<float, 2>, 4>{
                     {{1, 0}, {-1, 0}, {0, 1}, {0, -1}}})
                arrow(centre[0], centre[1], direction[0], direction[1], cross);
        }
        const auto move_end = gizmo.size();
        if (have_selection) {
            const auto &centre = handle_centre;
            const float arm = kAtlasGizmoArmPx * look.gizmo_size /
                              std::max(atlas_side, 1.F) / atlas_zoom;
            const float box = arm * .24F;
            const float bx = centre[0] + arm, by = centre[1];
            segment(centre[0] + arm * .48F, by, bx - box, by, dim);
            segment(bx - box, by - box, bx + box, by - box, bright);
            segment(bx + box, by - box, bx + box, by + box, bright);
            segment(bx + box, by + box, bx - box, by + box, bright);
            segment(bx - box, by + box, bx - box, by - box, bright);
        }
        const auto scale_end = gizmo.size();
        if (have_selection) {
            const auto &centre = handle_centre;
            const float arm = kAtlasGizmoArmPx * look.gizmo_size /
                              std::max(atlas_side, 1.F) / atlas_zoom;
            const float cx = centre[0], cy = centre[1] + arm;
            const float radius = arm * .28F, head = arm * .12F;
            segment(cx, centre[1] + arm * .48F, cx, cy - radius, dim);
            // Opposing circular arrow segments, each ending in a clear head.
            for (const float offset : {0.F, 3.14159265F}) {
                const float begin = offset + .25F, end = offset + 2.55F;
                for (int step = 0; step < 12; ++step) {
                    const float a = begin + (end - begin) * float(step) / 12.F;
                    const float b =
                        begin + (end - begin) * float(step + 1) / 12.F;
                    segment(cx + radius * std::cos(a),
                            cy + radius * std::sin(a),
                            cx + radius * std::cos(b),
                            cy + radius * std::sin(b), bright);
                }
                const float x = cx + radius * std::cos(end);
                const float y = cy + radius * std::sin(end);
                const float dx = -std::sin(end), dy = std::cos(end);
                segment(x, y, x - dx * head - dy * head * .7F,
                        y - dy * head + dx * head * .7F, bright);
                segment(x, y, x - dx * head + dy * head * .7F,
                        y - dy * head - dx * head * .7F, bright);
            }
        }
        if (atlas_gizmo_vbo == 0)
            glGenBuffers(1, &atlas_gizmo_vbo);
        glBindBuffer(GL_ARRAY_BUFFER, atlas_gizmo_vbo);
        glBufferData(GL_ARRAY_BUFFER,
                     static_cast<GLsizeiptr>(gizmo.size() *
                                             sizeof(std::array<float, 3>)),
                     gizmo.data(), GL_DYNAMIC_DRAW);
        draw_segments(atlas_gizmo_vbo, 0, static_cast<GLsizei>(frame_vertices),
                      2, look.frame, look.frame_width);
        const float stroke = std::max(4.F, 4.F * look.gizmo_width);
        const auto handle_pass = [&](std::size_t first, std::size_t last,
                                     Rgb tint) {
            const auto begin = static_cast<GLsizei>(first);
            const auto count = static_cast<GLsizei>(last - first);
            draw_segments(atlas_gizmo_vbo, begin, count, 2,
                          Rgb{.025F, .025F, .035F}, stroke + 3.F);
            draw_segments(atlas_gizmo_vbo, begin, count, 2, tint, stroke);
        };
        const auto tint = [&](Rgb accent) {
            return Rgb{look.gizmo.r * .55F + accent.r * .45F,
                       look.gizmo.g * .55F + accent.g * .45F,
                       look.gizmo.b * .55F + accent.b * .45F};
        };
        handle_pass(frame_vertices, move_end, tint(rgb8(95, 205, 245)));
        handle_pass(move_end, scale_end, tint(rgb8(145, 225, 165)));
        handle_pass(scale_end, gizmo.size(), tint(rgb8(255, 190, 110)));
        glBindVertexArray(0);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);
        glEnable(GL_DEPTH_TEST);
    }
    // Menus and modal overlays sit above the atlas's separate GL pass.
    if (ui.size() > popup_begin) {
        glDisable(GL_DEPTH_TEST);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glUseProgram(ui_pipe);
        // The passes between may have used unit 5; menus show the spheres.
        glActiveTexture(GL_TEXTURE5);
        glBindTexture(GL_TEXTURE_2D, brush_preview_atlas);
        glActiveTexture(GL_TEXTURE0);
        glBindVertexArray(ui_vao);
        glDrawArrays(GL_TRIANGLES, static_cast<GLint>(popup_begin),
                     static_cast<GLsizei>(ui.size() - popup_begin));
        glBindVertexArray(0);
        glDisable(GL_BLEND);
        glEnable(GL_DEPTH_TEST);
    }
    ui_marks.mark(4);
    flush_seam_marks();
    formwright_crash::step("swap");
    formwright_crash::heartbeat();
    if (lookdev_open)
        draw_lookdev(width, height);
    if (splash_until != 0 && formwright_sdl::ticks() < splash_until)
        draw_splash(width, height);
    sync_shading_workspace();
    if (node_editor.open)
        draw_node_editor(width, height);
    ui_marks.mark(5);
    make_frame_opaque();
    if (lookdev_capture)
        capture_lookdev();
    if (!frame_shot.empty()) {
        write_frame_png(frame_shot);
        frame_shot.clear();
    }
    if (frame_capture) {
        int capture_w{}, capture_h{};
        framebuffer_size(capture_w, capture_h);
        frame_capture->capture(capture_w, capture_h);
        if (capture_fps > 0.0)
            capture_clock += 1.0 / capture_fps;
    }
    ui_marks.mark(6);
    ui_marks.finish();
    ui_timer.end();
    const auto swap_start = std::chrono::steady_clock::now();
    SDL_GL_SwapWindow(window);
    gl_serial_tick();
    swap_cpu_ms = std::chrono::duration<double, std::milli>(
                      std::chrono::steady_clock::now() - swap_start)
                      .count();
}

// The selection mask and the UI's blending leave the frame's alpha below 1
// in places, and a compositor may show a window's alpha as see-through.
// Windows' does not for an ordinary OpenGL window, and there this clear --
// colour-masked, so never a fast clear -- cost a millisecond a frame at 4K.
void Viewport::make_frame_opaque() {
#if !defined(_WIN32)
    if (!frame_alpha)
        return;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
    glClearColor(0.F, 0.F, 0.F, 1.F);
    glClear(GL_COLOR_BUFFER_BIT);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
#endif
}

void Viewport::draw_fixture_panel(std::vector<UiVertex> &ui, int width) {
    if (!fixture_panel_open())
        return;
    const int rows = fixture_row_count();
    if (rows <= 0)
        return;
    const auto &look = theme.fixtures;
    const float panel_w = look.panel_width;
    const float row_h = look.row_height;
    const float pad = look.padding;
    const float panel_x =
        dock_x(panel_w, look.panel_right, static_cast<float>(width));
    const float panel_y = look.panel_top;
    const float footer = look.hints > 0.5F ? look.footer : 8.F;
    const float panel_h =
        look.rows_top + static_cast<float>(rows) * row_h + footer;
    ui_round_rect(ui, panel_x, panel_y, panel_w, panel_h, look.radius,
                  kElevated.r, kElevated.g, kElevated.b, look.opacity, 2.F);
    const auto type = scene.objects[static_cast<std::size_t>(cursor)].type;
    const char *kind =
        type == dcc::PreviewObjectType::light ? "Light" : "Camera";
    ui_text(ui, panel_x + pad, panel_y + look.title_top,
            clip_text(std::string(kind) + "  " +
                          scene.objects[static_cast<std::size_t>(cursor)].name,
                      panel_w - 2.F * pad, look.title_size),
            kFg.r, kFg.g, kFg.b, 1.F, look.title_size);
    const float ts = look.text_size;
    for (int row = 0; row < rows; ++row) {
        const char *name = "";
        char value[32];
        fixture_row_text(row, name, value, sizeof value);
        const float y =
            panel_y + look.rows_top + static_cast<float>(row) * row_h;
        const bool active = row == fixture_field && fixture_panel_focused();
        if (active)
            ui_round_rect(ui, panel_x + look.highlight_inset, y - 4.F,
                          panel_w - 2.F * look.highlight_inset, row_h - 2.F,
                          look.highlight_round, kHighlight.r, kHighlight.g,
                          kHighlight.b, (look.row_highlight) * 0.5F, 2.F);
        const auto &ink = active ? kFg : kMuted;
        ui_text(ui, panel_x + pad, y, name, ink.r, ink.g, ink.b, 1.F, ts);
        const char *shown = value;
        std::string typed;
        if (active && fixture_typing) {
            typed = fixture_entry + "_";
            shown = typed.c_str();
        }
        ui_text(ui, panel_x + panel_w - pad - text_width(shown, ts), y, shown,
                ink.r, ink.g, ink.b, 1.F, ts);
    }
    if (look.hints < 0.5F)
        return;
    const float hs = look.hint_size;
    const float hint_y =
        panel_y + look.rows_top + static_cast<float>(rows) * row_h + 4.F;
    const float hint_w = panel_w - 2.F * pad;
    ui_text(ui, panel_x + pad, hint_y,
            clip_text(fixture_panel_focused()
                          ? "j k field   , . nudge   Enter types"
                          : "F9 edits the fields",
                      hint_w, hs),
            kMuted.r, kMuted.g, kMuted.b, 1.F, hs);
    ui_text(ui, panel_x + pad, hint_y + 22.F * hs,
            clip_text(type == dcc::PreviewObjectType::camera
                          ? "G moves   R aims   Numpad 0 views"
                      : fixture_panel_focused()
                          ? "G moves   R aims   Esc/F9 closes"
                          : "G moves   R aims",
                      hint_w, hs),
            kMuted.r, kMuted.g, kMuted.b, 1.F, hs);
}
} // namespace formwright_viewport
