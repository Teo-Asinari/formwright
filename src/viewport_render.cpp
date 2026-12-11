// The 3D pass of a frame: shadows, GPU paint, meshes, outline, grid,
// UV islands, the sculpt reticle and gizmos.
#include "crash_log.hpp"
#include "dcc/brush_dynamics.hpp"
#include "viewport_app.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>

namespace formwright_viewport {

namespace {

// Where the mesh program takes a draw's BsdfInputs.
struct BsdfUniforms {
    GLint emission, has_emissive_map, alpha, layers, sheen, specular;
    explicit BsdfUniforms(GLuint program)
        : emission(glGetUniformLocation(program, "emission")),
          has_emissive_map(glGetUniformLocation(program, "has_emissive_map")),
          alpha(glGetUniformLocation(program, "bsdf_alpha")),
          layers(glGetUniformLocation(program, "bsdf_layers")),
          sheen(glGetUniformLocation(program, "bsdf_sheen")),
          specular(glGetUniformLocation(program, "bsdf_specular")) {}
    // `emissive_map`: the emissive slot holds a map, which then stands for
    // the emission colour.
    void set(const dcc::BsdfInputs &b, bool emissive_map) const {
        glUniform4f(emission, b.emission_color.x, b.emission_color.y,
                    b.emission_color.z, b.emission_strength);
        glUniform1i(has_emissive_map, emissive_map ? 1 : 0);
        glUniform4f(alpha, b.alpha, static_cast<float>(b.alpha_mode),
                    b.alpha_cutoff, b.transmission);
        glUniform4f(layers, b.ior, b.coat, b.coat_roughness, b.sheen);
        glUniform4f(sheen, b.sheen_roughness, b.sheen_tint.x, b.sheen_tint.y,
                    b.sheen_tint.z);
        glUniform4f(specular, b.specular_level, b.specular_tint.x,
                    b.specular_tint.y, b.specular_tint.z);
    }
};

} // namespace

void Viewport::render_scene(FrameLocals &locals) {
    scene_marks.mark(0);
    sync_camera_view();
    // Transactional transforms and object identity are consumed from the
    // latest immutable evaluation snapshot. PreviewScene remains the sole
    // geometry owner, so this does not duplicate large editable meshes in
    // Scene.
    if (hashed_geometry_revision != geometry_revision) {
        refresh_preview_textures();
        rehash_preview();
        hashed_geometry_revision = geometry_revision;
    }
    const auto dependency_hash = render_dependency_hash();
    if (dependency_hash != evaluation_render_hash) {
        evaluation_render_hash = dependency_hash;
        evaluation_revision =
            evaluation.publish(bridge.history().scene(), dependency_hash);
        publish_render_evaluation();
    }
    const auto evaluated = evaluation.snapshot();
    const auto render_revision = evaluated->revision;
    if (render_revision != evaluation_revision ||
        evaluated->render_hash != evaluation_render_hash)
        models_dirty = true;
    int &width = locals.width;
    int &height = locals.height;
    drawable_size(width, height);
    // The 3D pass renders at the panel's full resolution; width and height
    // above are logical, for the pointer-facing sums and the UI.
    int fb_w{}, fb_h{};
    framebuffer_size(fb_w, fb_h);
    if (models_dirty)
        rebuild_models();
    const auto cached = render_evaluation;
    const bool cache_current = cached && cached->revision == render_revision &&
                               cached->render_hash == evaluated->render_hash &&
                               xf == Xf::none && pose_xf == PoseXf::none;
    const auto &render_models =
        cache_current ? cached->object_models : this->object_model;
    const auto &render_deleted =
        cache_current ? cached->object_deleted : this->object_deleted;
    const auto &render_draws = cache_current ? cached->draws : scene.draws;
    const auto &render_channels =
        cache_current ? cached->channels : draw_channels;
    const auto render_ambient =
        cache_current ? cached->ambient : scene.ambient;
    const auto render_exposure = cache_current ? cached->exposure : exposure;
    const auto render_env_exposure =
        cache_current ? cached->env_exposure : env_exposure;
    const auto render_shadows =
        cache_current ? cached->shadows_on : shadows_on;
    const auto render_shade =
        cache_current ? cached->shade_mode : static_cast<std::uint8_t>(shade);
    // Path Traced shading rasterizes like Rendered underneath its image.
    const bool rendered =
        render_shade == static_cast<std::uint8_t>(Shade::render) ||
        render_shade == static_cast<std::uint8_t>(Shade::path);
    // Orbit, pan and zoom write these directly. Reading them from the
    // published snapshot would show the camera from the last non-camera edit.
    const auto render_target = target;
    const auto render_yaw = yaw;
    const auto render_pitch = pitch;
    const auto render_distance = distance;
    const auto render_ortho = ortho;
    const dcc::Vec3 render_offset{
        render_distance * std::cos(render_pitch) * std::sin(render_yaw),
        render_distance * std::sin(render_pitch),
        render_distance * std::cos(render_pitch) * std::cos(render_yaw)};
    const auto eye = add(render_target, render_offset);
    // Clip planes in proportion to the orbit, as a fixed 0.05..100 cut the
    // grid and the scene off once the view pulled back far enough, and clipped
    // close-ups. A million to one keeps 24-bit depth fine at the target.
    const float far_clip = std::max(render_distance * 2000.F, 100.F);
    const float near_clip = std::max(render_distance * 0.002F, 1e-5F);
    auto set_camera = [&](GLuint prog) {
        glUseProgram(prog);
        glUniform3f(glGetUniformLocation(prog, "camera_pos"), eye.x, eye.y,
                    eye.z);
        glUniform3f(glGetUniformLocation(prog, "camera_target"),
                    render_target.x, render_target.y, render_target.z);
        glUniform1f(glGetUniformLocation(prog, "aspect"),
                    static_cast<float>(width) / static_cast<float>(height));
        glUniform1i(glGetUniformLocation(prog, "ortho"), render_ortho ? 1 : 0);
        const float frame =
            camera_ortho_half > 0.F
                ? camera_ortho_half
                : render_distance * std::tan(std::max(view_half, 0.01F));
        glUniform1f(glGetUniformLocation(prog, "ortho_scale"), 1.F / frame);
        glUniform1f(glGetUniformLocation(prog, "view_half"),
                    std::max(view_half, 0.01F));
        glUniform2f(glGetUniformLocation(prog, "view_shift"), view_shift[0],
                    view_shift[1]);
        glUniform1f(glGetUniformLocation(prog, "near_clip"), near_clip);
        glUniform1f(glGetUniformLocation(prog, "far_clip"), far_clip);
    };
    std::vector<dcc::PreviewLight> render_lights;
    render_lights.reserve(8);
    if (cache_current) {
        render_lights = cached->lights;
    } else {
        render_lights =
            viewport_lights(scene, rendered, render_models, render_deleted);
    }
    // A collection instance's lights shine too, while the fixed list has room.
    for (const auto &instance : object_instances) {
        if (render_lights.size() >= 8)
            break;
        const auto index = dcc::preview_component_index(
            scene.objects, instance.mesh, dcc::PreviewObjectType::light);
        if (index < 0 ||
            static_cast<std::size_t>(index) >= scene.lights.size())
            continue;
        Mat4 model;
        model.m = instance.model;
        auto light = scene.lights[static_cast<std::size_t>(index)];
        light.position = mat4_point(model, light.position);
        light.direction = normalize(mat4_vector(model, light.direction));
        render_lights.push_back(light);
    }
    light_count = static_cast<int>(render_lights.size());
    for (int i = 0; i < light_count; ++i) {
        const auto &light = render_lights[static_cast<std::size_t>(i)];
        const auto at3 = static_cast<std::size_t>(i) * 3U;
        const auto at4 = static_cast<std::size_t>(i) * 4U;
        light_color[at3] = light.color.x;
        light_color[at3 + 1] = light.color.y;
        light_color[at3 + 2] = light.color.z;
        light_position[at3] = light.position.x;
        light_position[at3 + 1] = light.position.y;
        light_position[at3 + 2] = light.position.z;
        light_direction[at3] = light.direction.x;
        light_direction[at3 + 1] = light.direction.y;
        light_direction[at3 + 2] = light.direction.z;
        light_params[at4] =
            static_cast<float>(static_cast<std::uint8_t>(light.type));
        light_params[at4 + 1] = light.intensity;
        light_params[at4 + 2] = light.inner_cos;
        light_params[at4 + 3] = light.outer_cos;
    }
    const bool use_render_visibility = rendered;
    // The high-poly a paint session bakes from usually encloses the
    // low-poly: drawn, it would hide the paint and stop every dab in the
    // visibility prepass. Paint mode sets it aside, as sculpt does its
    // object; its own visibility flags are untouched.
    const auto paint_source_aside = [&](int owner) {
        return paint.painting() && paint.bake_source >= 0 &&
               owner == paint.bake_source && owner != paint.object;
    };
    auto owner_hidden = [&](int owner) {
        // No owner, no draw. Every draw in a loaded scene belongs to an
        // object; one that does not is a stale range no object points at any
        // more, and it cannot be selected, hidden or deleted -- so drawing it
        // means geometry on screen that nothing in the interface can reach.
        if (owner < 0 || (sculpt_on && owner == sculpt_object))
            return true;
        if (sculpt_on && sculpt_isolate)
            return true;
        if (paint_source_aside(owner))
            return true;
        return dcc::preview_object_hidden(
            scene.objects, owner, use_render_visibility, render_deleted);
    };
    // Geometry-only replay for the passes that care about position and nothing
    // else: the shadow map and the paint depth prepass.
    auto draw_scene_geometry = [&](GLint pass_model_loc) {
        glBindVertexArray(vao);
        int bound = -2;
        for (std::size_t di = 0; di < render_draws.size(); ++di) {
            const int owner = draw_owner[di];
            if (owner_hidden(owner))
                continue;
            if (owner != bound) {
                bound = owner;
                static const Mat4 identity{};
                const bool transformed =
                    owner >= 0 &&
                    owner < static_cast<int>(render_models.size());
                const auto &model =
                    transformed
                        ? render_models[static_cast<std::size_t>(owner)]
                        : identity;
                glUniformMatrix4fv(pass_model_loc, 1, GL_FALSE,
                                   model.m.data());
            }
            const auto &draw = render_draws[di];
            glDrawElements(GL_TRIANGLES,
                           static_cast<GLsizei>(draw.index_count),
                           GL_UNSIGNED_INT,
                           reinterpret_cast<const void *>(
                               static_cast<std::uintptr_t>(draw.first_index) *
                               sizeof(std::uint32_t)));
        }
        // What collection instances show casts its own shadow.
        for (const auto &instance : object_instances) {
            glUniformMatrix4fv(pass_model_loc, 1, GL_FALSE,
                               instance.model.data());
            const auto &source =
                scene.objects[static_cast<std::size_t>(instance.mesh)];
            for (std::uint32_t d = 0; d < source.draw_count; ++d)
                if (const auto di = std::size_t{source.first_draw} + d;
                    di < render_draws.size()) {
                    const auto &draw = render_draws[di];
                    glDrawElements(
                        GL_TRIANGLES, static_cast<GLsizei>(draw.index_count),
                        GL_UNSIGNED_INT,
                        reinterpret_cast<const void *>(
                            static_cast<std::uintptr_t>(draw.first_index) *
                            sizeof(std::uint32_t)));
                }
        }
    };

    // --- cached directional shadow map ------------------------------------
    int shadow_light = -1;
    if (render_shadows && rendered) {
        float best = 0.F;
        for (int i = 0; i < light_count; ++i) {
            const auto &light = render_lights[static_cast<std::size_t>(i)];
            if (light.type != dcc::PreviewLightType::directional)
                continue;
            const float power =
                light.intensity *
                (light.color.x + light.color.y + light.color.z);
            if (power > best) {
                best = power;
                shadow_light = i;
            }
        }
    }
    dcc::ShadowFit shadow_fit{};
    if (shadow_light >= 0) {
        auto light_dir =
            render_lights[static_cast<std::size_t>(shadow_light)].direction;
        if (dot(light_dir, light_dir) < 1e-10F)
            light_dir = {0.F, -1.F, 0.F};
        light_dir = normalize(light_dir);
        dcc::Vec3 scene_lo{lo[0], lo[1], lo[2]};
        dcc::Vec3 scene_hi{hi[0], hi[1], hi[2]};
        // A collection instance can stand outside the objects' own bounds.
        for (const auto &instance : object_instances) {
            const auto mesh = static_cast<std::size_t>(instance.mesh);
            if (mesh >= object_frames.size() ||
                !object_frames[mesh].has_bounds)
                continue;
            Mat4 model;
            model.m = instance.model;
            const auto &frame = object_frames[mesh];
            for (int corner = 0; corner < 8; ++corner) {
                const auto at = mat4_point(
                    model, {(corner & 1) != 0 ? frame.hi.x : frame.lo.x,
                            (corner & 2) != 0 ? frame.hi.y : frame.lo.y,
                            (corner & 4) != 0 ? frame.hi.z : frame.lo.z});
                scene_lo = {std::min(scene_lo.x, at.x),
                            std::min(scene_lo.y, at.y),
                            std::min(scene_lo.z, at.z)};
                scene_hi = {std::max(scene_hi.x, at.x),
                            std::max(scene_hi.y, at.y),
                            std::max(scene_hi.z, at.z)};
            }
        }
        shadow_fit =
            dcc::fit_directional_shadow(light_dir, scene_lo, scene_hi);
        const dcc::ShadowCacheKey key{
            light_dir,
            scene_lo,
            scene_hi,
            transform_revision,
            static_cast<std::uint32_t>(kShadowResolution),
            dcc::preview_visibility_hash(scene, render_deleted) ^
                (sculpt_on && sculpt_isolate ? 0x9E3779B97F4A7C15ULL : 0ULL)};
        if (!shadow_fit.valid) {
            shadow_light = -1;
        } else if (shadow_tex == 0 ||
                   dcc::shadow_cache_stale(shadow_key, key)) {
            // Redraw this costly pass only when the light, bounds, object
            // transforms or visibility changed.
            shadow_key = key;
            if (shadow_tex == 0)
                make_shadow_target(shadow_fbo, shadow_tex, kShadowResolution);
            glBindFramebuffer(GL_FRAMEBUFFER, shadow_fbo);
            glViewport(0, 0, kShadowResolution, kShadowResolution);
            glEnable(GL_DEPTH_TEST);
            glDepthMask(GL_TRUE);
            glDisable(GL_BLEND);
            glClear(GL_DEPTH_BUFFER_BIT);
            glUseProgram(shadow_pipe);
            glUniformMatrix4fv(
                glGetUniformLocation(shadow_pipe, "light_matrix"), 1, GL_FALSE,
                shadow_fit.view_projection.data());
            draw_scene_geometry(glGetUniformLocation(shadow_pipe, "model"));
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
        }
    }

    // The prepass is only valid for the camera and the object pose it was
    // rendered from, and it is kept across a whole stroke. Anything that moves
    // either -- an orbit, a pan, the wheel, a numpad view, the ortho toggle,
    // framing, a transform -- has to make it stale, or the brush starts
    // painting through geometry or refusing to paint at all.
    const PaintDepthKey depth_key{yaw,           pitch,
                                  distance,      target.x,
                                  target.y,      target.z,
                                  ortho,         transform_revision,
                                  view_half,     camera_ortho_half,
                                  view_shift[0], view_shift[1]};
    if (!(depth_key == last_depth_key)) {
        depth_ready = false;
        uv_ready = false;
        last_depth_key = depth_key;
    }
    // The painted object's UV per screen pixel, for smudge, clone and the
    // fill bucket: rebuilt, like the depth prepass, only when the camera or
    // the mesh moved.
    if (paint.painting() && paint.object >= 0 &&
        static_cast<std::size_t>(paint.object) < render_models.size() &&
        (bucket_pending ||
         (!pending_dabs.empty() && (paint_tool == PaintTool::smudge ||
                                    paint_tool == PaintTool::clone))) &&
        (!uv_ready || paint_uv_revision != geometry_revision) &&
        ensure_screen_uv(fb_w, fb_h)) {
        glBindFramebuffer(GL_FRAMEBUFFER, paint_uv_fbo);
        glViewport(0, 0, fb_w, fb_h);
        glEnable(GL_DEPTH_TEST);
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);
        glClearColor(0.F, 0.F, 0.F, 0.F);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        set_camera(paint_uv_pipe);
        glUniformMatrix4fv(
            glGetUniformLocation(paint_uv_pipe, "model"), 1, GL_FALSE,
            render_models[static_cast<std::size_t>(paint.object)].m.data());
        const auto &uv_node =
            scene.objects[static_cast<std::size_t>(paint.object)];
        const auto uv_last = std::min<std::size_t>(
            static_cast<std::size_t>(uv_node.first_draw) + uv_node.draw_count,
            render_draws.size());
        glBindVertexArray(vao);
        for (std::size_t di = uv_node.first_draw; di < uv_last; ++di)
            glDrawElements(
                GL_TRIANGLES,
                static_cast<GLsizei>(render_draws[di].index_count),
                GL_UNSIGNED_INT,
                reinterpret_cast<const void *>(
                    static_cast<std::uintptr_t>(render_draws[di].first_index) *
                    sizeof(std::uint32_t)));
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        uv_ready = true;
        paint_uv_revision = geometry_revision;
    }
    if (bucket_pending) {
        if (paint.painting() && uv_ready)
            run_bucket_fill(fb_w, fb_h);
        bucket_pending = false;
    }
    // The freeze map the model's tint reads, rebuilt here (outside every
    // pass) when picking changed it; a no-op otherwise.
    const bool freeze_shown = ensure_paint_freeze();

    // --- GPU paint --------------------------------------------------------
    paint_frame_time = PaintTiming{};
    bool paint_stroke_finished = false;
    const auto paint_block_start = PaintClock::now();
    if (!pending_dabs.empty()) {
        if (paint.active() && paint.layer() == nullptr)
            pending_dabs.clear();
        // With no channel armed the pass would write nothing anywhere, so it
        // is not made. The stroke start already said why.
        if (armed_count() == 0)
            pending_dabs.clear();
        if (paint.active() &&
            dcc::paint_target_available(paint.object, scene.objects.size(),
                                        render_deleted) &&
            !pending_dabs.empty()) {
            auto &target_layer = *paint.layer();
            // Built here, before any pass of this flush binds a target.
            const bool freeze_ready = ensure_paint_freeze();
            if (paint_depth_w != fb_w || paint_depth_h != fb_h) {
                make_paint_depth_target(paint_depth_fbo, paint_depth_tex,
                                        paint_depth_rbo, fb_w, fb_h);
                paint_depth_w = fb_w;
                paint_depth_h = fb_h;
                depth_ready = false;
            }
            const auto forward = normalize(sub(target, eye));
            const float plane_w = -dot(forward, eye);
            if (!depth_ready) {
                glBindFramebuffer(GL_FRAMEBUFFER, paint_depth_fbo);
                glViewport(0, 0, fb_w, fb_h);
                glEnable(GL_DEPTH_TEST);
                glDepthMask(GL_TRUE);
                glDisable(GL_BLEND);
                // The sentinel the visibility policy reads as "no surface
                // here".
                glClearColor(dcc::kPaintClearDepth, 0.F, 0.F, 1.F);
                glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
                set_camera(paint_depth_pipe);
                glUniform4f(
                    glGetUniformLocation(paint_depth_pipe, "view_depth_plane"),
                    forward.x, forward.y, forward.z, plane_w);
                draw_scene_geometry(
                    glGetUniformLocation(paint_depth_pipe, "model"));
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                depth_ready = true;
            }
            // Every armed channel goes into the one pass the dab already
            // makes: the shader gates each output on its own alpha, so a
            // stroke that lays down base colour, roughness and metallic
            // together costs exactly what a single-channel stroke costs. Alpha
            // 0 on a disarmed channel leaves it untouched by the same blend.
            std::array<float, kChannelCount * 4> brush_values{};
            // On a mask the stroke is one gray value through output 0, which
            // the draw buffers route to the mask attachment.
            const bool on_mask = paint.mask_target &&
                                 paint.layer() != nullptr &&
                                 paint.layer()->has_mask();
            if (on_mask) {
                const float v = paint.mask_white ? 1.F : 0.F;
                brush_values[0] = v;
                brush_values[1] = v;
                brush_values[2] = v;
                brush_values[3] = 1.F;
            }
            for (std::size_t c = 0; c < kChannelCount && !on_mask; ++c) {
                if (!channel_armed[c])
                    continue;
                const auto value = channel_paint_value(c);
                brush_values[c * 4 + 0] = value.r;
                brush_values[c * 4 + 1] = value.g;
                brush_values[c * 4 + 2] = value.b;
                brush_values[c * 4 + 3] = 1.F;
            }
            static const Mat4 identity{};
            const auto paint_object = static_cast<std::size_t>(paint.object);
            const auto &model = paint_object < render_models.size()
                                    ? render_models[paint_object]
                                    : identity;
            const auto &node = scene.objects[paint_object];
            const auto last_draw = std::min<std::size_t>(
                static_cast<std::size_t>(node.first_draw) + node.draw_count,
                render_draws.size());
            const auto resolution =
                static_cast<std::uint32_t>(paint.resolution);
            // Geometry, not state: this is a no-op on every flush after the
            // first.
            const bool skirt_ready = build_paint_skirt(
                paint, scene, paint.object, geometry_revision);
            // No stencil, no skirt on the dab pass. A seam is a worse artefact
            // than no seam fix, but a doubled "over" is worse than both.
            const bool stencil_ready =
                skirt_ready && ensure_paint_stencil(paint);
            // Shared brush state. Both the coverage pass and the dab pass are
            // the same program compiled two ways, so they take the same
            // uniforms.
            // Tools other than paint rework the layer: they read a copy of
            // it and write every channel. On a mask, every tool paints.
            const bool reworking = !on_mask &&
                                   paint_tool != PaintTool::paint &&
                                   paint_tool != PaintTool::fill;
            if (reworking && paint_tool == PaintTool::clone) {
                if (!clone_source_set) {
                    say("Clone: Alt+click (or Ctrl+Alt+C) sets the source");
                    pending_dabs.clear();
                } else if (!clone_offset_set && !pending_dabs.empty()) {
                    clone_offset_x = clone_source_x - pending_dabs.front().x;
                    clone_offset_y = clone_source_y - pending_dabs.front().y;
                    clone_offset_set = true;
                }
            }
            sync_paint_brush_images();
            // A cluster lays several dabs at each step, each scattered and
            // varied by its own serial; the reworking tools keep one.
            if (paint_tool == PaintTool::paint && paint_dynamics.cluster > 1) {
                const auto copies = static_cast<std::size_t>(std::clamp(
                    paint_dynamics.cluster, 1, dcc::kMaxBrushCluster));
                std::vector<dcc::BrushDab> clustered;
                clustered.reserve(pending_dabs.size() * copies);
                for (const auto &dab : pending_dabs)
                    clustered.insert(clustered.end(), copies, dab);
                pending_dabs = std::move(clustered);
            }
            // Per dab, the motion since the one before, for smudge.
            std::vector<std::array<float, 2>> dab_motion(pending_dabs.size());
            for (std::size_t i = 0; i < pending_dabs.size(); ++i) {
                if (smudge_have_last)
                    dab_motion[i] = {pending_dabs[i].x - smudge_last_x,
                                     pending_dabs[i].y - smudge_last_y};
                smudge_last_x = pending_dabs[i].x;
                smudge_last_y = pending_dabs[i].y;
                smudge_have_last = true;
            }
            const auto set_brush = [&](GLuint pipe) {
                set_camera(pipe);
                glUniform1i(glGetUniformLocation(pipe, "scene_depth"), 0);
                glUniform4f(glGetUniformLocation(pipe, "view_depth_plane"),
                            forward.x, forward.y, forward.z, plane_w);
                glUniform2f(glGetUniformLocation(pipe, "region_size"),
                            static_cast<float>(width),
                            static_cast<float>(height));
                glUniform1f(glGetUniformLocation(pipe, "brush_hardness"),
                            brush_hardness);
                glUniform1f(glGetUniformLocation(pipe, "brush_opacity"),
                            brush_opacity);
                glUniform4fv(glGetUniformLocation(pipe, "brush_values"),
                             static_cast<GLsizei>(kPageChannels),
                             brush_values.data());
                glUniformMatrix4fv(glGetUniformLocation(pipe, "model"), 1,
                                   GL_FALSE, model.m.data());
                glUniform1i(glGetUniformLocation(pipe, "tool"),
                            reworking ? static_cast<GLint>(paint_tool) : 0);
                glUniform1f(glGetUniformLocation(pipe, "tool_radius"),
                            std::max(1.5F, brush_radius * 0.08F));
                glUniform2f(glGetUniformLocation(pipe, "clone_offset"),
                            clone_offset_x, clone_offset_y);
                // Smudge and clone fetch from where the pointer is, which a
                // mirror image of the stroke is not, so they paint one side.
                const bool mirrored =
                    !reworking || (paint_tool != PaintTool::smudge &&
                                   paint_tool != PaintTool::clone);
                const auto images =
                    mirrored
                        ? dcc::mirror_images(paint_mirror[0], paint_mirror[1],
                                             paint_mirror[2])
                        : dcc::mirror_images(false, false, false);
                glUniform3fv(glGetUniformLocation(pipe, "mirror_scale"),
                             static_cast<GLsizei>(images.size()),
                             images.front().data());
                glUniform1i(glGetUniformLocation(pipe, "mirror_count"),
                            static_cast<GLint>(images.size()));
                const std::array<GLint, kPageChannels> source_units{1, 2, 3, 4,
                                                                    5, 6, 7};
                glUniform1iv(glGetUniformLocation(pipe, "source"),
                             static_cast<GLsizei>(kPageChannels),
                             source_units.data());
                glUniform1i(glGetUniformLocation(pipe, "screen_uv"), 8);
                const auto &alpha = sculpt_brush.alpha;
                const bool alpha_on =
                    paint_image_enabled && !paint_profile_stencil &&
                    !paint_alpha_image.empty() && paint_alpha_from != nullptr;
                glUniform1i(glGetUniformLocation(pipe, "use_alpha"),
                            alpha_on ? 1 : 0);
                glUniform1i(glGetUniformLocation(pipe, "brush_alpha"), 9);
                glUniform2f(glGetUniformLocation(pipe, "alpha_scale"),
                            alpha.scale > 1e-3F ? alpha.scale : 1.F,
                            paint_alpha_scale_y);
                glUniform1i(glGetUniformLocation(pipe, "image_channel"),
                            static_cast<GLint>(paint_image_channel));
                glUniform1f(glGetUniformLocation(pipe, "image_opacity"),
                            paint_image_opacity);
                glUniform1i(glGetUniformLocation(pipe, "mask_material_values"),
                            paint_image_coverage ? 1 : 0);
                glUniform1i(glGetUniformLocation(pipe, "profile_stencil"),
                            paint_profile_stencil ? 1 : 0);
                glUniform1f(glGetUniformLocation(pipe, "profile_strength"),
                            paint_profile_strength);
                glUniform1i(glGetUniformLocation(pipe, "profile_invert"),
                            paint_profile_invert ? 1 : 0);
                glUniform1i(glGetUniformLocation(pipe, "profile_usage"), 0);
                glUniform3f(glGetUniformLocation(pipe, "color_jitter"),
                            paint_dynamics.hue_jitter,
                            paint_dynamics.saturation_jitter,
                            paint_dynamics.value_jitter);
                const bool stencil_on =
                    paint_image_enabled && paint_profile_stencil &&
                    sculpt_stencil.visible && !sculpt_stencil.empty() &&
                    paint_stencil_from != nullptr;
                glUniform1i(glGetUniformLocation(pipe, "use_stencil"),
                            stencil_on ? 1 : 0);
                glUniform1i(glGetUniformLocation(pipe, "stencil_map"), 10);
                glUniform4f(glGetUniformLocation(pipe, "stencil_frame"),
                            sculpt_stencil.center_x, sculpt_stencil.center_y,
                            std::cos(sculpt_stencil.rotation),
                            std::sin(sculpt_stencil.rotation));
                glUniform2f(glGetUniformLocation(pipe, "stencil_size"),
                            sculpt_stencil.scale > 1e-6F ? sculpt_stencil.scale
                                                         : 0.5F,
                            paint_stencil_height > 0.F ? paint_stencil_height
                                                       : sculpt_stencil.scale);
                glActiveTexture(texture_unit(9));
                glBindTexture(GL_TEXTURE_2D,
                              alpha_on ? paint_alpha_tex : paint_depth_tex);
                glActiveTexture(texture_unit(10));
                glBindTexture(GL_TEXTURE_2D, stencil_on ? paint_stencil_tex
                                                        : paint_depth_tex);
                glUniform1i(glGetUniformLocation(pipe, "use_freeze"),
                            freeze_ready ? 1 : 0);
                glUniform1i(glGetUniformLocation(pipe, "freeze_map"), 11);
                glActiveTexture(texture_unit(11));
                glBindTexture(GL_TEXTURE_2D, freeze_ready ? paint.freeze_tex
                                                          : paint_depth_tex);
                glActiveTexture(GL_TEXTURE0);
            };
            // One pass per batch of up to kMaxDabsPerBatch dabs, rather than
            // one pass per dab. This is the change that makes a brisk drag on
            // a million-triangle object cost one rasterisation of its UV space
            // instead of dozens.
            std::array<float, dcc::kMaxDabsPerBatch * 4> dab_uniforms{};
            std::array<float, dcc::kMaxDabsPerBatch * 4> dab_extra{};
            const auto submit_batches = [&](GLuint pipe, bool with_skirt,
                                            bool use_stencil) {
                const auto dabs_loc = glGetUniformLocation(pipe, "brush_dabs");
                const auto count_loc =
                    glGetUniformLocation(pipe, "brush_dab_count");
                const auto bounds_loc =
                    glGetUniformLocation(pipe, "brush_bounds");
                std::uint64_t batches = 0;
                if (use_stencil) {
                    glEnable(GL_STENCIL_TEST);
                    glStencilMask(0xFF);
                }
                for (std::size_t base = 0; base < pending_dabs.size();
                     base += dcc::kMaxDabsPerBatch) {
                    const auto count = std::min(dcc::kMaxDabsPerBatch,
                                                pending_dabs.size() - base);
                    const std::span<const dcc::BrushDab> batch(
                        pending_dabs.data() + base, count);
                    for (std::size_t i = 0; i < count; ++i) {
                        // Jitter from the dab's serial, not the frame, so
                        // the coverage and dab passes place it alike.
                        const auto serial = paint_dab_serial + base + i;
                        const auto rand = [&](std::uint64_t salt) {
                            std::uint64_t z =
                                (serial + salt * 0x9E3779B97F4A7C15ULL) *
                                0xBF58476D1CE4E5B9ULL;
                            z ^= z >> 31U;
                            z *= 0x94D049BB133111EBULL;
                            z ^= z >> 29U;
                            return static_cast<float>(z >> 40U) * 0x1.0p-24F;
                        };
                        const float spread = paint_scatter * brush_radius;
                        dab_uniforms[i * 4 + 0] =
                            batch[i].x + spread * (rand(1) * 2.F - 1.F);
                        dab_uniforms[i * 4 + 1] =
                            batch[i].y + spread * (rand(2) * 2.F - 1.F);
                        // Size, opacity, an extra turn and a colour seed,
                        // from pressure and the dynamics' jitter.
                        const auto vary =
                            dcc::vary_dab(paint_dynamics, paint_size_jitter,
                                          batch[i].pressure, serial);
                        dab_uniforms[i * 4 + 2] =
                            brush_radius * vary.radius_scale;
                        const auto &alpha = sculpt_brush.alpha;
                        const auto &mv = dab_motion[base + i];
                        float turn = alpha.rotation;
                        if (paint_random_turn) {
                            turn += rand(4) * 6.2831853F;
                        } else {
                            if (alpha.follow_stroke &&
                                (mv[0] != 0.F || mv[1] != 0.F))
                                turn += std::atan2(mv[1], mv[0]);
                            turn += vary.turn;
                        }
                        dab_extra[i * 4 + 2] = turn;
                        dab_extra[i * 4 + 3] = vary.color_seed;
                        // The Windows WM_POINTER path stores normalized pen
                        // pressure in the dab's w component; the shader
                        // multiplies it into falloff.
                        dab_uniforms[i * 4 + 3] = vary.opacity;
                    }
                    const auto bounds = dcc::dab_batch_bounds(
                        batch, brush_radius * (1.F + paint_scatter));
                    glUniform4fv(dabs_loc, static_cast<GLsizei>(count),
                                 dab_uniforms.data());
                    for (std::size_t i = 0; i < count; ++i) {
                        dab_extra[i * 4 + 0] = dab_motion[base + i][0];
                        dab_extra[i * 4 + 1] = dab_motion[base + i][1];
                    }
                    glUniform4fv(glGetUniformLocation(pipe, "brush_extra"),
                                 static_cast<GLsizei>(count),
                                 dab_extra.data());
                    glUniform1i(count_loc, static_cast<GLint>(count));
                    glUniform4f(bounds_loc, bounds.min_x, bounds.min_y,
                                bounds.max_x, bounds.max_y);
                    // A batch is exactly one "over", so the mask that keeps a
                    // texel to one contribution is per batch, not per flush.
                    // The scissor is still on, so the clear costs the dirty
                    // rect, not the atlas.
                    if (use_stencil) {
                        glClear(GL_STENCIL_BUFFER_BIT);
                        glStencilFunc(GL_ALWAYS, 1, 0xFF);
                        glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
                    }
                    glBindVertexArray(vao);
                    for (std::size_t di = node.first_draw; di < last_draw;
                         ++di) {
                        const auto &draw = render_draws[di];
                        glDrawElements(
                            GL_TRIANGLES,
                            static_cast<GLsizei>(draw.index_count),
                            GL_UNSIGNED_INT,
                            reinterpret_cast<const void *>(
                                static_cast<std::uintptr_t>(draw.first_index) *
                                sizeof(std::uint32_t)));
                    }
                    if (with_skirt && paint.skirt_vertices > 0) {
                        // EQUAL 0 skips whatever the mesh just claimed; INCR
                        // then claims it, so the wedge where two consecutive
                        // border quads overlap at a convex corner is still
                        // painted exactly once. REPLACE cannot do this job:
                        // the reference is shared with the test, so passing on
                        // 0 would write 0 and let the next quad through.
                        if (use_stencil) {
                            glStencilFunc(GL_EQUAL, 0, 0xFF);
                            glStencilOp(GL_KEEP, GL_KEEP, GL_INCR);
                        }
                        glBindVertexArray(paint.skirt_vao);
                        glDrawArrays(GL_TRIANGLES, 0, paint.skirt_vertices);
                    }
                    ++batches;
                }
                if (use_stencil)
                    glDisable(GL_STENCIL_TEST);
                return batches;
            };

            // --- which tiles can this batch reach
            // ------------------------------- The dab pass already rasterises
            // in UV space, so the same program in coverage mode answers that
            // exactly, in one pass, on the GPU. What it replaces was a CPU
            // projection of every triangle of the object, once per batch: 139
            // ms a frame on an 819k-triangle object.
            const auto coverage_start = PaintClock::now();
            dcc::TileMask tile_mask;
            bool coverage_ready = false;
            // Two reasons to pay for a coverage pass: undo still has tiles
            // left to learn about, or the scissor it produced last time was
            // worth having. A stroke whose atlas is entirely captured -- a
            // fragmented UV layout reaches that within a few flushes -- needs
            // neither, and a stroke that has already blown the undo budget
            // needs only the scissor.
            const auto tile_span = (static_cast<std::uint64_t>(resolution) +
                                    dcc::kPaintUndoTileSize - 1) /
                                   dcc::kPaintUndoTileSize;
            const auto tiles_complete =
                paint_history.stroke_tile_count() >= tile_span * tile_span;
            const bool want_coverage =
                (paint_history.stroke_recording() && !tiles_complete) ||
                paint_scissor_fraction < 0.5F;
            // Keep the first landed flush exact, so strokes missing the
            // object still report no paint. Subsequent flushes can
            // conservatively capture extra tiles without waiting for the GPU
            // to name them.
            static const bool force_gpu_coverage =
                SDL_getenv("FORMWRIGHT_PAINT_GPU_COVERAGE") != nullptr;
            if (want_coverage && paint_stroke_landed && !force_gpu_coverage) {
                const auto bounds = dcc::dab_batch_bounds(
                    pending_dabs, brush_radius * (1.F + paint_scatter));
                // A conservative mask may name tiles the dabs miss; that
                // costs undo memory, nothing else, now that captures do not
                // wait. So it is taken while what it would capture still
                // fits the stroke's undo budget, and only past that is the
                // exact (stalling) GPU mask worth its wait: it can keep a
                // stroke undoable that the broader one would not.
                std::size_t per_tile = 0;
                constexpr std::size_t kTexels =
                    std::size_t{dcc::kPaintUndoTileSize} *
                    dcc::kPaintUndoTileSize;
                if (on_mask)
                    per_tile = kTexels * 4 * 2;
                else
                    for (std::size_t c = 0; c < kChannelCount; ++c)
                        if (reworking || brush_values[c * 4 + 3] > 0.F)
                            per_tile +=
                                kTexels * (channel_is_wide(c) ? 8U : 4U) * 2;
                const auto budget = paint_history.memory_budget_bytes();
                const auto used = paint_history.stroke_bytes();
                const auto tiles_across = static_cast<std::size_t>(tile_span);
                const std::size_t max_tiles =
                    !paint_history.stroke_recording() || per_tile == 0
                        ? tiles_across * tiles_across
                        : (budget > used ? budget - used : 0) / per_tile;
                if (auto fast = conservative_paint_tiles(
                        bounds,
                        !reworking || (paint_tool != PaintTool::smudge &&
                                       paint_tool != PaintTool::clone),
                        max_tiles)) {
                    tile_mask = std::move(*fast);
                    coverage_ready = true;
                    ++paint_frame_time.cpu_coverage;
                }
            }
            if (want_coverage && !coverage_ready &&
                ensure_paint_coverage(paint)) {
                ++paint_frame_time.gpu_coverage;
                const int mid = paint.resolution / kCoverageFirstFactor;
                const int tiles = mid / kCoverageSecondFactor;
                glBindFramebuffer(GL_FRAMEBUFFER, paint.coverage_fbo);
                glViewport(0, 0, paint.resolution, paint.resolution);
                glDisable(GL_DEPTH_TEST);
                glDepthMask(GL_FALSE);
                glDisable(GL_BLEND);
                glClearColor(0.F, 0.F, 0.F, 1.F);
                glClear(GL_COLOR_BUFFER_BIT);
                set_brush(paint_coverage_pipe);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, paint_depth_tex);
                // The skirt goes through coverage too, or undo has no snapshot
                // of the texels it is about to paint. No stencil: this writes
                // a flat 1.0, and double coverage is idempotent.
                static_cast<void>(
                    submit_batches(paint_coverage_pipe, skirt_ready, false));
                // Maximum, not average: one touched texel has to keep its
                // tile, and an 8-bit average of one texel in 16384 is zero.
                glUseProgram(reduce_pipe);
                glUniform1i(glGetUniformLocation(reduce_pipe, "source"), 0);
                glBindVertexArray(blur_vao);
                const auto reduce = [&](GLuint src_tex, int src_size,
                                        GLuint dst_fbo, int dst_size,
                                        int factor) {
                    glBindFramebuffer(GL_FRAMEBUFFER, dst_fbo);
                    glViewport(0, 0, dst_size, dst_size);
                    glBindTexture(GL_TEXTURE_2D, src_tex);
                    glUniform2i(
                        glGetUniformLocation(reduce_pipe, "source_size"),
                        src_size, src_size);
                    glUniform1i(glGetUniformLocation(reduce_pipe, "factor"),
                                factor);
                    glDrawArrays(GL_TRIANGLES, 0, 3);
                };
                // No halo is needed here: the tile mask is dilated by a whole
                // tile below, a 128-texel margin, which is far more
                // conservative than the one texel the CPU projection used to
                // add around every triangle.
                reduce(paint.coverage_tex, paint.resolution,
                       paint.reduce_fbo[0], mid, kCoverageFirstFactor);
                reduce(paint.reduce_tex[0], mid, paint.reduce_fbo[1], tiles,
                       kCoverageSecondFactor);
                // A few hundred bytes, so the pipeline flush this costs is the
                // price of knowing the tiles before the dab pass overwrites
                // them; there is no correct way to learn them a frame late.
                const auto tile_count = static_cast<std::uint32_t>(tiles);
                tile_mask.columns = tile_count;
                tile_mask.rows = tile_count;
                tile_mask.cells.assign(
                    static_cast<std::size_t>(tile_count) * tile_count, 0);
                glBindFramebuffer(GL_READ_FRAMEBUFFER, paint.reduce_fbo[1]);
                glReadBuffer(GL_COLOR_ATTACHMENT0);
                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                glReadPixels(0, 0, tiles, tiles, GL_RED, GL_UNSIGNED_BYTE,
                             tile_mask.cells.data());
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                tile_mask = dcc::dilate_tile_mask(tile_mask);
                coverage_ready = true;
            }
            // Without coverage targets the only conservative answer is the
            // whole atlas, which is what the CPU projection effectively
            // produced anyway.
            std::vector<dcc::ImageRegion> rects;
            if (coverage_ready)
                rects = dcc::tile_mask_regions(tile_mask,
                                               {resolution, resolution});
            else
                rects.push_back({0, 0, resolution, resolution});
            // The union of the touched tiles is the scissor rectangle for the
            // dab pass and the composite. Without it every dab shades the
            // object's whole UV footprint to write a patch the size of the
            // brush.
            std::uint32_t dirty_x0 = resolution, dirty_y0 = resolution,
                          dirty_x1 = 0, dirty_y1 = 0;
            for (const auto &rect : rects) {
                dirty_x0 = std::min(dirty_x0, rect.x);
                dirty_y0 = std::min(dirty_y0, rect.y);
                dirty_x1 = std::max(dirty_x1, rect.x + rect.width);
                dirty_y1 = std::max(dirty_y1, rect.y + rect.height);
            }
            const bool anything_painted =
                dirty_x1 > dirty_x0 && dirty_y1 > dirty_y0;
            paint_stroke_landed = paint_stroke_landed || anything_painted;
            if (anything_painted)
                paint_scissor_fraction =
                    coverage_ready
                        ? static_cast<float>(
                              static_cast<double>(dirty_x1 - dirty_x0) *
                              static_cast<double>(dirty_y1 - dirty_y0) /
                              (static_cast<double>(resolution) * resolution))
                        : 1.F;
            paint_frame_time.coverage_ms += paint_ms_since(coverage_start);
            paint_frame_time.dabs = pending_dabs.size();
            paint_frame_time.flushes = 1;

            // A layer has only the channels something has written; this
            // pass writes the brush's, or every one for the tools that rework
            // the layer from a copy of it.
            if (anything_painted && !on_mask) {
                std::uint32_t wanted = reworking ? kAllChannels : 0U;
                for (std::size_t c = 0; c < kChannelCount; ++c)
                    if (brush_values[c * 4 + 3] > 0.F)
                        wanted |= 1U << c;
                if (!ensure_layer_channels(target_layer, wanted,
                                           paint.resolution))
                    say("Paint: no GPU memory left for this layer's "
                        "channels");
            }

            // --- snapshot those tiles before the dab pass changes them
            // ----------
            if (anything_painted && paint_history.stroke_recording()) {
                if (show_paint_timing) {
                    const auto wait_start = PaintClock::now();
                    glFinish();
                    paint_frame_time.undo_wait_ms +=
                        paint_ms_since(wait_start);
                }
                const auto undo_start = PaintClock::now();
                // Only the channels this dab actually writes: a zero-alpha
                // channel is left untouched by the blend, so snapshotting it
                // would cost six times the memory for nothing.
                std::array<std::uint32_t, kChannelCount> channel_ids{};
                std::size_t channel_used = 0;
                const auto layer_base = static_cast<std::uint32_t>(
                    paint.layer()->id * kLayerSlots);
                if (on_mask)
                    channel_ids[channel_used++] =
                        layer_base + static_cast<std::uint32_t>(kMaskSlot);
                for (std::size_t c = 0; c < kChannelCount && !on_mask; ++c)
                    if (brush_values[c * 4 + 3] > 0.F)
                        channel_ids[channel_used++] =
                            layer_base + static_cast<std::uint32_t>(c);
                if (!paint_history.touch_channel_rects(
                        paint_tiles,
                        std::span<const std::uint32_t>(channel_ids.data(),
                                                       channel_used),
                        rects, {resolution, resolution}))
                    say("Stroke too large for the undo budget: this one "
                        "cannot be undone");
                paint_frame_time.undo_ms += paint_ms_since(undo_start);
                paint_frame_time.tiles = paint_history.stroke_tile_count();
            }

            // --- the dab pass
            // ---------------------------------------------------
            if (anything_painted) {
                // Erasing takes paint away; it never makes a layer hold a
                // channel it did not.
                for (std::size_t c = 0; c < kChannelCount && !on_mask &&
                                        paint_tool != PaintTool::erase;
                     ++c)
                    if (brush_values[c * 4 + 3] > 0.F)
                        paint.layers[paint.active_layer].authored[c] = true;
                const auto submit_start = PaintClock::now();
                paint_frame_time.batches = 0;
                // One pass per page of channels the stroke reaches (a mask
                // stroke is page 0's mask attachment): the subchannels live
                // in a second framebuffer, past the eight attachments a
                // draw can write.
                for (std::size_t page = 0; page < kPageCount; ++page) {
                    bool reached = on_mask && page == 0;
                    for (std::size_t i = 0; i < page_size(page) && !on_mask;
                         ++i)
                        reached =
                            reached ||
                            brush_values[(page_first(page) + i) * 4 + 3] > 0.F;
                    if (!reached)
                        continue;
                    const GLuint page_target = page_fbo(
                        target_layer.fbo, target_layer.fbo_extra, page);
                    glBindFramebuffer(GL_FRAMEBUFFER, page_target);
                    const auto mask_attachment = static_cast<GLenum>(
                        GL_COLOR_ATTACHMENT0 + kMaskAttachment);
                    if (on_mask)
                        glDrawBuffers(1, &mask_attachment);
                    else
                        layer_draw_buffers(target_layer, page);
                    // Layer FBOs carry colour only; the shared stencil is hung
                    // on whichever one this flush paints into and taken off
                    // again, so every other pass sees the framebuffer it has
                    // always seen.
                    bool stencil_bound = false;
                    if (stencil_ready) {
                        glFramebufferRenderbuffer(
                            GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT,
                            GL_RENDERBUFFER, paint.stencil_rb);
                        stencil_bound =
                            glCheckFramebufferStatus(GL_FRAMEBUFFER) ==
                            GL_FRAMEBUFFER_COMPLETE;
                        if (!stencil_bound)
                            glFramebufferRenderbuffer(
                                GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT,
                                GL_RENDERBUFFER, 0);
                    }
                    glViewport(0, 0, paint.resolution, paint.resolution);
                    glEnable(GL_SCISSOR_TEST);
                    glScissor(static_cast<GLint>(dirty_x0),
                              static_cast<GLint>(dirty_y0),
                              static_cast<GLsizei>(dirty_x1 - dirty_x0),
                              static_cast<GLsizei>(dirty_y1 - dirty_y0));
                    glDisable(GL_DEPTH_TEST);
                    glDepthMask(GL_FALSE);
                    if (reworking && ensure_paint_scratch(paint)) {
                        // The copy the tools read: the layer as it stood
                        // before this pass, so a texel never reads its own
                        // new value. Whole, not scissored: smudge and clone
                        // read anywhere.
                        glDisable(GL_SCISSOR_TEST);
                        glBindFramebuffer(GL_READ_FRAMEBUFFER, page_target);
                        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,
                                          page_fbo(paint.scratch_fbo,
                                                   paint.scratch_fbo_extra,
                                                   page));
                        for (std::size_t i = 0; i < page_size(page); ++i) {
                            const auto slot =
                                static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + i);
                            glReadBuffer(slot);
                            glDrawBuffers(1, &slot);
                            glBlitFramebuffer(
                                0, 0, paint.resolution, paint.resolution, 0, 0,
                                paint.resolution, paint.resolution,
                                GL_COLOR_BUFFER_BIT, GL_NEAREST);
                        }
                        glBindFramebuffer(GL_FRAMEBUFFER, page_target);
                        layer_draw_buffers(target_layer, page);
                        glEnable(GL_SCISSOR_TEST);
                        for (std::size_t i = 0; i < kPageChannels; ++i) {
                            glActiveTexture(
                                texture_unit(static_cast<GLint>(i + 1)));
                            glBindTexture(
                                GL_TEXTURE_2D,
                                paint.scratch_tex[page_first(page) +
                                                  std::min(i, page_size(page) -
                                                                  1)]);
                        }
                        glActiveTexture(texture_unit(8));
                        glBindTexture(GL_TEXTURE_2D,
                                      paint_uv_tex != 0
                                          ? paint_uv_tex
                                          : paint.scratch_tex[0]);
                        glDisable(GL_BLEND);
                    } else if (on_mask && paint_tool == PaintTool::erase) {
                        // Erase on a mask takes the touch-ups away: the
                        // mask's paint fades toward transparent under the
                        // brush, and what the stack's generators make shows
                        // again.
                        glEnable(GL_BLEND);
                        glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);
                    } else {
                        glEnable(GL_BLEND);
                        // Premultiplied over, so painting onto a transparent
                        // layer keeps its colour instead of fading toward
                        // black.
                        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
                    }
                    set_brush(paint_dab_pipe);
                    std::array<float, kPageChannels * 4> page_values{};
                    std::copy_n(brush_values.begin() +
                                    static_cast<std::ptrdiff_t>(
                                        on_mask ? 0 : page_first(page) * 4),
                                page_size(page) * 4, page_values.begin());
                    glUniform4fv(
                        glGetUniformLocation(paint_dab_pipe, "brush_values"),
                        static_cast<GLsizei>(kPageChannels),
                        page_values.data());
                    const bool profile_available =
                        paint_image_enabled &&
                        (paint_profile_stencil ? (sculpt_stencil.visible &&
                                                  !paint_stencil_image.empty())
                                               : !paint_alpha_image.empty());
                    glUniform1i(
                        glGetUniformLocation(paint_dab_pipe, "profile_usage"),
                        !on_mask && !reworking && page_first(page) == 0 &&
                                profile_available
                            ? static_cast<GLint>(paint_image_usage)
                            : 0);
                    glActiveTexture(GL_TEXTURE0);
                    glBindTexture(GL_TEXTURE_2D, paint_depth_tex);
                    paint_frame_time.batches += submit_batches(
                        paint_dab_pipe, stencil_bound, stencil_bound);
                    glDisable(GL_SCISSOR_TEST);
                    if (stencil_bound)
                        glFramebufferRenderbuffer(GL_FRAMEBUFFER,
                                                  GL_DEPTH_STENCIL_ATTACHMENT,
                                                  GL_RENDERBUFFER, 0);
                }
                if (show_paint_timing)
                    glFinish();
                paint_frame_time.submit_ms += paint_ms_since(submit_start);
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                glDisable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                glDepthMask(GL_TRUE);
                glEnable(GL_DEPTH_TEST);
                // Only the strip the dabs landed in needs recompositing; the
                // rest of the composite is still what the last full pass left
                // there. If something else already dirtied the composite this
                // frame, that claim no longer holds and the full pass runs.
                paint_composite_partial = !paint.composite_dirty;
                paint_composite_rect = {dirty_x0, dirty_y0,
                                        dirty_x1 - dirty_x0,
                                        dirty_y1 - dirty_y0};
                paint.composite_dirty = true;
                // A stroke on a mask repaints its paint effect; the stack
                // above it is flattened again, and the whole composite with
                // it.
                if (on_mask) {
                    refresh_layer_mask(target_layer);
                    paint_composite_partial = false;
                }
                // Texels just changed in a layer. This is the only place
                // painting mutates one, so it is the only place the flag has
                // to be set.
                paint_unsaved = true;
            }
        }
        paint_dab_serial += pending_dabs.size();
        pending_dabs.clear();
    }
    // Every dab of the drag has now been drawn, so the "after" side of the
    // record is what the release left behind.
    if (stroke_end_pending && pending_dabs.empty()) {
        stroke_end_pending = false;
        if (paint_history.stroke_open()) {
            if (show_paint_timing) {
                const auto wait_start = PaintClock::now();
                glFinish();
                paint_frame_time.undo_wait_ms += paint_ms_since(wait_start);
            }
            const auto undo_start = PaintClock::now();
            // A stroke that touched nothing simply records nothing.
            if (paint.active())
                static_cast<void>(paint_history.commit_stroke(paint_tiles));
            else
                paint_history.clear(paint_tiles);
            paint_frame_time.undo_ms += paint_ms_since(undo_start);
            paint_frame_time.undo_commit_ms += paint_ms_since(undo_start);
        }
        paint_stroke_finished = true;
    }
    // Committed strokes' captures arrive frames later; their bytes go into
    // the records as each read lands, without waiting on any.
    if (paint_history.collecting())
        static_cast<void>(paint_history.collect_ready(paint_tiles));
    // A stroke drops the redo branch, and eviction the oldest records, either
    // of which can leave a deleted layer with no way back.
    if (!paint.removed.empty() && !paint_history.stroke_open())
        collect_removed_layers();
    // Anchors follow the layers they read. Every change to a layer is a
    // history record, so the history moving is the whole trigger; mid-stroke
    // they wait for the stroke to land.
    if (paint.active() && !paint_history.stroke_open() && !stroke_active) {
        const auto *last = paint_history.last_undo();
        const std::array<std::uint64_t, 3> mark{
            paint_history.undo_count(), paint_history.redo_count(),
            last != nullptr ? last->sequence : 0};
        if (mark != paint.anchor_mark) {
            paint.anchor_mark = mark;
            refresh_anchored_masks();
        }
    }
    // A fill whose parameters moved this frame -- a held key nudging its
    // sharpness -- renders once, however many presses arrived.
    if (paint.active() && !stroke_active)
        for (auto &layer : paint.layers)
            if (layer.fill_dirty && !render_fill_layer(layer))
                layer.fill_dirty = false; // render_fill_layer said why
    // A sculpt or an edit moved the mesh under a bake: fills and mask
    // generators read the old one, so they run again, between strokes.
    if (paint.active() && !stroke_active && xf == Xf::none &&
        paint.bake_object == paint.object && !paint_bake_current())
        rerun_smart_layers();
    // The mesh shader samples the composite, so it is rebuilt whenever a layer
    // texture, its visibility, or the stack itself changed.
    if (paint.active() && paint.composite_dirty) {
        const auto composite_start = PaintClock::now();
        composite_paint_layers(paint_composite_partial ? paint_composite_rect
                                                       : dcc::ImageRegion{});
        if (show_paint_timing)
            glFinish();
        paint_frame_time.composite_ms += paint_ms_since(composite_start);
    }
    paint_composite_partial = false;
    paint_frame_time.total_ms = paint_ms_since(paint_block_start);
    if (stroke_active || paint_history.stroke_open() ||
        paint_stroke_finished || paint_frame_time.flushes != 0)
        paint_stroke_time.add(paint_frame_time);
    if (paint_stroke_finished)
        print_stroke_timing();

    glViewport(0, 0, fb_w, fb_h);
    glEnable(GL_DEPTH_TEST);
    // Alpha 0: the mesh pass writes 1 where the selection is (frame_alpha).
    glClearColor(kCanvas.r, kCanvas.g, kCanvas.b, 0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    scene_marks.mark(1);
    // The traced image goes down first. The meshes then write depth only, so
    // outlines, gizmos and overlays still sort against the real geometry.
    formwright_crash::step("live trace");
    sync_live_trace(fb_w, fb_h);
    const bool traced_view = shade == Shade::path && live_trace_shown;
    formwright_crash::step("live trace: draw image");
    if (traced_view)
        draw_live_trace(fb_w, fb_h);
    // Rendered shading with the World shown: a world graph's sky, per pixel.
    else if (render_shade == static_cast<std::uint8_t>(Shade::render) &&
             world_background && resolved_world() == WorldSource::graph)
        draw_world_sky(fb_w, fb_h, eye, render_target, render_ortho);
    formwright_crash::step("scene draw");
    set_camera(pipeline);
    // Rendered shading is lit by the World; Material keeps the studio sky.
    const bool world_lit = shade == Shade::render;
    if (world_lit)
        sync_world_environment();
    const Environment &lit_env = world_lit ? world_env : environment;
    const dcc::Vec3 lit_ambient = world_lit ? world_ambient() : render_ambient;
    glUniform3f(glGetUniformLocation(pipeline, "ambient"), lit_ambient.x,
                lit_ambient.y, lit_ambient.z);
    glUniform1f(glGetUniformLocation(pipeline, "exposure"), render_exposure);
    glUniform1f(glGetUniformLocation(pipeline, "env_exposure"),
                render_env_exposure);
    glUniform1i(glGetUniformLocation(pipeline, "light_count"), light_count);
    glUniform3fv(glGetUniformLocation(pipeline, "light_color"), light_count,
                 light_color.data());
    glUniform3fv(glGetUniformLocation(pipeline, "light_position"), light_count,
                 light_position.data());
    glUniform3fv(glGetUniformLocation(pipeline, "light_direction"),
                 light_count, light_direction.data());
    glUniform4fv(glGetUniformLocation(pipeline, "light_params"), light_count,
                 light_params.data());
    const auto shade_mode_loc = glGetUniformLocation(pipeline, "shade_mode");
    glUniform1i(shade_mode_loc, static_cast<int>(render_shade));
    // The view's Alt+F flattens everything; otherwise each object's own
    // Shade Flat decides, per draw below.
    const auto flat_loc = glGetUniformLocation(pipeline, "flat_shading");
    glUniform1i(flat_loc, flat_shading ? 1 : 0);
    // Image-based lighting: nine coefficients for the diffuse probe, one
    // prefiltered chain and one split-sum table for the specular lobe.
    glUniform3fv(glGetUniformLocation(pipeline, "sh_probe"), 9,
                 world_lit ? world_probe.data() : probe_coefficients.data());
    glUniform1i(glGetUniformLocation(pipeline, "env_mip_count"),
                lit_env.mip_count);
    glUniform1i(glGetUniformLocation(pipeline, "brdf_lut"), kUnitBrdfLut);
    glUniform1i(glGetUniformLocation(pipeline, "env_map"), kUnitEnvironment);
    glUniform1i(glGetUniformLocation(pipeline, "shadow_map"), kUnitShadow);
    glUniform1i(glGetUniformLocation(pipeline, "shadow_light"), shadow_light);
    glUniformMatrix4fv(glGetUniformLocation(pipeline, "shadow_matrix"), 1,
                       GL_FALSE, shadow_fit.view_projection.data());
    glUniform1f(glGetUniformLocation(pipeline, "shadow_texel"),
                1.F / static_cast<float>(kShadowResolution));
    glUniform1f(glGetUniformLocation(pipeline, "shadow_bias"), 0.0018F);
    for (std::size_t c = 0; c < kChannelCount; ++c)
        glUniform1i(glGetUniformLocation(pipeline, kChannelUniforms[c]),
                    channel_texture_unit(c));
    const auto freeze_shade_loc =
        glGetUniformLocation(pipeline, "freeze_shade");
    glUniform1i(freeze_shade_loc, 0);
    glUniform1i(glGetUniformLocation(pipeline, "freeze_map"),
                kUnitPaintFreeze);
    glActiveTexture(texture_unit(kUnitPaintFreeze));
    glBindTexture(GL_TEXTURE_2D,
                  freeze_shown ? paint.freeze_tex : environment.brdf_lut);
    glActiveTexture(texture_unit(kUnitBrdfLut));
    glBindTexture(GL_TEXTURE_2D, environment.brdf_lut);
    glActiveTexture(texture_unit(kUnitEnvironment));
    glBindTexture(GL_TEXTURE_2D, lit_env.map);
    glActiveTexture(texture_unit(kUnitShadow));
    // Before the first shadow pass there is no map. The sampler is never read
    // in that state, but leaving a unit bound to texture 0 is a driver trap,
    // so it gets a real texture to point at.
    glBindTexture(GL_TEXTURE_2D,
                  shadow_tex != 0 ? shadow_tex : environment.brdf_lut);
    glBindVertexArray(vao);
    if (render_shade == static_cast<std::uint8_t>(Shade::wireframe))
        glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    // Back faces only in Solid, where the clay is opaque and the cost is all
    // triangles; Wireframe means to show them, and Material and Rendered may
    // carry open, single-sided surfaces.
    const bool cull = cull_back_faces &&
                      render_shade == static_cast<std::uint8_t>(Shade::solid);
    if (cull)
        glEnable(GL_CULL_FACE);
    // Meshes carrying voxel paint show it, blended by each vertex's weight.
    sync_vertex_paint_gpu();
    glBindVertexArray(vao);
    glUniform1i(glGetUniformLocation(pipeline, "vertex_material"),
                scene_vertex_paint ? 2 : 0);
    bind_detail_maps();
    glUniform1i(glGetUniformLocation(pipeline, "detail_maps"),
                kUnitDetailMaps);
    sync_scene_relief_gpu();
    bind_relief(relief_scene_gpu);
    glUniform1i(glGetUniformLocation(pipeline, "relief_table"),
                kUnitReliefTable);
    glUniform1i(glGetUniformLocation(pipeline, "relief_tiles"),
                kUnitReliefTiles);
    const auto detail_space_loc =
        glGetUniformLocation(pipeline, "detail_space");
    const auto detail_to_world_loc =
        glGetUniformLocation(pipeline, "detail_to_world");
    {
        static const Mat4 identity{};
        glUniformMatrix4fv(detail_space_loc, 1, GL_FALSE, identity.m.data());
    }
    const auto flash_loc = glGetUniformLocation(pipeline, "flash");
    const auto mask_shade_loc = glGetUniformLocation(pipeline, "mask_shade");
    const auto face_sets_loc = glGetUniformLocation(pipeline, "face_sets");
    const auto hand_marks_loc = glGetUniformLocation(pipeline, "hand_marks");
    const auto model_loc = glGetUniformLocation(pipeline, "model");
    const auto normal_loc = glGetUniformLocation(pipeline, "normal_matrix");
    const auto albedo_loc = glGetUniformLocation(pipeline, "albedo");
    const auto use_maps_loc = glGetUniformLocation(pipeline, "use_maps");
    const auto has_normal_loc =
        glGetUniformLocation(pipeline, "has_normal_map");
    const auto has_height_loc =
        glGetUniformLocation(pipeline, "has_height_map");
    const auto selected_loc = glGetUniformLocation(pipeline, "selected");
    const auto object_alpha_loc =
        glGetUniformLocation(pipeline, "object_alpha");
    glUniform1i(glGetUniformLocation(pipeline, "checker"),
                show_texel_checker ? 1 : 0);
    // One square per 128 texels, measured against the resolution this object
    // would actually be painted at, so the squares mean the same thing at 1K
    // and 4K. Finer than this and a face carries more squares than it has
    // pixels on screen, which is unreadable however well it is filtered.
    const int checker_resolution =
        paint.active() ? paint.resolution
                       : kPaintResolutions[static_cast<std::size_t>(
                             paint_resolution_choice)];
    glUniform1f(glGetUniformLocation(pipeline, "checker_squares"),
                static_cast<float>(checker_resolution) / 128.F);
    // Wireframe and Solid deliberately ignore the maps: the clay rig reads the
    // draw's own base colour, exactly as it did before channels existed.
    const bool use_maps =
        render_shade == static_cast<std::uint8_t>(Shade::material) || rendered;
    glUniform1i(use_maps_loc, use_maps ? 1 : 0);
    // Draws without a scene material (the sculpt mesh) keep the defaults:
    // whatever the emissive slot holds, at strength 1, and F0 0.04.
    const BsdfUniforms bsdf_uniforms(pipeline);
    bsdf_uniforms.set(dcc::BsdfInputs{}, true);
    int bound_owner = -2; // forces the first draw to upload a matrix
    ChannelSet bound_channels{};
    const GLint has_sub_maps_loc =
        glGetUniformLocation(pipeline, "has_sub_maps");
    const auto paint_sub_painted = paint_subchannels_painted();
    std::vector<std::size_t> draw_order(render_draws.size());
    std::iota(draw_order.begin(), draw_order.end(), std::size_t{0});
    // An object counts as selected when it is, or when a collection holding
    // it is: selecting a collection outlines and highlights everything in it.
    // A selected parent object does not select its children, as in Blender.
    std::vector<char> selected_now(scene.objects.size(), 0);
    if (!selected_objects.empty())
        for (std::size_t i = 0; i < scene.objects.size(); ++i) {
            if (selected_objects.contains(static_cast<int>(i))) {
                selected_now[i] = 1;
                continue;
            }
            for (int walk = scene.objects[i].parent; walk >= 0;
                 walk = scene.objects[static_cast<std::size_t>(walk)].parent)
                if (scene.objects[static_cast<std::size_t>(walk)].kind ==
                        dcc::PreviewNodeKind::collection &&
                    selected_objects.contains(walk)) {
                    selected_now[i] = 1;
                    break;
                }
        }
    const auto object_selected = [&](int object) {
        return object >= 0 &&
               static_cast<std::size_t>(object) < selected_now.size() &&
               selected_now[static_cast<std::size_t>(object)] != 0;
    };
    // Sculpting, the sculpted mesh is the selection: every scene object is a
    // ghost it shows through, as the selection does in Object mode. Without
    // this it was drawn after the other objects' depth and hidden by them.
    const bool sculpt_focus = sculpt_on && !sculpt_isolate;
    // UV Edit likewise: the mesh being unwrapped shows whole through any
    // object in front of it -- a high-poly around its low-poly hid patches
    // of it -- with the outliner open or not.
    // Retopo too: the high-poly being traced is the selection, and other
    // objects -- an older low-poly inside it -- must not poke through.
    const bool uv_focus = ((edit_mode && !sculpt_on && !paint.painting()) ||
                           retopo.on || paint.painting()) &&
                          !selected_objects.empty();
    const bool blend_solid =
        render_shade == static_cast<std::uint8_t>(Shade::solid) &&
        ((outliner_open && (!selected_objects.empty() || sculpt_focus)) ||
         uv_focus);
    // The ghosts blend their colour but leave the frame's alpha, which is
    // the selection mask, as it is.
    if (blend_solid)
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO,
                            GL_ONE);
    // Under the traced image the meshes write depth and the mask only.
    if (traced_view)
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE,
                    frame_alpha ? GL_TRUE : GL_FALSE);
    // Set while a collection instance's copy of a draw is what is drawn.
    const Mat4 *instance_model = nullptr;
    const auto draw_one = [&](std::size_t di) {
        const auto &draw = render_draws[di];
        bool hidden = false;
        bool deleted = false;
        bool holdout = false, unseen = false;
        const int owner = draw_owner[di];
        if (owner < 0 || (sculpt_on && owner == sculpt_object))
            return; // see owner_hidden: an unowned draw is not drawn
        if ((sculpt_on && sculpt_isolate) || paint_source_aside(owner))
            return;
        bool under_cursor = false;
        for (int walk = owner; walk >= 0;
             walk = scene.objects[static_cast<std::size_t>(walk)].parent) {
            if (walk == cursor)
                under_cursor = true;
            const auto node = static_cast<std::size_t>(walk);
            if (scene.objects[node].exclude ||
                (use_render_visibility ? scene.objects[node].hide_render
                                       : scene.objects[node].hide_viewport))
                hidden = true;
            holdout = holdout || scene.objects[node].holdout;
            unseen = unseen || scene.objects[node].indirect_only;
            // A journalled DeleteObject is not a visibility toggle: flashing
            // must not bring it back.
            if (render_deleted[node] != 0)
                deleted = true;
        }
        const bool flash_on =
            formwright_sdl::ticks() < flash_until && under_cursor;
        // With links a row has more routes than the one walked above.
        if (hidden && !scene.objects[static_cast<std::size_t>(owner)]
                           .collections.empty())
            hidden = dcc::preview_object_hidden(
                scene.objects, owner, use_render_visibility, render_deleted);
        if (instance_model == nullptr && (deleted || (hidden && !flash_on)))
            return;
        // Rendered shading is the raster view of a render: Indirect Only is
        // unseen (the shadow pass draws it on its own), and a holdout writes
        // black and no coverage whatever the material says.
        if (rendered && unseen)
            return;
        struct HoldoutBlend {
            bool on;
            bool was_blending;
            explicit HoldoutBlend(bool cut)
                : on(cut), was_blending(cut && glIsEnabled(GL_BLEND) != 0) {
                if (on) {
                    glEnable(GL_BLEND);
                    glBlendFuncSeparate(GL_ZERO, GL_ZERO, GL_ZERO, GL_ZERO);
                }
            }
            ~HoldoutBlend() {
                if (!on)
                    return;
                glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                                    GL_ZERO, GL_ONE);
                if (!was_blending)
                    glDisable(GL_BLEND);
            }
        } holdout_blend(rendered && holdout);
        // The paint session substitutes its own targets in the same slots,
        // which is the whole point: the stroke lights correctly with no sync
        // step.
        const bool painted =
            paint.active() && owner == paint.object &&
            dcc::paint_target_available(paint.object, scene.objects.size(),
                                        render_deleted);
        const auto &channels = painted ? paint.tex : render_channels[di];
        glUniform1i(freeze_shade_loc, painted && freeze_shown ? 1 : 0);
        if (channels != bound_channels) {
            bound_channels = channels;
            for (std::size_t c = 0; c < kChannelCount; ++c) {
                glActiveTexture(texture_unit(channel_texture_unit(c)));
                glBindTexture(GL_TEXTURE_2D, channels[c]);
            }
        }
        // Rasterized shading cannot march a volume: a material with only a
        // volume shows as a hashed translucent shell of its colour, more
        // solid as it is denser (about a unit's depth of it), and glowing
        // with its emission. The path tracers render the volume itself.
        dcc::BsdfInputs shown = draw.bsdf;
        dcc::Vec3 albedo = draw.base_color;
        if (!draw.volume.surface) {
            const auto &v = draw.volume;
            shown = {};
            shown.alpha_mode = dcc::AlphaMode::blend;
            shown.alpha = std::clamp(1.F - std::exp(-v.density), 0.F, 1.F);
            shown.emission_color = v.emission_color;
            shown.emission_strength = v.emission_strength;
            const auto coded = [](float c) {
                return std::pow(std::clamp(c, 0.F, 1.F), 1.F / 2.2F);
            };
            albedo = {coded(v.color.x), coded(v.color.y), coded(v.color.z)};
        }
        glUniform3f(albedo_loc, albedo.x, albedo.y, albedo.z);
        // A live session always has normal and height targets. A saved session
        // leaves those maps on the draw, and they have to keep working after
        // the session is gone. An unbound slot is the flat constant, so skip
        // it.
        const bool has_normal =
            use_maps && (painted || draw.textures[kChNormal] >= 0);
        const bool has_height =
            use_maps && (painted || draw.textures[kChHeight] >= 0);
        glUniform1i(has_normal_loc, has_normal ? 1 : 0);
        glUniform1i(has_height_loc, has_height ? 1 : 0);
        bsdf_uniforms.set(shown,
                          (painted || draw.textures[kChEmissive] >= 0) &&
                              draw.volume.surface);
        // A subchannel map stands in only where some layer paints it: until
        // then the material's own strength and radius hold, unclamped.
        glUniform3i(has_sub_maps_loc, painted && paint_sub_painted[0] ? 1 : 0,
                    painted && paint_sub_painted[1] ? 1 : 0,
                    painted && paint_sub_painted[2] ? 1 : 0);
        const int sel = instance_model == nullptr && outliner_open &&
                                !sculpt_focus && object_selected(owner)
                            ? 1
                            : 0;
        glUniform1i(selected_loc, sel);
        // A ghost's alpha is its blend; every other draw's is the mask.
        // The selection drawn whole over the ghosts: what the outliner
        // selects, or the mesh UV Edit is working on.
        const bool shown_whole = instance_model == nullptr && !sculpt_focus &&
                                 (outliner_open || uv_focus) &&
                                 object_selected(owner);
        glUniform1f(object_alpha_loc, blend_solid ? (shown_whole ? 1.F : 0.34F)
                                      : !sculpt_focus && object_selected(owner)
                                          ? 1.F
                                          : 0.F);
        glUniform1f(flash_loc, flash_on ? flash_amount() : 0.F);
        glUniform1i(
            flat_loc,
            flat_shading ||
                    scene.objects[static_cast<std::size_t>(owner)].flat_shading
                ? 1
                : 0);
        if (instance_model != nullptr || owner != bound_owner) {
            bound_owner = instance_model != nullptr ? -2 : owner;
            static const Mat4 identity{};
            static const std::array<float, 9> identity_normal{1, 0, 0, 0, 1,
                                                              0, 0, 0, 1};
            const bool transformed =
                instance_model != nullptr ||
                (owner >= 0 && owner < static_cast<int>(render_models.size()));
            const auto &model =
                instance_model != nullptr ? *instance_model
                : transformed ? render_models[static_cast<std::size_t>(owner)]
                              : identity;
            glUniformMatrix4fv(model_loc, 1, GL_FALSE, model.m.data());
            glFrontFace(mirrors_winding(model) ? GL_CW : GL_CCW);
            const auto normals =
                transformed ? normal_matrix_of(model) : identity_normal;
            glUniformMatrix3fv(normal_loc, 1, GL_FALSE, normals.data());
            glUniformMatrix3fv(detail_to_world_loc, 1, GL_FALSE,
                               normals.data());
        }
        glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(draw.index_count),
                       GL_UNSIGNED_INT,
                       reinterpret_cast<const void *>(
                           static_cast<std::uintptr_t>(draw.first_index) *
                           sizeof(std::uint32_t)));
        if (sel != 0 && edit_mode && !sculpt_on && !paint.painting() &&
            render_shade != static_cast<std::uint8_t>(Shade::wireframe)) {
            glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
            glLineWidth(2.5F);
            glUniform1i(shade_mode_loc, 0);
            glUniform1i(selected_loc, 1);
            glDrawElements(GL_TRIANGLES,
                           static_cast<GLsizei>(draw.index_count),
                           GL_UNSIGNED_INT,
                           reinterpret_cast<const void *>(
                               static_cast<std::uintptr_t>(draw.first_index) *
                               sizeof(std::uint32_t)));
            glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
            glUniform1i(shade_mode_loc, static_cast<int>(render_shade));
            glUniform1i(selected_loc, sel);
        }
    };
    const auto draw_instances = [&] {
        for (const auto &instance : object_instances) {
            Mat4 model;
            model.m = instance.model;
            instance_model = &model;
            const auto &source =
                scene.objects[static_cast<std::size_t>(instance.mesh)];
            for (std::uint32_t d = 0; d < source.draw_count; ++d)
                if (const auto di = std::size_t{source.first_draw} + d;
                    di < render_draws.size() && di < draw_owner.size())
                    draw_one(di);
        }
        instance_model = nullptr;
    };
    if (blend_solid) {
        // Unselected objects are ghosts over which the selection shows whole.
        // Blended without depth, a ghost's own faces overlapped in whatever
        // order the GPU took them, and flickered as the view moved. So: the
        // ghosts' depth alone first, then only their nearest surface blended,
        // then the depth cleared so the selection draws over them as before.
        const auto ghosts = [&] {
            for (const auto di : draw_order)
                if (sculpt_focus || !object_selected(draw_owner[di]))
                    draw_one(di);
            // A copy is never the selection.
            draw_instances();
        };
        glDisable(GL_BLEND);
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        glDepthMask(GL_TRUE);
        ghosts();
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glEnable(GL_BLEND);
        glDepthMask(GL_FALSE);
        glDepthFunc(GL_LEQUAL);
        ghosts();
        glDepthFunc(GL_LESS);
        glDisable(GL_BLEND);
        glDepthMask(GL_TRUE);
        glClear(GL_DEPTH_BUFFER_BIT);
        if (!sculpt_focus)
            for (const auto di : draw_order)
                if (object_selected(draw_owner[di]))
                    draw_one(di);
        // Put the ghosts' depth back, colour untouched, so the grid and what
        // follows are hidden behind them rather than drawn over them. Not
        // while sculpting: the sculpt mesh, drawn later, shows through them.
        // Nor in UV Edit, whose seams and edges are drawn on the mesh
        // afterwards and must not be hidden behind the ghosts either.
        if (!sculpt_focus && !uv_focus) {
            glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
            ghosts();
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        }
    } else {
        for (const auto di : draw_order)
            draw_one(di);
        draw_instances();
    }
    if (blend_solid) {
        glDisable(GL_BLEND);
        glDepthMask(GL_TRUE);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }
    glUniform1i(flat_loc, flat_shading ? 1 : 0);
    if (traced_view)
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    // The outline's full-screen passes have no winding to speak of.
    glDisable(GL_CULL_FACE);
    glFrontFace(GL_CCW);
    scene_marks.mark(2);
    // Selection outline. Drawn after the meshes so it sits on the scene, and
    // before the grid, overlays and gizmos so those stay on top of it.
    // A selected light or camera has no mesh to outline; without this the
    // passes ran over the whole frame to draw nothing.
    const bool selection_has_mesh =
        std::any_of(draw_order.begin(), draw_order.end(), [&](auto di) {
            const int owner = draw_owner[di];
            return owner >= 0 && object_selected(owner) &&
                   !owner_hidden(owner);
        });
    const bool outline_wanted =
        !selected_objects.empty() && selection_has_mesh &&
        render_shade != static_cast<std::uint8_t>(Shade::wireframe) &&
        !sculpt_on && !edit_mode && !retopo.on && !paint.painting();
    if (outline_wanted) {
        // Full resolution. Half was tried and reverted: it stair-steps visibly
        // on a diagonal, and measured on the discrete GPU this whole feature
        // is inside the noise -- 154 fps with the outline against 144 without
        // it, on a 25.6k-triangle mesh. The earlier figures that suggested
        // otherwise were taken on the integrated GPU, which is what WSLg's
        // Mesa D3D12 driver selects by default and is not what this runs on.
        const int mask_w = fb_w;
        const int mask_h = fb_h;
        if (outline_fbo == 0 || outline_w != mask_w || outline_h != mask_h) {
            make_mask_target(outline_fbo, outline_tex, outline_depth, mask_w,
                             mask_h);
            make_color_target(outline_tmp_fbo, outline_tmp_tex, mask_w,
                              mask_h);
            outline_w = mask_w;
            outline_h = mask_h;
            outline_mask_key = 0;
        }
        // Only where the selection is on screen. Each pass reads up to
        // kMax = 8 pixels from where it writes, so the passes are clipped to
        // nested boxes -- the mask widest, the last pass tightest -- and none
        // reads what an earlier one did not write this frame. Running all
        // three over the whole 4K frame was most of the scene's GPU time.
        int box[4]{0, 0, fb_w, fb_h}; // x0, y0, x1, y1, pixels, y up
        bool clipped = false;
        int dw{}, dh{};
        drawable_size(dw, dh);
        const float to_fb =
            static_cast<float>(fb_w) / static_cast<float>(std::max(dw, 1));
        // An object's bounds on screen, in framebuffer pixels: false when
        // it has none, or when a corner is behind the camera and the box
        // could be anything.
        const auto screen_box = [&](int o, float(&r)[4]) {
            const auto at = static_cast<std::size_t>(o);
            if (at >= object_frames.size() || !object_frames[at].has_bounds)
                return false;
            const auto &f = object_frames[at];
            static const Mat4 identity{};
            const auto &model =
                at < render_models.size() ? render_models[at] : identity;
            r[0] = r[1] = 1e30F;
            r[2] = r[3] = -1e30F;
            for (int c = 0; c < 8; ++c) {
                const dcc::Vec3 corner{(c & 1) != 0 ? f.hi.x : f.lo.x,
                                       (c & 2) != 0 ? f.hi.y : f.lo.y,
                                       (c & 4) != 0 ? f.hi.z : f.lo.z};
                float sx{}, sy{};
                if (!project_to_screen(mat4_point(model, corner), sx, sy))
                    return false;
                const float y = static_cast<float>(fb_h) - sy * to_fb;
                r[0] = std::min(r[0], sx * to_fb);
                r[2] = std::max(r[2], sx * to_fb);
                r[1] = std::min(r[1], y);
                r[3] = std::max(r[3], y);
            }
            return true;
        };
        {
            float lo_x = 1e30F, lo_y = 1e30F, hi_x = -1e30F, hi_y = -1e30F;
            bool whole = false;
            for (int o = 0; o < object_count() && !whole; ++o) {
                const auto at = static_cast<std::size_t>(o);
                if (!object_selected(o) || owner_hidden(o) ||
                    at >= object_frames.size() ||
                    !object_frames[at].has_bounds)
                    continue;
                float r[4];
                if (!screen_box(o, r)) {
                    whole = true;
                    break;
                }
                lo_x = std::min(lo_x, r[0]);
                lo_y = std::min(lo_y, r[1]);
                hi_x = std::max(hi_x, r[2]);
                hi_y = std::max(hi_y, r[3]);
            }
            if (!whole && hi_x >= lo_x) {
                box[0] = static_cast<int>(std::floor(lo_x));
                box[1] = static_cast<int>(std::floor(lo_y));
                box[2] = static_cast<int>(std::ceil(hi_x));
                box[3] = static_cast<int>(std::ceil(hi_y));
                clipped = true;
            }
        }
        // The mask needs only the selection and what stands in front of it:
        // an unselected object whose box misses the selection's cannot hide
        // any of it. Redrawing every mesh was a third of a heavy scene's
        // frame.
        constexpr int kReach = 10; // past the shader's kMax of 8
        std::vector<std::int8_t> occluder(
            static_cast<std::size_t>(std::max(object_count(), 0)), -1);
        const auto may_occlude = [&](int o) {
            if (!clipped)
                return true;
            auto &known = occluder[static_cast<std::size_t>(o)];
            if (known < 0) {
                float r[4];
                constexpr int m = 3 * kReach; // the mask's margin
                known = !screen_box(o, r) ||
                                (r[2] >= static_cast<float>(box[0] - m) &&
                                 r[0] <= static_cast<float>(box[2] + m) &&
                                 r[3] >= static_cast<float>(box[1] - m) &&
                                 r[1] <= static_cast<float>(box[3] + m))
                            ? 1
                            : 0;
            }
            return known != 0;
        };
        const auto clip_to = [&](int margin) {
            if (!clipped)
                return;
            const int x0 = std::clamp(box[0] - margin, 0, fb_w);
            const int y0 = std::clamp(box[1] - margin, 0, fb_h);
            const int x1 = std::clamp(box[2] + margin, 0, fb_w);
            const int y1 = std::clamp(box[3] + margin, 0, fb_h);
            glEnable(GL_SCISSOR_TEST);
            glScissor(x0, y0, std::max(x1 - x0, 0), std::max(y1 - y0, 0));
        };
        // The mask and its first dilation are kept from frame to frame and
        // redrawn only when what they show changes: a still frame of a
        // four-million-triangle selection spent 10 ms redrawing the same mask.
        // Edits that move vertices without a revision bump skip the cache.
        std::uint64_t mask_key = 0xCBF29CE484222325ULL;
        const auto key_bytes = [&](const void *data, std::size_t size) {
            const auto *b = static_cast<const unsigned char *>(data);
            for (std::size_t k = 0; k < size; ++k)
                mask_key = (mask_key ^ b[k]) * 0x100000001B3ULL;
        };
        const auto key_value = [&](const auto &v) { key_bytes(&v, sizeof v); };
        key_value(eye);
        key_value(render_target);
        key_value(render_ortho);
        key_value(view_half);
        key_value(camera_ortho_half);
        key_value(view_shift);
        key_value(width);
        key_value(height);
        key_value(mask_w);
        key_value(mask_h);
        key_value(box);
        key_value(geometry_revision);
        key_value(evaluation_revision);
        key_value(theme.outline.width);
        for (const auto di : draw_order) {
            const int owner = draw_owner[di];
            const bool hidden = owner < 0 || owner_hidden(owner);
            key_value(di);
            key_value(hidden);
            if (hidden)
                continue;
            key_value(object_selected(owner));
            if (owner < static_cast<int>(render_models.size()))
                key_bytes(
                    render_models[static_cast<std::size_t>(owner)].m.data(),
                    sizeof(float) * 16);
        }
        const bool cacheable = !edit_mode && !editing_in_progress();
        const bool mask_kept = cacheable && mask_key == outline_mask_key;
        outline_mask_key = cacheable ? mask_key : 0;
        glBindFramebuffer(GL_FRAMEBUFFER, outline_fbo);
        glViewport(0, 0, mask_w, mask_h);
        clip_to(3 * kReach);
        glClearColor(0.F, 0.F, 0.F, 1.F);
        if (!mask_kept && frame_alpha) {
            // The selection's coverage, resolved from the frame's alpha;
            // the blit honours the scissor above.
            glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
            glBlitFramebuffer(0, 0, fb_w, fb_h, 0, 0, mask_w, mask_h,
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glBindFramebuffer(GL_FRAMEBUFFER, outline_fbo);
        } else if (!mask_kept) {
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        }
        glEnable(GL_DEPTH_TEST);
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);
        set_camera(outline_mask_pipe);
        const auto mask_model_loc =
            glGetUniformLocation(outline_mask_pipe, "model");
        const auto mask_selected_loc =
            glGetUniformLocation(outline_mask_pipe, "selected");
        glBindVertexArray(vao);
        // Every visible draw writes depth, so a selected object standing
        // behind another is occluded in the mask exactly as it is on screen;
        // only the selected ones write into red.
        for (const auto di : draw_order) {
            const int owner = draw_owner[di];
            if (mask_kept || frame_alpha || owner < 0 || owner_hidden(owner))
                continue;
            const bool picked = object_selected(owner);
            if (!picked && owner < object_count() && !may_occlude(owner))
                continue;
            const auto &draw = render_draws[di];
            static const Mat4 identity{};
            const bool transformed =
                owner < static_cast<int>(render_models.size());
            const auto &model =
                transformed ? render_models[static_cast<std::size_t>(owner)]
                            : identity;
            glUniformMatrix4fv(mask_model_loc, 1, GL_FALSE, model.m.data());
            glUniform1f(mask_selected_loc, picked ? 1.F : 0.F);
            glDrawElements(GL_TRIANGLES,
                           static_cast<GLsizei>(draw.index_count),
                           GL_UNSIGNED_INT,
                           reinterpret_cast<void *>(
                               static_cast<std::uintptr_t>(draw.first_index) *
                               sizeof(std::uint32_t)));
        }
        glUseProgram(outline_pipe);
        glUniform1i(glGetUniformLocation(outline_pipe, "src"), 0);
        glUniform1i(glGetUniformLocation(outline_pipe, "mask"), 1);
        glUniform1i(glGetUniformLocation(outline_pipe, "mask_in_alpha"),
                    frame_alpha ? 1 : 0);
        glUniform2f(glGetUniformLocation(outline_pipe, "texel"),
                    1.F / static_cast<float>(mask_w),
                    1.F / static_cast<float>(mask_h));
        const auto &outline = theme.outline;
        glUniform3f(glGetUniformLocation(outline_pipe, "tint"),
                    outline.colour.r, outline.colour.g, outline.colour.b);
        glUniform1f(glGetUniformLocation(outline_pipe, "opacity"),
                    outline.opacity);
        // Scaled with the drawable so the band is the same thickness to the
        // eye on a HiDPI window as on a normal one; the theme sets it in
        // pixels at 900 px tall.
        const float band = std::clamp(
            static_cast<float>(mask_h) / 900.F * outline.width, 0.75F, 6.F);
        glUniform1f(glGetUniformLocation(outline_pipe, "width"), band);
        // The undilated mask stays on unit 1 for the final comparison.
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, outline_tex);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glBindVertexArray(blur_vao);
        // Horizontal dilation of the mask into the scratch target...
        if (!mask_kept) {
            glBindFramebuffer(GL_FRAMEBUFFER, outline_tmp_fbo);
            glViewport(0, 0, mask_w, mask_h);
            clip_to(2 * kReach);
            glClear(GL_COLOR_BUFFER_BIT);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, outline_tex);
            glUniform2f(glGetUniformLocation(outline_pipe, "axis"), 1.F, 0.F);
            glUniform1i(glGetUniformLocation(outline_pipe, "final_pass"), 0);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        // ...then vertical over that, compared against the mask, onto the
        // screen.
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, fb_w, fb_h);
        clip_to(kReach);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, outline_tmp_tex);
        glUniform2f(glGetUniformLocation(outline_pipe, "axis"), 0.F, 1.F);
        glUniform1i(glGetUniformLocation(outline_pipe, "final_pass"), 1);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);
        glEnable(GL_DEPTH_TEST);
        // Leave the texture units as the mesh pass expects to find them: the
        // channel cache assumes nothing else rebinds them mid-frame.
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, 0);
        bound_channels = ChannelSet{};
        glBindVertexArray(vao);
        glUseProgram(pipeline);
        // The frame's own clear colour must survive this: the mask clear above
        // would otherwise repaint the viewport background black next frame.
        glClearColor(kCanvas.r, kCanvas.g, kCanvas.b, 1.F);
    }
    if (sculpt_on && traced_view)
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    scene_marks.mark(3);
    if (sculpt_on) {
        glUniform1i(freeze_shade_loc, 0);
        if (surface_mode)
            upload_surface_mesh();
        else
            upload_sculpt_mesh();
        if ((surface_mode ? surface_index_count : sculpt_index_count) > 0) {
            // No scene object behind it: identity model, flat clay in the six
            // channel slots, and the constant UV a surface with no UVs needs.
            ensure_sculpt_channels();
            for (std::size_t c = 0; c < kChannelCount; ++c) {
                glActiveTexture(texture_unit(channel_texture_unit(c)));
                glBindTexture(GL_TEXTURE_2D, sculpt_channels[c]);
            }
            bound_channels = sculpt_channels;
            bound_owner = -2;
            glVertexAttrib2f(2, 0.F, 0.F);
            // A surface session is in the world; voxel chunks are in their
            // grid's rigid frame, which places them.
            const dcc::SymmetryFrame grid = !surface_mode && sculpt
                                                ? sculpt->frame()
                                                : dcc::SymmetryFrame{};
            const Mat4 sculpt_model = frame_matrix(grid);
            const std::array<float, 9> sculpt_normals{
                grid.axes[0].x, grid.axes[0].y, grid.axes[0].z,
                grid.axes[1].x, grid.axes[1].y, grid.axes[1].z,
                grid.axes[2].x, grid.axes[2].y, grid.axes[2].z};
            glUniformMatrix4fv(model_loc, 1, GL_FALSE, sculpt_model.m.data());
            if (cull)
                glEnable(GL_CULL_FACE);
            glUniformMatrix3fv(normal_loc, 1, GL_FALSE, sculpt_normals.data());
            // Detail is laid in the object's own space, as it will be once
            // the sculpt is committed, so it does not move on leaving.
            {
                const auto object = static_cast<std::size_t>(sculpt_object);
                const Mat4 model = object < object_model.size()
                                       ? object_model[object]
                                       : Mat4{};
                const Mat4 into =
                    mat4_multiply(inverse_affine(model), sculpt_model);
                const auto out_normals = normal_matrix_of(model);
                glUniformMatrix4fv(detail_space_loc, 1, GL_FALSE,
                                   into.m.data());
                glUniformMatrix3fv(detail_to_world_loc, 1, GL_FALSE,
                                   out_normals.data());
            }
            glUniform3f(albedo_loc, dcc::kSculptClayAlbedo,
                        dcc::kSculptClayAlbedo, dcc::kSculptClayAlbedo);
            bsdf_uniforms.set(dcc::BsdfInputs{}, true);
            glUniform3i(has_sub_maps_loc, 0, 0, 0);
            glUniform1i(has_normal_loc, 0);
            glUniform1i(has_height_loc, 0);
            glUniform1i(selected_loc, 0);
            glUniform1f(flash_loc, 0.F);
            if (surface_mode) {
                glUniform1i(mask_shade_loc, 1);
                glUniform1i(face_sets_loc, show_face_sets ? 1 : 0);
                glUniform1i(hand_marks_loc, show_hand_marks ? 1 : 0);
                for (const auto &[id, chunk] : surface_gpu) {
                    static_cast<void>(id);
                    glBindVertexArray(chunk.vao);
                    glDrawElements(GL_TRIANGLES, chunk.count, GL_UNSIGNED_INT,
                                   nullptr);
                }
                glUniform1i(mask_shade_loc, 0);
            } else {
                // Volumetric paint shows once there is any.
                const GLint vertex_material_loc =
                    glGetUniformLocation(pipeline, "vertex_material");
                glUniform1i(vertex_material_loc,
                            sculpt_material_live() ? 1 : 0);
                // Its relief is its own pack's layer 1, which every live
                // vertex names.
                sync_live_relief_gpu();
                bind_relief(relief_live_gpu);
                for (const auto &[key, chunk] : sculpt_gpu) {
                    static_cast<void>(key);
                    glBindVertexArray(chunk.vao);
                    glDrawElements(GL_TRIANGLES, chunk.count, GL_UNSIGNED_INT,
                                   nullptr);
                }
                glUniform1i(vertex_material_loc, 0);
                bind_relief(relief_scene_gpu);
            }
            glBindVertexArray(vao);
        }
    }
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glDisable(GL_CULL_FACE);
    // The view stencil on the surface it paints, before the grid.
    draw_stencil_overlay(static_cast<float>(width), static_cast<float>(height),
                         set_camera, render_models, render_draws);
    glUseProgram(pipeline);
    scene_marks.mark(4);
    if (show_grid && !rendered && !sculpt_on) {
        // This renderer is Y-up, so XZ is its ground plane, and it stays the
        // ground while orbiting. Only a view looking straight down an axis --
        // numpad 1 or 3, either projection -- swaps to the plane facing it, as
        // Blender does. The tolerance is tight so the startup view and a free
        // orbit never flip the grid into a wall.
        const auto view_forward = normalize(sub(render_target, eye));
        constexpr float kAxisAligned = 0.999F;
        const int plane = std::fabs(view_forward.z) > kAxisAligned   ? 1
                          : std::fabs(view_forward.x) > kAxisAligned ? 2
                                                                     : 0;
        const bool axis_view =
            plane != 0 || std::fabs(view_forward.y) > kAxisAligned;
        const GLuint grid = axis_view ? grid_backdrop_pipe : grid_pipe;
        glUseProgram(grid);
        set_camera(grid);
        glUniform3f(glGetUniformLocation(grid, "color_minor"), kGridMinor.r,
                    kGridMinor.g, kGridMinor.b);
        glUniform3f(glGetUniformLocation(grid, "color_major"), kGridMajor.r,
                    kGridMajor.g, kGridMajor.b);
        glUniform3f(glGetUniformLocation(grid, "color_axis_x"), kAxisX.r,
                    kAxisX.g, kAxisX.b);
        glUniform3f(glGetUniformLocation(grid, "color_axis_y"), kAxisY.r,
                    kAxisY.g, kAxisY.b);
        glUniform3f(glGetUniformLocation(grid, "color_axis_z"), kAxisZ.r,
                    kAxisZ.g, kAxisZ.b);
        // In perspective the grid has faded out by fade_distance, so the quad
        // only needs to reach a little past it. It used to reach half-way to
        // the far plane -- a thousand orbit distances -- and a camera-facing
        // quad that large, clipped at the near plane, lost enough precision on
        // some GPUs to draw a strip along the bottom of the view with the grid
        // and axes visibly offset. Orthographic views have no near-plane
        // perspective to lose and keep the long reach.
        const float fade_distance =
            render_ortho ? 1.0e6F
                         : std::min(render_distance * 25.F, far_clip * 0.45F);
        const float grid_extent =
            render_ortho ? far_clip * 0.5F
                         : std::min(far_clip * 0.5F, fade_distance * 1.1F);
        glUniform1f(glGetUniformLocation(grid, "extent"), grid_extent);
        glUniform1f(glGetUniformLocation(grid, "fade_distance"),
                    fade_distance);
        {
            // Framebuffer pixels per logical pixel: 1 on an ordinary display,
            // 2 on a 4K one at 200%.
            int logical_w{}, logical_h{};
            drawable_size(logical_w, logical_h);
            const float pixel_ratio =
                logical_w > 0
                    ? static_cast<float>(fb_w) / static_cast<float>(logical_w)
                    : 1.F;
            glUniform1f(glGetUniformLocation(grid, "line_pixels"),
                        kGridLinePixels * std::max(pixel_ratio, 1.F));
            glUniform1f(glGetUniformLocation(grid, "line_width"),
                        theme.viewport.grid_width *
                            std::max(pixel_ratio, 1.F));
            glUniform1f(glGetUniformLocation(grid, "axis_width"),
                        theme.viewport.axis_width *
                            std::max(pixel_ratio, 1.F));
        }
        // The grid follows the view target within its plane and stays on the
        // world origin across it.
        const dcc::Vec3 origin{plane == 2 ? 0.F : render_target.x,
                               plane == 0 ? 0.F : render_target.y,
                               plane == 1 ? 0.F : render_target.z};
        glUniform3f(glGetUniformLocation(grid, "grid_origin"), origin.x,
                    origin.y, origin.z);
        glUniform1i(glGetUniformLocation(grid, "plane"), plane);
        glDisable(GL_CULL_FACE);
        glBindVertexArray(grid_vao);
        // The floor's image is kept while everything it is drawn from stays
        // the same, and drawn from that copy: one fetch a pixel instead of
        // the grid's sums, which were 2 ms of a 4K frame. A view that has
        // just moved draws directly; once it has held still for a frame the
        // copy is made. The axis views' backdrop writes depth, so it never
        // uses the copy.
        bool from_cache = false;
        if (!axis_view) {
            int logical_w{}, logical_h{};
            drawable_size(logical_w, logical_h);
            const std::vector<float> inputs{
                eye.x, eye.y, eye.z, render_target.x, render_target.y,
                render_target.z, view_half, camera_ortho_half,
                render_ortho ? 1.F : 0.F,
                // Opening a panel recentres the
                // view; a stale grid stayed put
                // while the meshes moved.
                view_shift[0], view_shift[1], static_cast<float>(width),
                static_cast<float>(height), static_cast<float>(logical_w),
                fade_distance, grid_extent, kGridLinePixels,
                theme.viewport.grid_width, theme.viewport.axis_width,
                kGridMinor.r, kGridMinor.g, kGridMinor.b, kGridMajor.r,
                kGridMajor.g, kGridMajor.b, kAxisX.r, kAxisX.g, kAxisX.b,
                kAxisY.r, kAxisY.g, kAxisY.b, kAxisZ.r, kAxisZ.g, kAxisZ.b};
            if (grid_cache_fbo == 0 || grid_cache_w != fb_w ||
                grid_cache_h != fb_h) {
                make_color_target(grid_cache_fbo, grid_cache_tex, fb_w, fb_h);
                grid_cache_w = fb_w;
                grid_cache_h = fb_h;
                grid_cache_ready = false;
                grid_cache_inputs.clear();
            }
            if (inputs != grid_cache_inputs) {
                grid_cache_inputs = inputs;
                grid_cache_ready = false;
            } else if (!grid_cache_ready) {
                glBindFramebuffer(GL_FRAMEBUFFER, grid_cache_fbo);
                glViewport(0, 0, fb_w, fb_h);
                glClearColor(0.F, 0.F, 0.F, 0.F);
                glClear(GL_COLOR_BUFFER_BIT);
                glDisable(GL_DEPTH_TEST);
                glDisable(GL_BLEND);
                glDrawArrays(GL_TRIANGLE_STRIP, plane * 4, 4);
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                glViewport(0, 0, fb_w, fb_h);
                glEnable(GL_DEPTH_TEST);
                glClearColor(kCanvas.r, kCanvas.g, kCanvas.b, 0.F);
                grid_cache_ready = true;
            }
            from_cache = grid_cache_ready;
        }
        if (from_cache) {
            glUseProgram(grid_cached_pipe);
            set_camera(grid_cached_pipe);
            glUniform1f(glGetUniformLocation(grid_cached_pipe, "extent"),
                        grid_extent);
            glUniform3f(glGetUniformLocation(grid_cached_pipe, "grid_origin"),
                        origin.x, origin.y, origin.z);
            glUniform1i(glGetUniformLocation(grid_cached_pipe, "grid_cache"),
                        kUnitGridCache);
            glActiveTexture(texture_unit(kUnitGridCache));
            glBindTexture(GL_TEXTURE_2D, grid_cache_tex);
            glActiveTexture(GL_TEXTURE0);
        }
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(-1.F, -1.F);
        glDepthMask(GL_FALSE);
        glDrawArrays(GL_TRIANGLE_STRIP, plane * 4, 4);
        glDepthMask(GL_TRUE);
        glDisable(GL_POLYGON_OFFSET_FILL);
        glDisable(GL_BLEND);
    }
    scene_marks.mark(5);
    // Island borders on the mesh. Drawn as their own pass rather than into the
    // gizmo buffer below, because that one deliberately ignores depth: a gizmo
    // has to be reachable through the model, while a seam is a property of the
    // surface and reads as nonsense when the far side shows through.
    if ((!show_uv_islands || sculpt_on) && !uv_overlay_cache.key.empty()) {
        // Out of UV display the cached overlay is only memory.
        auto &cache = uv_overlay_cache;
        glDeleteBuffers(1, &cache.faces_vbo);
        glDeleteBuffers(1, &cache.edges_vbo);
        glDeleteBuffers(1, &cache.dots_vbo);
        glDeleteBuffers(1, &cache.uvs_vbo);
        glDeleteVertexArrays(1, &cache.vao);
        cache = {};
    }
    if (show_uv_islands && !sculpt_on) {
        ensure_uv_layout();
        if (uv_visualization != dcc::UvVisualization::islands)
            ensure_uv_diagnostics();
        if (uv_layout_object >= 0 &&
            ((edit_mode && !uv_path_indices.empty()) ||
             !uv_layout.triangle_islands.empty() || !marked_uv_seams.empty() ||
             uv_path_active || !uv_path_segments.empty() ||
             !uv_path_preview.empty())) {
            if (models_dirty)
                rebuild_models();
            const auto &model =
                render_models[static_cast<std::size_t>(uv_layout_object)];
            // A line lying exactly on the surface z-fights it. Nudging along
            // the eye vector rather than by a fixed epsilon keeps the bias
            // constant in screen terms at any distance or scale.
            const auto lift = [&](dcc::Vec3 p) {
                const auto to_eye = sub(eye, p);
                const float span = std::sqrt(dot(to_eye, to_eye));
                return span > 1e-6F ? add(p, scale(to_eye, 0.0025F)) : p;
            };
            // World units per screen pixel at a point, so every mark below can
            // be asked for in pixels and hold that size at any zoom or model
            // scale. Under an orthographic camera the frame height does not
            // depend on the point at all, which is exactly why the two cases
            // differ.
            const float frame_half = std::tan(std::max(view_half, 0.01F));
            const float ortho_span = camera_ortho_half > 0.F
                                         ? camera_ortho_half
                                         : distance * frame_half;
            const auto forward = normalize(sub(target, eye));
            const auto world_per_pixel = [&](dcc::Vec3 p) {
                const float span =
                    ortho ? ortho_span
                          : std::max(dot(sub(p, eye), forward), 1e-3F) *
                                frame_half;
                return 2.F * span / std::max(static_cast<float>(height), 1.F);
            };
            dcc::Vec3 screen_right{}, screen_up{};
            camera_basis(screen_right, screen_up);
            // Marks are stated once, here, so the seam overlay reads as one
            // system: a committed seam is the heaviest line on screen, an
            // unwrap border the lightest, and the live preview sits between
            // them.
            constexpr auto kSeam =
                dcc::uv_overlay_style(dcc::UvOverlayRole::committed_seam);
            constexpr auto kUvBoundary =
                dcc::uv_overlay_style(dcc::UvOverlayRole::open_boundary);
            constexpr auto kGenerated =
                dcc::uv_overlay_style(dcc::UvOverlayRole::generated_seam);
            constexpr auto kPath =
                dcc::uv_overlay_style(dcc::UvOverlayRole::session_mark);
            constexpr auto kPreview =
                dcc::uv_overlay_style(dcc::UvOverlayRole::live_path);
            constexpr auto kAnchor =
                dcc::uv_overlay_style(dcc::UvOverlayRole::anchor);
            constexpr float kHandlePx =
                kAnchor.width_px; // anchor / hover square
            constexpr float kHandleOutlinePx =
                4.F; // added to the square behind it
            // The island fills, corner dots and layout borders cost a pass
            // over every triangle; they are built again only when something
            // they are drawn from changes, not on every frame UV Edit draws.
            const bool checker_view = uv_checker_view();
            std::string overlay_key;
            const auto put = [&overlay_key](const auto &value) {
                overlay_key.append(reinterpret_cast<const char *>(&value),
                                   sizeof value);
            };
            // Not the camera: the shader fits these to it
            // (uv_overlay_program).
            put(model);
            put(uv_layout_object);
            put(uv_layout_revision);
            put(geometry_revision);
            put(transform_revision);
            put(uv_visualization);
            put(checker_view);
            put(edit_mode);
            put(uv_diagnostics_ready);
            put(uv_triangle_metrics.size());
            put(uv_density_reference());
            put(theme.islands);
            put(kCanvas);
            for (const auto role : {dcc::UvOverlayRole::committed_seam,
                                    dcc::UvOverlayRole::selection,
                                    dcc::UvOverlayRole::open_boundary})
                put(overlay_rgb(role));
            put(selected_island);
            put(selected_uv_islands.size());
            {
                // Order-independent, as the set's iteration order is.
                std::uint64_t picked = 0;
                for (const auto island : selected_uv_islands)
                    picked += (island + 1ULL) * 0x9E3779B97F4A7C15ULL;
                put(picked);
            }
            put(marked_uv_seams.size());
            for (const auto &mark : marked_uv_seams)
                put(mark);
            auto &cache = uv_overlay_cache;
            bool rebuild = cache.key != overlay_key;
            if (rebuild) {
                cache.key = std::move(overlay_key);
                cache.faces.clear();
                cache.dots.clear();
                cache.uvs.clear();
                cache.edges.clear();
                cache.selected_edges.clear();
            }
            // This frame's marks: seams, the path and its preview.
            std::vector<OverlayVertex> islands;
            const auto ribbon = [&](dcc::Vec3 a, dcc::Vec3 b, Rgb tint,
                                    float alpha, float pixels) {
                overlay_ribbon(
                    islands, a, b, eye, world_per_pixel(a) * pixels * 0.5F,
                    world_per_pixel(b) * pixels * 0.5F, tint, alpha);
            };
            // A cached border: its quad's corners keep both ends unlifted
            // and a signed half width; the shader lifts and widens them.
            // The corners at `b` carry the sign flipped, since the shader
            // measures `along` from the corner's own end.
            const auto cached_ribbon = [&](dcc::Vec3 a, dcc::Vec3 b, Rgb tint,
                                           float alpha, float pixels) {
                const auto along = sub(b, a);
                if (!(dot(along, along) > 1e-14F))
                    return;
                const float half = pixels * 0.5F;
                const auto corner = [&](dcc::Vec3 at, dcc::Vec3 other,
                                        float side) {
                    cache.edges.push_back({at.x, at.y, at.z, tint.r, tint.g,
                                           tint.b, alpha, other.x, other.y,
                                           other.z, side});
                };
                // A - oa, A + oa, B + ob, B - ob, as two triangles.
                const std::array<std::pair<bool, float>, 6> quad{
                    {{true, -1.F},
                     {true, 1.F},
                     {false, 1.F},
                     {true, -1.F},
                     {false, 1.F},
                     {false, -1.F}}};
                for (const auto &[at_a, sign] : quad)
                    corner(at_a ? a : b, at_a ? b : a,
                           at_a ? sign * half : -sign * half);
            };
            auto &island_faces = cache.faces;
            auto &vertex_dots = cache.dots;
            // Each face corner's UV, for the Texel Density checker.
            auto &island_uvs = cache.uvs;
            auto &selected_uv_edges = cache.selected_edges;
            // Mesh vertex index to its corner dot, while building.
            std::unordered_map<std::uint32_t, std::size_t> dot_of;
            const auto object_triangles =
                rebuild || displayed_seams_dirty
                    ? object_indices(scene, uv_layout_object)
                    : std::vector<std::uint32_t>{};
            island_faces.reserve(object_triangles.size());
            for (std::size_t t = 0; t + 2 < object_triangles.size() && rebuild;
                 t += 3) {
                const auto island =
                    t / 3 < uv_layout.triangle_islands.size()
                        ? uv_layout.triangle_islands[t / 3]
                        : std::numeric_limits<std::uint32_t>::max();
                const bool have_island =
                    island != std::numeric_limits<std::uint32_t>::max();
                const auto tint =
                    !have_island && (uv_visualization ==
                                         dcc::UvVisualization::islands ||
                                     uv_visualization ==
                                         dcc::UvVisualization::islands_density)
                        ? Rgb{}
                        : uv_triangle_color(have_island ? island : 0, t / 3);
                std::array<dcc::Vec3, 3> points{};
                bool valid = true;
                for (std::size_t k = 0; k < 3; ++k) {
                    const auto raw = object_triangles[t + k];
                    if (raw >= scene.vertices.size()) {
                        valid = false;
                        break;
                    }
                    points[k] =
                        mat4_point(model, scene.vertices[raw].position);
                }
                if (!valid)
                    continue;
                float min_edge = std::numeric_limits<float>::max();
                for (std::size_t k = 0; k < 3; ++k) {
                    const auto delta = sub(points[k], points[(k + 1) % 3]);
                    min_edge =
                        std::min(min_edge, std::sqrt(dot(delta, delta)));
                }
                // Never 0, so the sign still says "selected".
                min_edge = std::max(min_edge, 1e-30F);
                const bool selected =
                    edit_mode && have_island && uv_island_selected(island);
                if (selected)
                    for (std::size_t k = 0; k < 3; ++k)
                        selected_uv_edges.insert(marked_uv_edge(
                            scene.vertices[object_triangles[t + k]].position,
                            scene.vertices[object_triangles[t + (k + 1) % 3]]
                                .position));
                for (std::size_t k = 0; k < 3; ++k) {
                    const auto &p = points[k];
                    island_faces.push_back(
                        {p.x, p.y, p.z, tint.r, tint.g, tint.b,
                         selected ? -min_edge : min_edge, points[0].x,
                         points[0].y, points[0].z, 0.F});
                    if (checker_view) {
                        const auto &corner =
                            scene.vertices[object_triangles[t + k]];
                        island_uvs.push_back({corner.u, corner.v});
                    }
                    // A corner dot shows where any triangle round it is
                    // wide enough on screen (the shader's test), so it keeps
                    // the widest; and it is selected with any of them.
                    if (edit_mode) {
                        const auto [it, inserted] = dot_of.emplace(
                            object_triangles[t + k], vertex_dots.size());
                        if (inserted) {
                            vertex_dots.push_back(
                                {p.x, p.y, p.z, 0, 0, 0,
                                 selected ? -min_edge : min_edge, p.x, p.y,
                                 p.z, 0.F});
                        } else {
                            auto &a = vertex_dots[it->second].a;
                            const float widest =
                                std::max(std::abs(a), min_edge);
                            a = (a < 0.F || selected) ? -widest : widest;
                        }
                    }
                }
            }

            // Every island border, drawn from the layout alone: a cut the mesh
            // does not have (the surface joins across it and only the unwrap
            // tore it), or an edge where the surface simply ends. Generated
            // cuts and hand-marked seams are black at distinct widths.
            // This used to draw the cuts from the seam
            // map, which pairs the two sides of each one -- a second
            // derivation as expensive as the layout, for lines the layout
            // already knows.
            // A seam the user marked: red-orange over a dark edge, so it
            // stands out from black borders and from any island tint.
            const auto seam_ribbon = [&](dcc::Vec3 a, dcc::Vec3 b, Rgb tint,
                                         float pixels) {
                ribbon(a, b, kCanvas, 0.9F, pixels + dcc::kUvSeamHaloPx);
                ribbon(a, b, tint, 1.F, pixels);
            };
            if (rebuild)
                cache.edges.reserve(uv_layout.edges.size() * 6);
            for (std::size_t e = 0; rebuild && e < uv_layout.edges.size();
                 ++e) {
                const auto &edge = uv_layout.edges[e];
                const bool marked =
                    marked_uv_seams.contains(marked_uv_edge(edge.p0, edge.p1));
                const auto a = mat4_point(model, edge.p0);
                const auto b = mat4_point(model, edge.p1);
                // Marked seams keep their colour on a selected island too:
                // turning them cyan hid exactly the cuts being checked.
                if (marked) {
                    cached_ribbon(a, b, kCanvas, 0.9F,
                                  kSeam.width_px + dcc::kUvSeamHaloPx);
                    cached_ribbon(
                        a, b, overlay_rgb(dcc::UvOverlayRole::committed_seam),
                        1.F, kSeam.width_px);
                } else
                    cached_ribbon(
                        a, b,
                        edit_mode && uv_island_selected(edge.island)
                            ? overlay_rgb(dcc::UvOverlayRole::selection)
                            : overlay_rgb(dcc::UvOverlayRole::open_boundary),
                        1.F,
                        edge.seam ? kGenerated.width_px
                                  : kUvBoundary.width_px);
            }
            // Durable marked edges can lie inside an existing UV island. They
            // are not necessarily unwrap borders and have no live path after
            // restart.
            if (displayed_seams_dirty) {
                displayed_seams.clear();
                std::set<MarkedUvEdge> selected_marks;
                if (!scene.seams.empty())
                    for (std::size_t t = 0; t + 2 < object_triangles.size();
                         t += 3)
                        for (std::size_t e = 0; e < 3; ++e) {
                            const auto key = marked_uv_edge(
                                scene.vertices[object_triangles[t + e]]
                                    .position,
                                scene
                                    .vertices[object_triangles[t +
                                                               (e + 1) % 3]]
                                    .position);
                            if (marked_uv_seams.contains(key))
                                selected_marks.insert(key);
                        }
                for (const auto &seam : scene.seams)
                    if (selected_marks.contains(
                            marked_uv_edge(seam.p0, seam.p1)))
                        displayed_seams.push_back(seam);
                displayed_seams_dirty = false;
            }
            for (const auto &seam : displayed_seams)
                seam_ribbon(
                    lift(mat4_point(model, seam.p0)),
                    lift(mat4_point(model, seam.p1)),
                    selected_uv_edges.contains(
                        marked_uv_edge(seam.p0, seam.p1))
                        ? overlay_rgb(dcc::UvOverlayRole::selection)
                        : overlay_rgb(dcc::UvOverlayRole::committed_seam),
                    kPath.width_px);
            for (const auto &segment : uv_path_segments) {
                for (std::size_t i = 1; i < segment.size(); ++i)
                    seam_ribbon(lift(mat4_point(model, segment[i - 1])),
                                lift(mat4_point(model, segment[i])),
                                overlay_rgb(dcc::UvOverlayRole::session_mark),
                                kPath.width_px);
            }
            for (std::size_t i = 1; i < uv_path_preview.size(); ++i)
                ribbon(lift(mat4_point(model, uv_path_preview[i - 1])),
                       lift(mat4_point(model, uv_path_preview[i])),
                       overlay_rgb(dcc::UvOverlayRole::live_path), 1.F,
                       kPreview.width_px);
            // The path's two ends. Without them there is nothing on screen
            // saying where the next segment starts from or which vertex a
            // click will take, which is the whole reason the tool felt like
            // guesswork.
            std::vector<OverlayVertex> handles;
            const auto handle = [&](dcc::Vec3 point, Rgb tint) {
                // Picking already returns world positions for these handles.
                const auto p = lift(point);
                const float unit = world_per_pixel(p);
                overlay_square(handles, p, screen_right, screen_up,
                               unit * (kHandlePx + kHandleOutlinePx) * 0.5F,
                               kCanvas, 0.92F);
                overlay_square(handles, p, screen_right, screen_up,
                               unit * kHandlePx * 0.5F, tint, 1.F);
            };
            if (uv_path_active && uv_path_has_anchor)
                handle(uv_path_anchor_point, kSuccess);
            if (uv_path_active && uv_path_hover_valid &&
                !(uv_path_has_anchor &&
                  uv_path_hover_vertex == uv_path_anchor))
                handle(uv_path_hover_point, kFg);
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glEnable(GL_DEPTH_TEST);
            glDepthMask(GL_FALSE);
            // The cached parts: their own VAO and buffers, uploaded when
            // rebuilt rather than every frame, and fitted to the camera by
            // uv_overlay_program.
            if (cache.vao == 0) {
                glGenVertexArrays(1, &cache.vao);
                for (auto *made : {&cache.faces_vbo, &cache.edges_vbo,
                                   &cache.dots_vbo, &cache.uvs_vbo})
                    glGenBuffers(1, made);
                rebuild = true;
            }
            glBindVertexArray(cache.vao);
            if (rebuild) {
                // Unselected dots first, so the selected draw over them.
                std::stable_partition(vertex_dots.begin(), vertex_dots.end(),
                                      [](const auto &v) { return v.a >= 0; });
                const auto upload = [](GLuint buffer, const auto &data) {
                    glBindBuffer(GL_ARRAY_BUFFER, buffer);
                    glBufferData(
                        GL_ARRAY_BUFFER,
                        static_cast<GLsizeiptr>(data.size() * sizeof(data[0])),
                        data.empty() ? nullptr : data.data(), GL_STATIC_DRAW);
                };
                upload(cache.faces_vbo, island_faces);
                upload(cache.edges_vbo, cache.edges);
                upload(cache.dots_vbo, vertex_dots);
                upload(cache.uvs_vbo, island_uvs);
            }
            const auto point_at = [](GLuint buffer) {
                constexpr auto kStride =
                    static_cast<GLsizei>(sizeof(UvOverlayVertex));
                const auto at = [](std::size_t floats) {
                    return reinterpret_cast<void *>(floats * sizeof(float));
                };
                glBindBuffer(GL_ARRAY_BUFFER, buffer);
                glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, kStride,
                                      nullptr);
                glEnableVertexAttribArray(0);
                glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, kStride,
                                      at(3));
                glEnableVertexAttribArray(1);
                glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, kStride,
                                      at(7));
                glEnableVertexAttribArray(3);
                glVertexAttribPointer(4, 1, GL_FLOAT, GL_FALSE, kStride,
                                      at(10));
                glEnableVertexAttribArray(4);
            };
            // World units per pixel, as world_per_pixel() works it out.
            const float pixels = std::max(static_cast<float>(height), 1.F);
            const auto fit = [&](GLuint pipe) {
                glUseProgram(pipe);
                set_camera(pipe);
                glUniform1f(glGetUniformLocation(pipe, "uv_wpp_persp"),
                            2.F * frame_half / pixels);
                glUniform1f(glGetUniformLocation(pipe, "uv_wpp_ortho"),
                            ortho ? 2.F * ortho_span / pixels : 0.F);
            };
            fit(uv_overlay_pipe);
            const auto uv_pass =
                glGetUniformLocation(uv_overlay_pipe, "uv_pass");
            glUniform1f(glGetUniformLocation(uv_overlay_pipe, "uv_fill_alpha"),
                        uv_visualization == dcc::UvVisualization::islands
                            ? 0.32F
                        : checker_view ? 0.9F
                                       : 0.92F);
            const auto checker_loc =
                glGetUniformLocation(uv_overlay_pipe, "uv_checker");
            const bool checkered =
                checker_view && island_uvs.size() == island_faces.size();
            glUniform1f(checker_loc,
                        checkered ? std::max(uv_checker_squares, 1.F) : 0.F);
            if (checkered) {
                glBindBuffer(GL_ARRAY_BUFFER, cache.uvs_vbo);
                glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE,
                                      2 * sizeof(float), nullptr);
                glEnableVertexAttribArray(2);
            } else {
                glDisableVertexAttribArray(2);
            }
            glUniform1i(uv_pass, 1);
            if (!island_faces.empty()) {
                point_at(cache.faces_vbo);
                glDrawArrays(GL_TRIANGLES, 0,
                             static_cast<GLsizei>(island_faces.size()));
            }
            glDisableVertexAttribArray(2);
            glUniform1f(checker_loc, 0.F);
            if (edit_mode && !island_faces.empty()) {
                glUniform1i(uv_pass, 2);
                glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
                glDrawArrays(GL_TRIANGLES, 0,
                             static_cast<GLsizei>(island_faces.size()));
                glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
            }
            glUniform1i(uv_pass, 0);
            if (!cache.edges.empty()) {
                point_at(cache.edges_vbo);
                glDrawArrays(GL_TRIANGLES, 0,
                             static_cast<GLsizei>(cache.edges.size()));
            }
            // This frame's marks, built for this camera already.
            glUseProgram(overlay_pipe);
            set_camera(overlay_pipe);
            glBindVertexArray(overlay_vao);
            glBindBuffer(GL_ARRAY_BUFFER, overlay_vbo);
            glUniform1i(glGetUniformLocation(overlay_pipe, "uv_pass"), 0);
            const auto draw_overlay_triangles =
                [&](const std::vector<OverlayVertex> &verts) {
                    if (verts.empty())
                        return;
                    glBufferData(GL_ARRAY_BUFFER,
                                 static_cast<GLsizeiptr>(
                                     verts.size() * sizeof(OverlayVertex)),
                                 verts.data(), GL_STREAM_DRAW);
                    glDrawArrays(GL_TRIANGLES, 0,
                                 static_cast<GLsizei>(verts.size()));
                };
            draw_overlay_triangles(islands);
            if (edit_mode && !vertex_dots.empty()) {
                fit(uv_overlay_point_pipe);
                glBindVertexArray(cache.vao);
                point_at(cache.dots_vbo);
                glUniform1i(
                    glGetUniformLocation(uv_overlay_point_pipe, "uv_pass"), 3);
                glUniform1f(glGetUniformLocation(uv_overlay_point_pipe,
                                                 "uv_point_size"),
                            4.F * ui_scale);
                glEnable(GL_PROGRAM_POINT_SIZE);
                glDrawArrays(GL_POINTS, 0,
                             static_cast<GLsizei>(vertex_dots.size()));
                glDisable(GL_PROGRAM_POINT_SIZE);
                glUseProgram(overlay_pipe);
                glBindVertexArray(overlay_vao);
                glBindBuffer(GL_ARRAY_BUFFER, overlay_vbo);
            }
            // Handles ignore depth. Two squares cannot clutter the view, and a
            // handle you have to orbit to find is not a handle.
            glDisable(GL_DEPTH_TEST);
            draw_overlay_triangles(handles);
            glEnable(GL_DEPTH_TEST);
            glDepthMask(GL_TRUE);
            glDisable(GL_BLEND);
        }
    }
    // Transform gizmos and the bounding-box readout.
    // The sculpt reticle, lying on the surface under the pointer: the outer
    // ring is the brush radius, the inner ring where its falloff has dropped
    // to half, and the stem along the normal is how far one stroke moves the
    // surface -- up for building, down for carving. Drawn over everything,
    // like handles.
    auto &reticle_hit = locals.reticle_hit;
    auto &reticle = locals.reticle;
    if (sculpt_on && sculpt && !sculpt_brush_menu && !gesture.armed &&
        !filter_tool.armed) {
        int raw_x{}, raw_y{}, cursor_x{}, cursor_y{};
        brush_cursor(raw_x, raw_y);
        scale_mouse(raw_x, raw_y, cursor_x, cursor_y);
        dcc::Vec3 origin{}, direction{};
        pointer_ray(cursor_x, cursor_y, origin, direction);
        std::optional<dcc::SurfaceHit> surface_hit;
        if (stamp_dragging && stamp_ghost) {
            reticle_hit = stamp_ghost->center;
        } else if (stamp_live && !surface_mode) {
            reticle_hit = stamp_live->center;
        } else if (surface_mode && surface) {
            surface_hit = surface->stroke_point(origin, direction);
            if (surface_hit)
                reticle_hit = surface_hit->point;
        } else {
            reticle_hit =
                sculpt->stroke_point(origin, direction, sculpt_brush.radius);
            // A tube drawing in open space has nothing under the pointer to
            // sit the cursor on, and losing the cursor exactly while the
            // stroke is out there reads as the tool having stopped. Put it
            // where the stroke is actually laying clay: on the stroke's plane,
            // as sculpt_dab_at does.
            if (sculpt_stroke && sculpt_tool == SculptTool::tube &&
                tube_airborne)
                if (const auto on_plane = tube_plane_point(origin, direction))
                    reticle_hit = on_plane;
            if (sculpt_stroke && sculpt_tool == SculptTool::tube &&
                tube_following)
                reticle_hit = tube_target;
        }
        std::vector<OverlayVertex> rings;
        if (reticle_hit) {
            float pressure = 1.F;
#if FORMWRIGHT_HAS_PEN
            if (tablet.pen)
                pressure = tablet.pressure;
#endif
            if (surface_hit) {
                // What the stroke would do if it began now: Ctrl inverts it.
                auto shown = surface_brush;
                shown.invert =
                    sculpt_invert != ((SDL_GetModState() & KMOD_CTRL) != 0);
                reticle = dcc::surface_brush_reticle(shown, pressure);
            } else {
                // What the stroke would do if it began now: Ctrl inverts it,
                // on top of whatever V left the brush holding.
                auto shown = sculpt_brush;
                shown.invert =
                    sculpt_invert != ((SDL_GetModState() & KMOD_CTRL) != 0);
                reticle = dcc::brush_reticle(shown, pressure);
                if (sculpt_tool == SculptTool::tube) {
                    reticle.radius =
                        sculpt->tube_radius(*reticle_hit, sculpt_brush.radius,
                                            tube_sizing_pressure(pressure));
                    reticle.stroke_displacement = 0.F;
                }
            }
            const auto normal = surface_hit
                                    ? surface_hit->normal
                                    : sculpt->surface_normal(*reticle_hit);
            locals.reticle_normal = normal;
            const dcc::Vec3 reference = std::abs(normal.x) < 0.9F
                                            ? dcc::Vec3{1.F, 0.F, 0.F}
                                            : dcc::Vec3{0.F, 1.F, 0.F};
            const auto u_axis = normalize(cross(normal, reference));
            const auto v_axis = cross(normal, u_axis);
            const auto to_eye = sub(eye, *reticle_hit);
            const auto centre = add(*reticle_hit, scale(to_eye, 0.002F));
            const Rgb tint =
                surface_hit
                    ? (sculpt_invert !=
                                   ((SDL_GetModState() & KMOD_CTRL) != 0) ||
                               reticle.stroke_displacement < 0.F
                           ? kDanger
                       : reticle.stroke_displacement == 0.F ? kAccent
                                                            : kFg)
                : sculpt_tool == SculptTool::brush
                    ? (sculpt_invert != ((SDL_GetModState() & KMOD_CTRL) != 0)
                           ? kDanger
                           : sculpt_brush_tint(sculpt_brush.mode))
                    : kFg;
            const auto ring = [&](float radius, float pixels, float alpha) {
                constexpr int kSegments = 64;
                for (int i = 0; i < kSegments; ++i) {
                    const float a0 =
                        6.2831853F * static_cast<float>(i) / kSegments;
                    const float a1 =
                        6.2831853F * static_cast<float>(i + 1) / kSegments;
                    const auto p0 =
                        add(centre, add(scale(u_axis, radius * std::cos(a0)),
                                        scale(v_axis, radius * std::sin(a0))));
                    const auto p1 =
                        add(centre, add(scale(u_axis, radius * std::cos(a1)),
                                        scale(v_axis, radius * std::sin(a1))));
                    overlay_ribbon(rings, p0, p1, eye,
                                   world_per_pixel_at(p0) * pixels * 0.5F,
                                   world_per_pixel_at(p1) * pixels * 0.5F,
                                   tint, alpha);
                }
            };
            if (!surface_mode && sculpt_tool == SculptTool::stamp) {
                const auto shape =
                    stamp_live ? *stamp_live
                    : stamp_dragging && stamp_ghost
                        ? *stamp_ghost
                        : place_stamp(*reticle_hit, normal,
                                      2.F * sculpt_brush.radius * stamp_scale,
                                      stamp_rotation * 0.01745329252F,
                                      sculpt_invert != ((SDL_GetModState() &
                                                         KMOD_CTRL) != 0));
                const auto color = shape.subtract ? kDanger : kAccent;
                // Once the clay shows the stamp (dragged out or live), the
                // outline steps back so the handles over it stand out.
                // Too big to preview, the outline is all there is to see.
                const float outline =
                    (stamp_live || stamp_dragging) && !stamp_outline_active
                        ? 0.3F
                        : 0.85F;
                const auto world = [&](dcc::Vec3 p) {
                    return add(shape.center,
                               add(scale(shape.axis_x, p.x),
                                   add(scale(shape.axis_y, p.y),
                                       scale(shape.axis_z, p.z))));
                };
                const auto line = [&](dcc::Vec3 a, dcc::Vec3 b) {
                    const auto wa = world(a), wb = world(b);
                    overlay_ribbon(rings, wa, wb, eye, world_per_pixel_at(wa),
                                   world_per_pixel_at(wb), color, outline);
                };
                const auto circle = [&](dcc::Vec3 c, dcc::Vec3 u,
                                        dcc::Vec3 v) {
                    for (int i = 0; i < 64; ++i) {
                        const float a =
                            static_cast<float>(i) * 6.2831853F / 64.F;
                        const float b =
                            static_cast<float>(i + 1) * 6.2831853F / 64.F;
                        line(add(c, add(scale(u, std::cos(a)),
                                        scale(v, std::sin(a)))),
                             add(c, add(scale(u, std::cos(b)),
                                        scale(v, std::sin(b)))));
                    }
                };
                const auto e = shape.extent;
                switch (shape.source ? dcc::StampShape::box : shape.shape) {
                case dcc::StampShape::sphere:
                    circle({}, {e.x, 0, 0}, {0, e.y, 0});
                    circle({}, {e.x, 0, 0}, {0, 0, e.z});
                    circle({}, {0, e.y, 0}, {0, 0, e.z});
                    break;
                case dcc::StampShape::box:
                    for (const float x : {-e.x, e.x})
                        for (const float y : {-e.y, e.y})
                            line({x, y, -e.z}, {x, y, e.z});
                    for (const float x : {-e.x, e.x})
                        for (const float z : {-e.z, e.z})
                            line({x, -e.y, z}, {x, e.y, z});
                    for (const float y : {-e.y, e.y})
                        for (const float z : {-e.z, e.z})
                            line({-e.x, y, z}, {e.x, y, z});
                    break;
                case dcc::StampShape::cylinder:
                case dcc::StampShape::cone:
                    circle({0, -e.y, 0}, {e.x, 0, 0}, {0, 0, e.x});
                    if (shape.shape == dcc::StampShape::cylinder)
                        circle({0, e.y, 0}, {e.x, 0, 0}, {0, 0, e.x});
                    for (int i = 0; i < 8; ++i) {
                        const float a =
                            static_cast<float>(i) * 6.2831853F / 8.F;
                        const float x = e.x * std::cos(a),
                                    z = e.x * std::sin(a);
                        line({x, -e.y, z}, shape.shape == dcc::StampShape::cone
                                               ? dcc::Vec3{0, e.y, 0}
                                               : dcc::Vec3{x, e.y, z});
                    }
                    break;
                case dcc::StampShape::torus:
                    circle({}, {e.x + e.y, 0, 0}, {0, 0, e.x + e.y});
                    circle({}, {e.x - e.y, 0, 0}, {0, 0, e.x - e.y});
                    for (int i = 0; i < 8; ++i) {
                        const float a =
                            static_cast<float>(i) * 6.2831853F / 8.F;
                        const dcc::Vec3 radial{std::cos(a), 0, std::sin(a)};
                        circle(scale(radial, e.x), scale(radial, e.y),
                               {0, e.y, 0});
                    }
                    break;
                }
            } else {
                ring(reticle.radius, 2.2F, 0.95F);
            }
            if (sculpt_tool == SculptTool::brush &&
                reticle.falloff_radius < reticle.radius * 0.98F)
                ring(reticle.falloff_radius, 1.2F, 0.6F);
            // The stem is at least a few pixels, so a gentle brush still shows
            // which way it pushes.
            const float stem_min = world_per_pixel_at(centre) * 6.F;
            const float stem = reticle.stroke_displacement;
            if (stem != 0.F) {
                const float length =
                    std::copysign(std::max(std::abs(stem), stem_min), stem);
                const auto tip = add(centre, scale(normal, length));
                overlay_ribbon(rings, centre, tip, eye,
                               world_per_pixel_at(centre) * 1.1F,
                               world_per_pixel_at(tip) * 1.1F, tint, 0.95F);
            }
            const bool shown_tube_subtract =
                sculpt_invert != ((SDL_GetModState() & KMOD_CTRL) != 0);
            // Preview the exact pending round cone, including its caps. It
            // remains visible as a sphere when the follower catches up, and
            // uses the writer's pressure floor and spatial taper limit.
            if (sculpt_tool == SculptTool::tube) {
                const auto ghost_target =
                    tube_following ? tube_target : *reticle_hit;
                const float sizing = tube_sizing_pressure(
                    tube_following ? tube_pressure : pressure);
                const float radius = sculpt->tube_radius(
                    ghost_target, sculpt_brush.radius, sizing);
                const auto tip =
                    tube_following ? sculpt->tube_tip() : std::nullopt;
                const auto from = tip ? tip->first : ghost_target;
                const float from_radius = tip ? tip->second : radius;
                const bool subtracting =
                    tube_following ? tube_subtract : shown_tube_subtract;
                overlay_tube_ghost(rings, from, from_radius, ghost_target,
                                   radius, eye,
                                   subtracting ? kDanger : kAccent);
                if (tip)
                    overlay_ribbon(rings, from, ghost_target, eye,
                                   world_per_pixel_at(from) * 0.8F,
                                   world_per_pixel_at(ghost_target) * 0.8F,
                                   subtracting ? kDanger : kAccent, 0.7F);
            }
            glUseProgram(overlay_pipe);
            set_camera(overlay_pipe);
            glBindVertexArray(overlay_vao);
            glBindBuffer(GL_ARRAY_BUFFER, overlay_vbo);
            glBufferData(
                GL_ARRAY_BUFFER,
                static_cast<GLsizeiptr>(rings.size() * sizeof(OverlayVertex)),
                rings.data(), GL_STREAM_DRAW);
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDisable(GL_DEPTH_TEST);
            glDepthMask(GL_FALSE);
            if (!clean_frame())
                glDrawArrays(GL_TRIANGLES, 0,
                             static_cast<GLsizei>(rings.size()));
            glDepthMask(GL_TRUE);
            glEnable(GL_DEPTH_TEST);
            glDisable(GL_BLEND);
        }
        // The active mirror planes, through the symmetry frame's origin (the
        // object's origin), sized to the object. A faint fill drawn with depth
        // so it cuts through the clay where the mirror is, and an outline and
        // centre cross drawn over everything.
        {
            const bool on_surface = surface_mode && surface;
            const auto &brush_frame = on_surface ? surface_brush.symmetry_frame
                                                 : sculpt_brush.symmetry_frame;
            const bool mirror[3]{on_surface ? surface_brush.symmetry_x
                                            : sculpt_brush.symmetry_x,
                                 on_surface ? surface_brush.symmetry_y
                                            : sculpt_brush.symmetry_y,
                                 on_surface ? surface_brush.symmetry_z
                                            : sculpt_brush.symmetry_z};
            if (show_symmetry_plane && !clean_frame() &&
                (mirror[0] || mirror[1] || mirror[2])) {
                if (symmetry_extent_object != sculpt_object ||
                    symmetry_extent_revision != geometry_revision) {
                    const auto shape = object_shape(sculpt_object);
                    const dcc::Vec3 low{shape[2], shape[3], shape[4]};
                    const dcc::Vec3 high{shape[5], shape[6], shape[7]};
                    symmetry_extent =
                        shape[0] > 0.F
                            ? std::max(0.5F * std::sqrt(dot(sub(high, low),
                                                            sub(high, low))),
                                       1e-3F)
                            : 1.F;
                    symmetry_bounds_centre = scale(add(low, high), 0.5F);
                    symmetry_extent_object = sculpt_object;
                    symmetry_extent_revision = geometry_revision;
                }
                const auto plane_origin = brush_frame.origin;
                // Reach past the object even when its origin sits off to
                // one side of it.
                const float half =
                    1.15F * (symmetry_extent +
                             std::sqrt(dot(
                                 sub(symmetry_bounds_centre, plane_origin),
                                 sub(symmetry_bounds_centre, plane_origin))));
                // Stored Y is the shown Z, so it takes Z's colour.
                const Rgb colours[3]{kAxisX, kAxisZ, kAxisY};
                std::vector<OverlayVertex> fill, edges;
                for (int k = 0; k < 3; ++k) {
                    if (!mirror[k])
                        continue;
                    const auto ku = static_cast<std::size_t>((k + 1) % 3);
                    const auto kv = static_cast<std::size_t>((k + 2) % 3);
                    const auto u = scale(brush_frame.axes[ku], half);
                    const auto v = scale(brush_frame.axes[kv], half);
                    const auto tint = colours[static_cast<std::size_t>(k)];
                    const dcc::Vec3 c[4]{sub(sub(plane_origin, u), v),
                                         sub(add(plane_origin, u), v),
                                         add(add(plane_origin, u), v),
                                         add(sub(plane_origin, u), v)};
                    for (const int i : {0, 1, 2, 0, 2, 3})
                        fill.push_back({c[i].x, c[i].y, c[i].z, tint.r, tint.g,
                                        tint.b, 0.12F});
                    const auto edge = [&](dcc::Vec3 a, dcc::Vec3 b,
                                          float alpha) {
                        overlay_ribbon(
                            edges, a, b, eye, world_per_pixel_at(a) * 0.9F,
                            world_per_pixel_at(b) * 0.9F, tint, alpha);
                    };
                    for (int i = 0; i < 4; ++i)
                        edge(c[i], c[(i + 1) % 4], 0.75F);
                    edge(sub(plane_origin, u), add(plane_origin, u), 0.45F);
                    edge(sub(plane_origin, v), add(plane_origin, v), 0.45F);
                }
                glUseProgram(overlay_pipe);
                set_camera(overlay_pipe);
                glBindVertexArray(overlay_vao);
                glBindBuffer(GL_ARRAY_BUFFER, overlay_vbo);
                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                glDepthMask(GL_FALSE);
                glDisable(GL_CULL_FACE);
                glBufferData(GL_ARRAY_BUFFER,
                             static_cast<GLsizeiptr>(fill.size() *
                                                     sizeof(OverlayVertex)),
                             fill.data(), GL_STREAM_DRAW);
                glDrawArrays(GL_TRIANGLES, 0,
                             static_cast<GLsizei>(fill.size()));
                glDisable(GL_DEPTH_TEST);
                glBufferData(GL_ARRAY_BUFFER,
                             static_cast<GLsizeiptr>(edges.size() *
                                                     sizeof(OverlayVertex)),
                             edges.data(), GL_STREAM_DRAW);
                glDrawArrays(GL_TRIANGLES, 0,
                             static_cast<GLsizei>(edges.size()));
                glEnable(GL_DEPTH_TEST);
                glDepthMask(GL_TRUE);
                glDisable(GL_BLEND);
            }
        }
        // A line or spline being placed: the path it will lay, and a handle on
        // every control it was given. Drawn whether or not the pointer is over
        // the surface just now -- the path exists until it is laid or
        // cancelled, and a preview that blinked out whenever the cursor
        // crossed open space would read as having lost it.
        if (stroke_path_open && !stroke_controls.empty()) {
            auto controls = stroke_controls;
            if (stroke_preview) {
                // A line's far point is wherever the pointer is; a spline's is
                // one it has not committed to yet, shown past the ones it has.
                if (sculpt_stroke_mode == SculptStroke::line)
                    controls.resize(1);
                controls.push_back(*stroke_preview);
            }
            std::vector<OverlayVertex> path_marks;
            const auto path = dcc::stroke_path_samples(
                controls, sculpt_brush.radius * 0.25F,
                sculpt_stroke_mode == SculptStroke::spline);
            for (std::size_t i = 1; i < path.size(); ++i)
                overlay_ribbon(path_marks, path[i - 1], path[i], eye,
                               world_per_pixel_at(path[i - 1]) * 1.6F,
                               world_per_pixel_at(path[i]) * 1.6F,
                               sculpt_brush_tint(sculpt_brush.mode), 0.85F);
            // The controls themselves, screen-facing, so a spline shows what
            // each click put down and what Backspace would take back.
            dcc::Vec3 right{}, up{};
            camera_basis(right, up);
            for (const auto &control : stroke_controls) {
                const float pixel = world_per_pixel_at(control);
                const auto across = scale(right, pixel * 4.F);
                const auto raise = scale(up, pixel * 4.F);
                overlay_ribbon(path_marks, sub(control, across),
                               add(control, across), eye, pixel * 1.6F,
                               pixel * 1.6F, kAccent, 0.95F);
                overlay_ribbon(path_marks, sub(control, raise),
                               add(control, raise), eye, pixel * 1.6F,
                               pixel * 1.6F, kAccent, 0.95F);
            }
            if (!path_marks.empty()) {
                glUseProgram(overlay_pipe);
                set_camera(overlay_pipe);
                glBindVertexArray(overlay_vao);
                glBindBuffer(GL_ARRAY_BUFFER, overlay_vbo);
                glBufferData(GL_ARRAY_BUFFER,
                             static_cast<GLsizeiptr>(path_marks.size() *
                                                     sizeof(OverlayVertex)),
                             path_marks.data(), GL_STREAM_DRAW);
                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                glDisable(GL_DEPTH_TEST);
                glDepthMask(GL_FALSE);
                glDrawArrays(GL_TRIANGLES, 0,
                             static_cast<GLsizei>(path_marks.size()));
                glDepthMask(GL_TRUE);
                glEnable(GL_DEPTH_TEST);
                glDisable(GL_BLEND);
            }
        }
    }
    std::vector<OverlayVertex> overlay;
    if (sculpt_on && surface_mode && surface &&
        (surface_brush.mode == dcc::SurfaceBrushMode::pose ||
         pose_xf != PoseXf::none) &&
        surface->pose_vertex_count() > 0) {
        if (const auto pose_pivot = surface->pose_centroid()) {
            // The shown, Z-up, axes in their colours; pose_axis is stored.
            const dcc::Vec3 axes[3]{shown_axis_direction(0),
                                    shown_axis_direction(1),
                                    shown_axis_direction(2)};
            const Rgb colours[3]{kAxisX, kAxisY, kAxisZ};
            const float pixel = world_per_pixel_at(*pose_pivot);
            const float arm = pixel * 64.F;
            for (int a = 0; a < 3; ++a) {
                const bool active =
                    pose_axis == stored_axis(a) && pose_xf != PoseXf::none;
                const auto end =
                    add(*pose_pivot,
                        scale(axes[static_cast<std::size_t>(a)], arm));
                overlay_line(overlay, *pose_pivot, end,
                             colours[static_cast<std::size_t>(a)],
                             active ? 1.F : 0.9F);
                dcc::Vec3 tick = cross(axes[static_cast<std::size_t>(a)],
                                       normalize(orbit_offset()));
                if (dot(tick, tick) < 1e-6F)
                    tick = {0, 1, 0};
                tick = scale(normalize(tick), pixel * (active ? 7.F : 5.F));
                overlay_line(overlay, sub(end, tick), add(end, tick),
                             colours[static_cast<std::size_t>(a)], 1.F);
            }
            const float ring = arm * 0.68F;
            for (int a = 0; a < 3; ++a) {
                const auto normal = axes[static_cast<std::size_t>(a)];
                const dcc::Vec3 u = a == 0   ? dcc::Vec3{0, 1, 0}
                                    : a == 1 ? dcc::Vec3{1, 0, 0}
                                             : dcc::Vec3{1, 0, 0};
                const auto v = normalize(cross(normal, u));
                for (int i = 0; i < 48; ++i) {
                    const float a0 = 6.2831853F * static_cast<float>(i) / 48.F;
                    const float a1 =
                        6.2831853F * static_cast<float>(i + 1) / 48.F;
                    const auto p0 =
                        add(*pose_pivot, add(scale(u, ring * std::cos(a0)),
                                             scale(v, ring * std::sin(a0))));
                    const auto p1 =
                        add(*pose_pivot, add(scale(u, ring * std::cos(a1)),
                                             scale(v, ring * std::sin(a1))));
                    const bool active =
                        pose_xf == PoseXf::rotate && pose_axis == a;
                    overlay_line(overlay, p0, p1,
                                 colours[static_cast<std::size_t>(a)],
                                 active ? 0.95F : 0.28F);
                }
            }
            dcc::Vec3 right{}, up{};
            camera_basis(right, up);
            const float half = pixel * 6.F;
            overlay_line(overlay, sub(*pose_pivot, scale(right, half)),
                         add(*pose_pivot, scale(right, half)), kAccent, 1.F);
            overlay_line(overlay, sub(*pose_pivot, scale(up, half)),
                         add(*pose_pivot, scale(up, half)), kAccent, 1.F);
        }
        // Bend, twist and warp work along a length: show it, base to tip,
        // with a bar across the base, where the deformation starts.
        if (const auto frame = surface->pose_frame();
            frame && (pose_xf == PoseXf::bend || pose_xf == PoseXf::twist ||
                      pose_xf == PoseXf::warp)) {
            overlay_line(overlay, frame->base,
                         add(frame->base, scale(frame->axis, frame->length)),
                         kAccent, 0.9F);
            dcc::Vec3 across = cross(frame->axis, normalize(orbit_offset()));
            if (dot(across, across) < 1e-6F)
                across = {1, 0, 0};
            across = scale(normalize(across),
                           world_per_pixel_at(frame->base) * 10.F);
            overlay_line(overlay, sub(frame->base, across),
                         add(frame->base, across), kAccent, 1.F);
        }
    }
    const bool have_cursor = locals.have_cursor =
        cursor >= 0 && cursor < object_count();
    const auto cursor_index = locals.cursor_index =
        static_cast<std::size_t>(std::max(cursor, 0));
    if (have_cursor && ((sculpt_on && !surface_mode && show_voxel_size) ||
                        show_remesh_guide)) {
        const bool active_voxels =
            sculpt_on && !surface_mode && sculpt && !show_remesh_guide;
        const float guide_voxel = active_voxels ? sculpt->volume().voxel_size()
                                                : active_remesh_voxel();
        if (models_dirty)
            rebuild_models();
        dcc::Vec3 guide_lo{}, guide_hi{};
        const Mat4 *model = nullptr;
        Mat4 guide_frame_model;
        bool has_bounds = false;
        if (sculpt_on && surface_mode && surface) {
            if (const auto bounds = surface->surface().bounds()) {
                guide_lo = bounds->first;
                guide_hi = bounds->second;
                has_bounds = true;
            }
        } else if (sculpt_on && sculpt) {
            if (const auto cells = sculpt->volume().cell_bounds()) {
                const float voxel = sculpt->volume().voxel_size();
                const auto cell = [&](std::int32_t index, float nudge) {
                    return (static_cast<float>(index) + nudge) * voxel;
                };
                const auto &low = cells->first;
                const auto &high = cells->second;
                guide_lo = {cell(low.x, 0.F), cell(low.y, 0.F),
                            cell(low.z, 0.F)};
                guide_hi = {cell(high.x, 1.F), cell(high.y, 1.F),
                            cell(high.z, 1.F)};
                // The cells are in the grid's frame.
                guide_frame_model = frame_matrix(sculpt->frame());
                model = &guide_frame_model;
                has_bounds = true;
            }
        } else if (!sculpt_on && object_frames[cursor_index].has_bounds) {
            guide_lo = object_frames[cursor_index].lo;
            guide_hi = object_frames[cursor_index].hi;
            model = &render_models[cursor_index];
            has_bounds = true;
        }
        if (has_bounds) {
            const auto extent = sub(guide_hi, guide_lo);
            const float dims[3]{extent.x, extent.y, extent.z};
            const auto cost = dcc::estimate_remesh(dims, guide_voxel);
            if (cost.valid) {
                const Rgb cell_ink =
                    active_voxels
                        ? kAccent
                        : remesh_advice_ink(remesh_advice_for(extent));
                overlay_box(overlay, guide_lo, guide_hi, kFgSecondary, 0.7F,
                            model);
                // Eight inward-facing sample voxels make the chosen size
                // legible without filling the viewport with an entire voxel
                // lattice.
                for (int corner = 0; corner < 8; ++corner) {
                    dcc::Vec3 cell_lo{}, cell_hi{};
                    float *lows[3]{&cell_lo.x, &cell_lo.y, &cell_lo.z};
                    float *highs[3]{&cell_hi.x, &cell_hi.y, &cell_hi.z};
                    const float min_axis[3]{guide_lo.x, guide_lo.y,
                                            guide_lo.z};
                    const float max_axis[3]{guide_hi.x, guide_hi.y,
                                            guide_hi.z};
                    for (int axis = 0; axis < 3; ++axis) {
                        const float edge = std::min(
                            guide_voxel, max_axis[axis] - min_axis[axis]);
                        *lows[axis] = (corner & (1 << axis))
                                          ? max_axis[axis] - edge
                                          : min_axis[axis];
                        *highs[axis] = *lows[axis] + edge;
                    }
                    overlay_box(overlay, cell_lo, cell_hi, cell_ink, 1.F,
                                model);
                }
                // One mid-plane per axis; if a direction exceeds 129 lines,
                // omit that whole direction so a partial grid cannot imply
                // false spacing.
                const float min_axis[3]{guide_lo.x, guide_lo.y, guide_lo.z};
                const float max_axis[3]{guide_hi.x, guide_hi.y, guide_hi.z};
                for (int fixed = 0; fixed < 3; ++fixed) {
                    const int a = (fixed + 1) % 3, b = (fixed + 2) % 3;
                    for (const auto &[step_axis, span_axis] :
                         {std::pair{a, b}, std::pair{b, a}}) {
                        const double count =
                            std::floor(
                                (max_axis[step_axis] - min_axis[step_axis]) /
                                static_cast<double>(guide_voxel)) +
                            1.0;
                        if (count > 129.0)
                            continue;
                        for (int i = 0; i < static_cast<int>(count); ++i) {
                            float p[3]{(guide_lo.x + guide_hi.x) * 0.5F,
                                       (guide_lo.y + guide_hi.y) * 0.5F,
                                       (guide_lo.z + guide_hi.z) * 0.5F};
                            p[step_axis] = min_axis[step_axis] +
                                           static_cast<float>(i) * guide_voxel;
                            p[span_axis] = min_axis[span_axis];
                            dcc::Vec3 start{p[0], p[1], p[2]};
                            p[span_axis] = max_axis[span_axis];
                            dcc::Vec3 end{p[0], p[1], p[2]};
                            if (model) {
                                start = mat4_point(*model, start);
                                end = mat4_point(*model, end);
                            }
                            overlay_line(overlay, start, end, kMuted, 0.3F);
                        }
                    }
                }
            }
        }
    }
    if (have_cursor && (show_bounds || xf != Xf::none)) {
        if (models_dirty)
            rebuild_models();
        const auto &frame = object_frames[cursor_index];
        const auto &model = render_models[cursor_index];
        if (xf == Xf::none) {
            if (frame.has_bounds)
                overlay_box(overlay, frame.lo, frame.hi, kAccent, 0.6F,
                            &model);
        } else if (xf != Xf::scale) {
            // Scale draws its own boxes, coloured by the change. Otherwise
            // every moving object shows where it is now over a faint cage of
            // where it began, to measure against.
            for (const auto &moving : xf_targets) {
                const auto i = static_cast<std::size_t>(moving.index);
                const auto &bounds = object_frames[i];
                if (!bounds.has_bounds)
                    continue;
                overlay_box(overlay, bounds.lo, bounds.hi, kAccent, 0.95F,
                            &render_models[i]);
                const auto rest = xf_rest_model(moving);
                overlay_box(overlay, bounds.lo, bounds.hi, kMuted, 0.35F,
                            &rest);
            }
        }
    }
    // The retopo mesh over its high-poly: its front-facing faces over the
    // surface, so a quad spanning a curve is not cut up by the bulge under
    // it.
    if (retopo.on && retopo.reference >= 0 &&
        static_cast<std::size_t>(retopo.reference) < render_models.size()) {
        std::vector<OverlayVertex> retopo_tris;
        append_retopo_overlay(
            retopo_tris,
            render_models[static_cast<std::size_t>(retopo.reference)], eye);
        if (!retopo_tris.empty()) {
            glUseProgram(overlay_pipe);
            set_camera(overlay_pipe);
            glUniform1i(glGetUniformLocation(overlay_pipe, "uv_pass"), 0);
            glBindVertexArray(overlay_vao);
            glBindBuffer(GL_ARRAY_BUFFER, overlay_vbo);
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            // Front-facing only, chosen per face; see append_retopo_overlay.
            glDisable(GL_DEPTH_TEST);
            glDepthMask(GL_FALSE);
            glBufferData(GL_ARRAY_BUFFER,
                         static_cast<GLsizeiptr>(retopo_tris.size() *
                                                 sizeof(OverlayVertex)),
                         retopo_tris.data(), GL_STREAM_DRAW);
            glDrawArrays(GL_TRIANGLES, 0,
                         static_cast<GLsizei>(retopo_tris.size()));
            glEnable(GL_DEPTH_TEST);
            glDepthMask(GL_TRUE);
            glDisable(GL_BLEND);
        }
    }
    std::vector<OverlayVertex> fixtures;
    append_fixture_gizmos(fixtures);
    append_transform_gizmo(fixtures);
    append_xf_handles(fixtures);
    append_mesh_selection(overlay);
    if (clean_frame()) {
        overlay.clear();
        fixtures.clear();
    }
    if (!overlay.empty() || !fixtures.empty()) {
        glUseProgram(overlay_pipe);
        set_camera(overlay_pipe);
        glBindVertexArray(overlay_vao);
        glBindBuffer(GL_ARRAY_BUFFER, overlay_vbo);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDepthMask(GL_FALSE);
        glDisable(GL_DEPTH_TEST);
        if (!overlay.empty()) {
            glBufferData(GL_ARRAY_BUFFER,
                         static_cast<GLsizeiptr>(overlay.size() *
                                                 sizeof(OverlayVertex)),
                         overlay.data(), GL_STREAM_DRAW);
            glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(overlay.size()));
        }
        // Light rings are filled bands. The line pass above would connect the
        // corners of each band and the circle would look crinkled.
        if (!fixtures.empty()) {
            glBufferData(GL_ARRAY_BUFFER,
                         static_cast<GLsizeiptr>(fixtures.size() *
                                                 sizeof(OverlayVertex)),
                         fixtures.data(), GL_STREAM_DRAW);
            glDrawArrays(GL_TRIANGLES, 0,
                         static_cast<GLsizei>(fixtures.size()));
        }
        glEnable(GL_DEPTH_TEST);
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);
    }
    scene_marks.mark(6);
    scene_marks.finish();
}

namespace {

// Fixture lines are drawn Blender-thin: a one-pixel core with a pixel of
// feather either side that fades to nothing, so they stay smooth without
// relying on multisampling. Widths are in pixels at each point's depth.
// Half the solid width of a marker line and the fade past it, in pixels;
// set from the theme each time the markers are built.
float kFixtureCore = 0.6F;
float kFixtureFeather = 0.9F;

void push_fixture_vertex(std::vector<OverlayVertex> &out, dcc::Vec3 p,
                         Rgb tint, float alpha) {
    out.push_back({p.x, p.y, p.z, tint.r, tint.g, tint.b, alpha});
}

// A polyline in which every point takes a single offset, shared by the
// segments on both sides of it, so the joints of a circle neither gap nor
// overlap -- separate ribbons per segment read as a crinkled loop.
template <class PixelAt>
void fixture_strip(std::vector<OverlayVertex> &out,
                   const std::vector<dcc::Vec3> &points, bool closed,
                   dcc::Vec3 eye, const PixelAt &pixel_at, Rgb tint,
                   float alpha, float core = kFixtureCore,
                   float feather = kFixtureFeather) {
    const std::size_t n = points.size();
    if (n < 2)
        return;
    std::vector<dcc::Vec3> side(n);
    for (std::size_t i = 0; i < n; ++i) {
        const auto &prev =
            points[closed ? (i + n - 1) % n : (i == 0 ? 0 : i - 1)];
        const auto &next =
            points[closed ? (i + 1) % n : std::min(i + 1, n - 1)];
        auto s = cross(sub(next, prev), sub(eye, points[i]));
        float length = std::sqrt(dot(s, s));
        if (!(length > 1e-12F)) {
            s = cross(sub(next, prev), dcc::Vec3{0.F, 1.F, 0.F});
            length = std::sqrt(dot(s, s));
        }
        side[i] = length > 1e-12F ? scale(s, pixel_at(points[i]) / length)
                                  : dcc::Vec3{};
    }
    const float rim = core + feather;
    const std::size_t segments = closed ? n : n - 1;
    for (std::size_t i = 0; i < segments; ++i) {
        const std::size_t j = (i + 1) % n;
        const auto a = points[i], b = points[j];
        const auto sa = side[i], sb = side[j];
        // Three bands across the line: fade in, solid core, fade out.
        const float offsets[4] = {-rim, -core, core, rim};
        const float alphas[4] = {0.F, alpha, alpha, 0.F};
        for (int band = 0; band < 3; ++band) {
            const auto a0 = add(a, scale(sa, offsets[band]));
            const auto a1 = add(a, scale(sa, offsets[band + 1]));
            const auto b0 = add(b, scale(sb, offsets[band]));
            const auto b1 = add(b, scale(sb, offsets[band + 1]));
            const float lo = alphas[band], hi = alphas[band + 1];
            push_fixture_vertex(out, a0, tint, lo);
            push_fixture_vertex(out, a1, tint, hi);
            push_fixture_vertex(out, b1, tint, hi);
            push_fixture_vertex(out, a0, tint, lo);
            push_fixture_vertex(out, b1, tint, hi);
            push_fixture_vertex(out, b0, tint, lo);
        }
    }
}

std::vector<dcc::Vec3> fixture_circle(dcc::Vec3 center, dcc::Vec3 u,
                                      dcc::Vec3 v, float radius, int steps) {
    std::vector<dcc::Vec3> points(static_cast<std::size_t>(steps));
    for (int i = 0; i < steps; ++i) {
        const float a =
            6.2831853F * static_cast<float>(i) / static_cast<float>(steps);
        points[static_cast<std::size_t>(i)] =
            add(center, add(scale(u, std::cos(a) * radius),
                            scale(v, std::sin(a) * radius)));
    }
    return points;
}

// A filled, screen-facing dot with the same feathered edge as the lines.
void fixture_disc(std::vector<OverlayVertex> &out, dcc::Vec3 center,
                  dcc::Vec3 u, dcc::Vec3 v, float radius, float pixel,
                  Rgb tint, float alpha) {
    constexpr int steps = 32;
    const auto inner = fixture_circle(center, u, v, radius, steps);
    const auto outer =
        fixture_circle(center, u, v, radius + pixel * kFixtureFeather, steps);
    for (int i = 0; i < steps; ++i) {
        const auto k = static_cast<std::size_t>(i);
        const auto next = static_cast<std::size_t>((i + 1) % steps);
        push_fixture_vertex(out, center, tint, alpha);
        push_fixture_vertex(out, inner[k], tint, alpha);
        push_fixture_vertex(out, inner[next], tint, alpha);
        push_fixture_vertex(out, inner[k], tint, alpha);
        push_fixture_vertex(out, outer[k], tint, 0.F);
        push_fixture_vertex(out, outer[next], tint, 0.F);
        push_fixture_vertex(out, inner[k], tint, alpha);
        push_fixture_vertex(out, outer[next], tint, 0.F);
        push_fixture_vertex(out, inner[next], tint, alpha);
    }
}

} // namespace

// Lights and cameras drawn the way Blender draws them: thin neutral lines
// that turn the selected-mesh orange when selected. Light markers are a
// fixed size on screen; the camera is drawn at scene scale so its frame
// shows where it sits among the objects.
void Viewport::append_fixture_gizmos(std::vector<OverlayVertex> &overlay) {
    if (scene.lights.empty() && scene.cameras.empty())
        return;
    if (models_dirty)
        rebuild_models();
    if (object_model.size() != scene.objects.size())
        return;
    const auto eye = add(target, orbit_offset());
    dcc::Vec3 view_right{}, view_up{};
    camera_basis(view_right, view_up);
    const auto &look = theme.fixtures;
    kFixtureCore = look.line_width;
    kFixtureFeather = look.line_soft;
    const Rgb kFixture = look.line;
    const auto pixel_at = [&](dcc::Vec3 p) { return world_per_pixel_at(p); };
    const auto mark = [&](dcc::Vec3 a, dcc::Vec3 b, Rgb tint, float alpha) {
        fixture_strip(overlay, {a, b}, false, eye, pixel_at, tint, alpha);
    };
    const auto ring = [&](dcc::Vec3 center, dcc::Vec3 u, dcc::Vec3 v,
                          float radius, Rgb tint, float alpha) {
        fixture_strip(overlay, fixture_circle(center, u, v, radius, 64), true,
                      eye, pixel_at, tint, alpha);
    };
    const auto dashed_ring = [&](dcc::Vec3 center, dcc::Vec3 u, dcc::Vec3 v,
                                 float radius, Rgb tint, float alpha) {
        const auto points = fixture_circle(center, u, v, radius, 64);
        for (std::size_t k = 0; k < points.size(); k += 4)
            fixture_strip(overlay,
                          {points[k], points[(k + 1) % points.size()],
                           points[(k + 2) % points.size()]},
                          false, eye, pixel_at, tint, alpha);
    };
    // Dashes a fixed number of pixels long wherever they fall along the line.
    const auto dashed = [&](dcc::Vec3 a, dcc::Vec3 b, Rgb tint, float alpha) {
        const auto span = sub(b, a);
        const float length = std::sqrt(dot(span, span));
        if (length < 1.0e-6F)
            return;
        const auto along = scale(span, 1.F / length);
        float t = 0.F;
        for (int guard = 0; guard < 1024 && t < length; ++guard) {
            const auto from = add(a, scale(along, t));
            const float dash = world_per_pixel_at(from) * look.dash;
            if (dash <= 0.F)
                return;
            mark(from, add(a, scale(along, std::min(t + dash, length))), tint,
                 alpha);
            t += 2.F * dash;
        }
    };
    std::size_t lights = 0;
    std::size_t cameras = 0;
    for (std::size_t i = 0; i < scene.objects.size(); ++i) {
        const auto &object = scene.objects[i];
        const bool is_light = object.type == dcc::PreviewObjectType::light;
        const bool is_camera = object.type == dcc::PreviewObjectType::camera;
        if (!is_light && !is_camera)
            continue;
        const bool hidden =
            (sculpt_on && sculpt_isolate) ||
            dcc::preview_object_hidden(scene.objects, static_cast<int>(i),
                                       false, object_deleted);
        const bool selected = static_cast<int>(i) == cursor ||
                              selected_objects.contains(static_cast<int>(i));
        const Rgb line = selected ? kSelection : kFixture;
        const float alpha =
            selected ? look.selected_opacity : look.line_opacity;
        if (is_light) {
            if (lights >= scene.lights.size())
                continue;
            const auto &bulb = scene.lights[lights++];
            if (hidden)
                continue;
            const auto origin = mat4_point(object_model[i], bulb.position);
            const float pixel = world_per_pixel_at(origin);
            // The centre carries the light's own colour, scaled into display
            // range so an HDR colour still reads as its hue.
            const float peak =
                std::max({bulb.color.x, bulb.color.y, bulb.color.z, 1.F});
            const Rgb glow =
                (bulb.color.x + bulb.color.y + bulb.color.z) < 0.2F
                    ? Rgb{1.F, 0.86F, 0.4F}
                    : Rgb{bulb.color.x / peak, bulb.color.y / peak,
                          bulb.color.z / peak};
            const float inner = pixel * look.inner_ring;
            const float outer = pixel * look.outer_ring;
            if (look.dot > 0.F)
                fixture_disc(overlay, origin, view_right, view_up,
                             pixel * look.dot, pixel, glow, 1.F);
            ring(origin, view_right, view_up, inner, line, alpha);
            dashed_ring(origin, view_right, view_up, outer, line, alpha);
            // Dashed drop to the ground plane (y = 0 in this Y-up viewport),
            // so a light floating in space still shows where it stands.
            const dcc::Vec3 ground{origin.x, 0.F, origin.z};
            const float drop = std::fabs(origin.y);
            if (drop > outer) {
                const dcc::Vec3 down{0.F, origin.y > 0.F ? -1.F : 1.F, 0.F};
                dashed(add(origin, scale(down, outer)), ground, line,
                       alpha * look.drop_opacity);
                const float ground_pixel = world_per_pixel_at(ground);
                fixture_disc(overlay, ground, view_right, view_up,
                             ground_pixel * 2.F, ground_pixel, line,
                             alpha * look.drop_opacity);
            }
            if (bulb.type == dcc::PreviewLightType::point)
                continue;
            auto direction = mat4_vector(object_model[i], bulb.direction);
            if (dot(direction, direction) < 1.0e-8F)
                direction = {0.F, -1.F, 0.F};
            direction = normalize(direction);
            if (bulb.type == dcc::PreviewLightType::area) {
                // Blender's panel: its outline, a square or rectangle or an
                // ellipse, sized by the object, and a line the way it faces.
                dcc::Vec3 axis = bulb.axis;
                axis = sub(axis,
                           scale(bulb.direction, dot(axis, bulb.direction)));
                if (dot(axis, axis) < 1.0e-8F)
                    axis = std::fabs(bulb.direction.y) < 0.9F
                               ? cross(bulb.direction, dcc::Vec3{0, 1, 0})
                               : cross(bulb.direction, dcc::Vec3{1, 0, 0});
                axis = normalize(axis);
                const auto across = cross(bulb.direction, axis);
                const auto half_u = mat4_vector(
                    object_model[i],
                    scale(axis, dcc::area_light_width(bulb) * .5F));
                const auto half_v = mat4_vector(
                    object_model[i],
                    scale(across, dcc::area_light_height(bulb) * .5F));
                const bool round = bulb.shape == dcc::AreaShape::disk ||
                                   bulb.shape == dcc::AreaShape::ellipse;
                constexpr int kSides = 32;
                const auto rim = [&](int k) {
                    if (!round) {
                        const float a = (k & 2) != 0 ? -1.F : 1.F;
                        const float b = ((k + 1) & 2) != 0 ? -1.F : 1.F;
                        return add(origin,
                                   add(scale(half_u, a), scale(half_v, b)));
                    }
                    const float t = 6.2831853F * static_cast<float>(k) /
                                    static_cast<float>(kSides);
                    return add(origin, add(scale(half_u, std::cos(t)),
                                           scale(half_v, std::sin(t))));
                };
                const int sides = round ? kSides : 4;
                for (int k = 0; k < sides; ++k)
                    mark(rim(k), rim(k + 1), line, alpha);
                const float reach =
                    std::max({std::sqrt(dot(half_u, half_u)),
                              std::sqrt(dot(half_v, half_v)), pixel * 24.F});
                dashed(origin, add(origin, scale(direction, reach)), line,
                       alpha);
                continue;
            }
            if (bulb.type == dcc::PreviewLightType::directional) {
                for (int k = 0; k < 8; ++k) {
                    const float a = 0.785398F * static_cast<float>(k);
                    const auto ray = add(scale(view_right, std::cos(a)),
                                         scale(view_up, std::sin(a)));
                    mark(add(origin, scale(ray, pixel * 16.F * look.sun_rays)),
                         add(origin, scale(ray, pixel * 21.F * look.sun_rays)),
                         line, alpha);
                }
                mark(add(origin, scale(direction, outer)),
                     add(origin,
                         scale(direction, pixel * look.direction_length)),
                     line, alpha);
                continue;
            }
            // Spot: the cone out to its outer angle, with the soft edge
            // dashed.
            dcc::Vec3 side = cross(direction, view_up);
            if (dot(side, side) < 1.0e-8F)
                side = cross(direction, view_right);
            side = normalize(side);
            const auto bitangent = normalize(cross(direction, side));
            const float reach = pixel * look.spot_reach;
            const auto base = add(origin, scale(direction, reach));
            const auto cone_radius = [&](float cosine) {
                return reach *
                       std::tan(std::acos(std::clamp(cosine, 0.05F, 1.F)));
            };
            const float radius =
                std::max(cone_radius(bulb.outer_cos), pixel * 4.F);
            ring(base, side, bitangent, radius, line, alpha);
            if (bulb.inner_cos > bulb.outer_cos + 1.0e-4F)
                dashed_ring(base, side, bitangent, cone_radius(bulb.inner_cos),
                            line, alpha * 0.7F);
            for (const auto &rim :
                 {side, scale(side, -1.F), bitangent, scale(bitangent, -1.F)})
                mark(add(origin, scale(direction, outer)),
                     add(base, scale(rim, radius)), line, alpha * 0.8F);
        } else if (cameras < scene.cameras.size()) {
            const auto &shot = scene.cameras[cameras++];
            // Looking through it: the frame is the screen edge, nothing to
            // draw.
            if (hidden || static_cast<int>(i) == camera_view_object)
                continue;
            const auto origin = mat4_point(object_model[i], shot.position);
            const float pixel = world_per_pixel_at(origin);
            auto direction = mat4_vector(object_model[i], shot.direction);
            if (dot(direction, direction) < 1.0e-8F)
                direction = {0.F, 0.F, -1.F};
            direction = normalize(direction);
            auto cam_up = mat4_vector(object_model[i], shot.up);
            if (dot(cam_up, cam_up) < 1.0e-8F)
                cam_up = view_up;
            dcc::Vec3 cam_right = cross(direction, cam_up);
            if (dot(cam_right, cam_right) < 1.0e-8F)
                cam_right = view_right;
            cam_right = normalize(cam_right);
            cam_up = normalize(cross(cam_right, direction));
            int view_w = 1, view_h = 1;
            drawable_size(view_w, view_h);
            const float aspect = static_cast<float>(std::max(view_w, 1)) /
                                 static_cast<float>(std::max(view_h, 1));
            // Blender's display size: a frame that many units wide, pushed out
            // as far as the field of view puts it -- so a long lens draws a
            // long pyramid. Never smaller than a clickable size on screen.
            const float half_w =
                std::max(0.5F * shot.display_size, pixel * 24.F);
            const float half_h = half_w / aspect;
            const float depth =
                shot.orthographic
                    ? half_w * 1.2F
                    : std::min(half_h / std::tan(std::clamp(shot.vertical_fov,
                                                            0.02F, 2.8F) *
                                                 0.5F),
                               half_w * 8.F);
            const auto frame = add(origin, scale(direction, depth));
            const std::vector<dcc::Vec3> corner{
                add(frame,
                    add(scale(cam_right, half_w), scale(cam_up, half_h))),
                add(frame,
                    add(scale(cam_right, -half_w), scale(cam_up, half_h))),
                add(frame,
                    add(scale(cam_right, -half_w), scale(cam_up, -half_h))),
                add(frame,
                    add(scale(cam_right, half_w), scale(cam_up, -half_h))),
            };
            // Straight edges are drawn one by one: a shared offset suits a
            // smooth curve, but at a square corner it pinches the lines
            // meeting there.
            for (std::size_t c = 0; c < corner.size(); ++c) {
                mark(origin, corner[c], line, alpha);
                mark(corner[c], corner[(c + 1) % corner.size()], line, alpha);
            }
            // The filled triangle over the top edge that says which way is up.
            const auto top = add(frame, scale(cam_up, half_h + half_w * 0.1F));
            const std::vector<dcc::Vec3> tri{
                add(top, scale(cam_right, -half_w * 0.7F)),
                add(top, scale(cam_right, half_w * 0.7F)),
                add(top, scale(cam_up, half_w * 0.6F))};
            for (const auto &p : tri)
                push_fixture_vertex(overlay, p, line, alpha);
            for (std::size_t c = 0; c < tri.size(); ++c)
                mark(tri[c], tri[(c + 1) % tri.size()], line, alpha);
        }
    }
}

int Viewport::fixture_under_pointer(float x, float y) {
    if (scene.lights.empty() && scene.cameras.empty())
        return -1;
    if (models_dirty)
        rebuild_models();
    if (object_model.size() != scene.objects.size())
        return -1;
    float best = 28.F;
    int found = -1;
    std::size_t lights = 0;
    std::size_t cameras = 0;
    for (std::size_t i = 0; i < scene.objects.size(); ++i) {
        const auto &object = scene.objects[i];
        const bool is_light = object.type == dcc::PreviewObjectType::light;
        const bool is_camera = object.type == dcc::PreviewObjectType::camera;
        if (!is_light && !is_camera)
            continue;
        const bool hidden =
            (sculpt_on && sculpt_isolate) ||
            dcc::preview_object_hidden(scene.objects, static_cast<int>(i),
                                       false, object_deleted);
        dcc::Vec3 local{};
        bool have = false;
        if (is_light && lights < scene.lights.size()) {
            local = scene.lights[lights++].position;
            have = !hidden;
        } else if (is_camera && cameras < scene.cameras.size()) {
            local = scene.cameras[cameras++].position;
            have = !hidden;
        }
        if (!have)
            continue;
        float sx = 0.F, sy = 0.F;
        const auto world = mat4_point(object_model[i], local);
        if (!project_to_screen(world, sx, sy))
            continue;
        const float gap = std::hypot(sx - x, sy - y);
        if (gap < best) {
            best = gap;
            found = static_cast<int>(i);
        }
    }
    return found;
}

// --- the Move and Rotate gizmos ---------------------------------------------
namespace {

std::string fixed_text(float value, int decimals) {
    // A value that rounds to zero is shown unsigned: "-0.0" reads as a sign
    // error.
    const float unit = std::pow(10.F, static_cast<float>(-decimals));
    if (std::abs(value) < unit * 0.5F)
        value = 0.F;
    char text[32];
    std::snprintf(text, sizeof text, "%.*f", decimals,
                  static_cast<double>(value));
    return text;
}

// Tick spacing in scene units: 1, 2 or 5 times a power of ten, the finest
// that keeps `min_px` between ticks on screen.
float tick_step(float pixels_per_unit, float min_px) {
    if (!(pixels_per_unit > 0.F))
        return 0.F;
    return Viewport::nice_step(min_px / pixels_per_unit);
}

dcc::Vec3 perpendicular(dcc::Vec3 axis) {
    const dcc::Vec3 reference = std::abs(axis.y) < 0.9F
                                    ? dcc::Vec3{0.F, 1.F, 0.F}
                                    : dcc::Vec3{1.F, 0.F, 0.F};
    return normalize(cross(reference, axis));
}

} // namespace

// Filled triangles, drawn with the light and camera markers: the axes the
// gesture works in, Rotate's rings and the angle swept so far, and Move's
// line from where the object was with a tick at every step of distance.
// The readouts go to gizmo_labels for the panels pass to draw.
// The handles xf_handle_at finds, the one under the pointer brighter.
void Viewport::append_xf_handles(std::vector<OverlayVertex> &out) {
    int mx{}, my{}, sx{}, sy{};
    formwright_sdl::mouse_state(&mx, &my);
    scale_mouse(mx, my, sx, sy);
    const auto px = static_cast<float>(sx), py = static_cast<float>(sy);
    if (const auto layout = xf_handle_layout())
        draw_handles(*layout, handle_at(*layout, px, py), out);
    if (const auto layout = stamp_handle_layout())
        draw_handles(*layout,
                     stamp_handle.active
                         ? XfHandle{stamp_handle.op, stamp_handle.axis,
                                    stamp_handle.plane}
                         : handle_at(*layout, px, py),
                     out);
}

namespace {
// Solid handle parts as overlay triangles. The overlay draws without depth,
// so each shape emits only the faces turned toward the eye (a convex
// shape's front faces never overlap), and whole shapes go far to near.
struct HandleInk {
    dcc::Vec3 eye{}, light{};
    float alpha{1.F};
};
void handle_triangle(std::vector<OverlayVertex> &out, dcc::Vec3 a, dcc::Vec3 b,
                     dcc::Vec3 c, Rgb tint, float alpha) {
    for (const auto &p : {a, b, c})
        out.push_back({p.x, p.y, p.z, tint.r, tint.g, tint.b, alpha});
}
// Lit from over the viewer's shoulder, never fully dark.
Rgb handle_shade(Rgb base, dcc::Vec3 normal, const HandleInk &ink) {
    const float lit = 0.55F + 0.45F * std::max(dot(normal, ink.light), 0.F);
    return {base.r * lit, base.g * lit, base.b * lit};
}
void handle_box(std::vector<OverlayVertex> &out, dcc::Vec3 centre,
                const std::array<dcc::Vec3, 3> &axes, float half, Rgb base,
                const HandleInk &ink) {
    for (std::size_t f = 0; f < 3; ++f)
        for (const float side : {-1.F, 1.F}) {
            const auto n = scale(axes[f], side);
            const auto face = add(centre, scale(n, half));
            if (dot(n, sub(ink.eye, face)) <= 0.F)
                continue;
            const auto u = scale(axes[(f + 1) % 3], half);
            const auto v = scale(axes[(f + 2) % 3], half);
            const auto c00 = sub(sub(face, u), v), c10 = sub(add(face, u), v);
            const auto c11 = add(add(face, u), v), c01 = add(sub(face, u), v);
            const auto tint = handle_shade(base, n, ink);
            handle_triangle(out, c00, c10, c11, tint, ink.alpha);
            handle_triangle(out, c00, c11, c01, tint, ink.alpha);
        }
}
void handle_cone(std::vector<OverlayVertex> &out, dcc::Vec3 base_centre,
                 dcc::Vec3 tip, float radius, Rgb base, const HandleInk &ink) {
    const auto axis = sub(tip, base_centre);
    const float length = std::sqrt(dot(axis, axis));
    if (!(length > 0.F))
        return;
    const auto d = scale(axis, 1.F / length);
    const auto u = perpendicular(d);
    const auto v = cross(d, u);
    constexpr int kSides = 20;
    const auto rim = [&](int i) {
        const float t = 6.2831853F * static_cast<float>(i) / kSides;
        return add(base_centre, add(scale(u, std::cos(t) * radius),
                                    scale(v, std::sin(t) * radius)));
    };
    if (dot(scale(d, -1.F), sub(ink.eye, base_centre)) > 0.F) {
        const auto tint = handle_shade(base, scale(d, -1.F), ink);
        for (int i = 0; i < kSides; ++i)
            handle_triangle(out, base_centre, rim(i + 1), rim(i), tint,
                            ink.alpha);
    }
    for (int i = 0; i < kSides; ++i) {
        const auto a = rim(i), b = rim(i + 1);
        const auto mid = scale(add(a, b), 0.5F);
        // The side's normal leans back toward the base by the cone's slope.
        const auto out_dir = normalize(sub(mid, base_centre));
        const auto n =
            normalize(add(scale(out_dir, length), scale(d, radius)));
        if (dot(n, sub(ink.eye, mid)) <= 0.F)
            continue;
        handle_triangle(out, a, b, tip, handle_shade(base, n, ink), ink.alpha);
    }
}
} // namespace

// The handles on a selected object, shaped after 3D-Coat's universal gizmo:
// each part in its axis colour, darkened, and lighter under the pointer.
// Cones move along an
// axis; the cube past each arrow scales that axis and the centre cube all
// three; a square between two axes scales that plane; the ring round the
// centre moves in the view plane; a quarter arc turns about an axis.
void Viewport::draw_handles(const XfHandleLayout &handles, XfHandle hover,
                            std::vector<OverlayVertex> &out) {
    const auto &g = theme.gizmo;
    const auto eye = add(target, orbit_offset());
    const auto pixel_at = [this](dcc::Vec3 p) {
        return std::max(world_per_pixel_at(p), 0.F);
    };
    const auto lit = [&](Xf op, int axis, int plane = -1) {
        return hover.op == op && hover.axis == axis && hover.plane == plane;
    };
    const Rgb tints[3]{g.x, g.y, g.z};
    // An axis's colour (the view colour for the centre parts), darker at
    // rest and lighter under the pointer.
    const auto ink_of = [&](bool on, int axis = -1) {
        const Rgb c =
            axis >= 0 ? tints[static_cast<std::size_t>(axis)] : g.view;
        if (!on)
            return Rgb{c.r * g.handle_dim, c.g * g.handle_dim,
                       c.b * g.handle_dim};
        return Rgb{c.r + (1.F - c.r) * g.handle_lift,
                   c.g + (1.F - c.g) * g.handle_lift,
                   c.b + (1.F - c.b) * g.handle_lift};
    };
    const auto line = [&](const std::vector<dcc::Vec3> &points, bool closed,
                          Rgb tint, float alpha, float width) {
        fixture_strip(out, points, closed, eye, pixel_at, tint, alpha,
                      width * 0.5F, g.ring_soft);
    };
    dcc::Vec3 right{}, up{};
    camera_basis(right, up);
    const auto &p = handles.pivot;
    const auto shapes = xf_handle_shapes(handles);
    HandleInk ink;
    ink.eye = eye;
    ink.light = normalize(add(normalize(sub(eye, p)),
                              add(scale(up, 0.7F), scale(right, -0.4F))));
    // Flat parts first: arcs, shafts, the ring and the planar squares.
    for (int a = 0; a < 3; ++a) {
        const bool on = lit(Xf::rotate, a);
        line(shapes.arcs[static_cast<std::size_t>(a)], false, ink_of(on, a),
             1.F, on ? 5.F : 3.5F);
    }
    for (int a = 0; a < 3; ++a) {
        const auto i = static_cast<std::size_t>(a);
        line({shapes.shaft[i], shapes.cone_base[i]}, false,
             ink_of(lit(Xf::grab, a), a), 1.F, 2.F);
    }
    const float pixel = pixel_at(p);
    const bool free = lit(Xf::grab, -1);
    line(fixture_circle(p, right, up, shapes.ring_px * pixel, 40), true,
         ink_of(free), 1.F, free ? 3.F : 2.F);
    for (int a = 0; a < 3; ++a) {
        const auto &q = shapes.planes[static_cast<std::size_t>(a)];
        const bool on = lit(Xf::scale, -1, a);
        // A plane wears the colour of the axis it leaves, as in Blender.
        const auto tint = ink_of(on, a);
        handle_triangle(out, q[0], q[1], q[2], tint, on ? 0.9F : 0.6F);
        handle_triangle(out, q[0], q[2], q[3], tint, on ? 0.9F : 0.6F);
    }
    // Solid parts, far to near.
    struct Solid {
        float depth;
        std::function<void()> draw;
    };
    std::vector<Solid> solids;
    const auto depth = [&](dcc::Vec3 at) {
        const auto d = sub(at, eye);
        return dot(d, d);
    };
    for (int a = 0; a < 3; ++a) {
        const auto i = static_cast<std::size_t>(a);
        const auto cone_ink = ink_of(lit(Xf::grab, a), a);
        solids.push_back({depth(shapes.cone_base[i]), [&, i, cone_ink] {
                              handle_cone(out, shapes.cone_base[i],
                                          shapes.tip[i], shapes.cone_radius,
                                          cone_ink, ink);
                          }});
        const auto cube_ink = ink_of(lit(Xf::scale, a), a);
        solids.push_back({depth(shapes.cube[i]), [&, i, cube_ink] {
                              handle_box(out, shapes.cube[i],
                                         handles.scale_axes, shapes.cube_half,
                                         cube_ink, ink);
                          }});
    }
    const auto centre_ink = ink_of(lit(Xf::scale, -1));
    solids.push_back({depth(p), [&, centre_ink] {
                          handle_box(out, p, handles.scale_axes,
                                     shapes.centre_half, centre_ink, ink);
                      }});
    std::ranges::sort(solids, [](const Solid &l, const Solid &r) {
        return l.depth > r.depth;
    });
    for (const auto &solid : solids)
        solid.draw();
}

void Viewport::append_transform_gizmo(std::vector<OverlayVertex> &out) {
    gizmo_labels.clear();
    const auto &g = theme.gizmo;
    // Lookdev shows a sample of each while their look is tuned.
    const bool sample =
        lookdev_open &&
        lookdev_element == static_cast<int>(LookdevElement::gizmo) &&
        xf == Xf::none;
    const int which = xf != Xf::none && xf_object >= 0 ? xf_object : cursor;
    if (which < 0 || which >= object_count())
        return;
    if (xf == Xf::none && !sample && !show_bounds)
        return;
    if (models_dirty)
        rebuild_models();
    const auto index = static_cast<std::size_t>(which);
    if (index >= object_model.size() || index >= object_frames.size())
        return;
    const auto &frame = object_frames[index];
    const auto &model = object_model[index];
    // A gesture turns and scales about the median point of all it moves.
    const auto pivot =
        xf != Xf::none ? xf_current_pivot() : mat4_point(model, frame.center);
    const auto eye = add(target, orbit_offset());
    const auto into = normalize(scale(orbit_offset(), -1.F));
    const float pixel = world_per_pixel_at(pivot);
    if (!(pixel > 0.F))
        return;
    const auto pixel_at = [this](dcc::Vec3 p) {
        return std::max(world_per_pixel_at(p), 0.F);
    };
    const Rgb tints[3]{g.x, g.y, g.z};
    // Widths are whole widths in pixels.
    const auto line = [&](const std::vector<dcc::Vec3> &points, bool closed,
                          Rgb tint, float alpha, float width) {
        if (alpha > 0.F && width > 0.F)
            fixture_strip(out, points, closed, eye, pixel_at, tint, alpha,
                          width * 0.5F, g.ring_soft);
    };
    // The world's axes, or the object's own: with no gesture, for Scale
    // (whose axes are always its own) and once an axis key is pressed twice.
    // Either way they are the shown, Z-up, X, Y and Z.
    std::array<dcc::Vec3, 3> axes{shown_axis_direction(0),
                                  shown_axis_direction(1),
                                  shown_axis_direction(2)};
    if (xf == Xf::none || xf == Xf::scale || xf_local)
        axes = shown_frame(model);
    const bool rotating = xf == Xf::rotate || sample;
    const bool moving = xf == Xf::grab || sample;
    if ((xf == Xf::scale || sample) && frame.has_bounds) {
        // Scale: the box as it is now, green while it grows and red while it
        // shrinks, over the box it started as, with the factor at its centre.
        Mat4 rest;
        dcc::Vec3 ratio{1.25F, 1.25F, 1.25F};
        if (sample) {
            // The sample grew a quarter about its centre.
            Mat4 shrunk;
            for (std::size_t a = 0; a < 3; ++a)
                shrunk.m[a * 5] = 0.8F;
            shrunk.m[12] = frame.center.x * 0.2F;
            shrunk.m[13] = frame.center.y * 0.2F;
            shrunk.m[14] = frame.center.z * 0.2F;
            rest = mat4_multiply(model, shrunk);
        } else if (!xf_targets.empty()) {
            // Every target scales by the same factor; read it off the first.
            const auto &first = xf_targets.front();
            const auto &now =
                object_xform[static_cast<std::size_t>(first.index)].scale;
            const auto &was = first.start.scale;
            const auto over = [](float a, float b) {
                return std::abs(b) > 1e-12F ? a / b : 1.F;
            };
            // Shown axes: stored Z is shown Y.
            ratio = {over(now.x, was.x), over(now.z, was.z),
                     over(now.y, was.y)};
        }
        // The axis that changed most says how the object changed.
        int most = 0;
        for (int a = 1; a < 3; ++a) {
            const float r[]{ratio.x, ratio.y, ratio.z};
            const auto change = [&](int i) {
                return std::abs(std::log(std::max(std::abs(r[i]), 1e-6F)));
            };
            if (change(a) > change(most))
                most = a;
        }
        const float factor = most == 0   ? ratio.x
                             : most == 1 ? ratio.y
                                         : ratio.z;
        const Rgb ink = factor > 1.0001F   ? g.grow
                        : factor < 0.9999F ? g.shrink
                                           : g.label;
        const auto box = [&](const ObjectFrame &bounds, const Mat4 &m,
                             Rgb tint, float alpha, float width) {
            std::array<dcc::Vec3, 8> c{};
            for (std::size_t i = 0; i < 8; ++i)
                c[i] = mat4_point(m, {(i & 1U) ? bounds.hi.x : bounds.lo.x,
                                      (i & 2U) ? bounds.hi.y : bounds.lo.y,
                                      (i & 4U) ? bounds.hi.z : bounds.lo.z});
            for (std::size_t i = 0; i < 8; ++i)
                for (const std::size_t bit : {1U, 2U, 4U})
                    if ((i & bit) == 0U)
                        line({c[i], c[i | bit]}, false, tint, alpha, width);
        };
        if (sample) {
            box(frame, rest, g.label, g.rest_opacity, g.rest_width);
            box(frame, model, ink, g.box_opacity, g.box_width);
        } else {
            for (const auto &each : xf_targets) {
                const auto i = static_cast<std::size_t>(each.index);
                if (!object_frames[i].has_bounds)
                    continue;
                box(object_frames[i], xf_rest_model(each), g.label,
                    g.rest_opacity, g.rest_width);
                box(object_frames[i], object_model[i], ink, g.box_opacity,
                    g.box_width);
            }
        }
        float cx{}, cy{};
        if (project_to_screen(pivot, cx, cy)) {
            const float percent = (factor - 1.F) * 100.F;
            std::string change =
                (percent > 0.F ? "+" : "") + fixed_text(percent, 1) + "%";
            if (!sample && xf_axis >= 0)
                change = std::string(1, "XYZ"[xf_axis]) + "  " + change;
            else if (!sample && xf_plane >= 0) {
                std::string both;
                for (int a = 0; a < 3; ++a)
                    if (a != xf_plane)
                        both += "XYZ"[a];
                change = both + "  " + change;
            }
            GizmoLabel label;
            label.x = cx;
            label.y = cy;
            label.dx = 0.F;
            label.dy = 0.F;
            label.text = fixed_text(factor, 3);
            label.sub = std::move(change);
            label.tint = ink;
            label.times = true;
            label.size = g.factor_size;
            gizmo_labels.push_back(std::move(label));
        }
    }
    const int chosen = sample ? 2 : xf_axis;
    // Axis lines through the pivot. A chosen one reaches far past the object
    // as a guide; Rotate shows only that guide, the rings say the rest.
    const float span = std::max(0.25F, frame.radius * 1.35F);
    const float pivot_depth = dot(sub(pivot, eye), into);
    for (std::size_t a = 0; a < 3; ++a) {
        const bool picked = chosen == static_cast<int>(a);
        if (rotating && !picked)
            continue;
        float near_end = -(picked ? span * 24.F : span), far_end = -near_end;
        // Keep both ends in front of the camera, where widths make sense.
        const float along = dot(axes[a], into);
        if (!ortho && std::abs(along) > 1e-6F) {
            const float limit = (pivot_depth * 0.05F - pivot_depth) / along;
            if (along > 0.F)
                near_end = std::max(near_end, limit);
            else
                far_end = std::min(far_end, limit);
        }
        if (far_end <= near_end)
            continue;
        const float alpha = chosen < 0 ? g.axis_opacity
                            : picked   ? 1.F
                                       : g.unchosen_opacity;
        line({add(pivot, scale(axes[a], near_end)),
              add(pivot, scale(axes[a], far_end))},
             false, tints[a], rotating ? alpha * 0.5F : alpha, g.axis_width);
    }
    dcc::Vec3 right{}, up{};
    camera_basis(right, up);
    const auto place_label = [&](dcc::Vec3 anchor, float push_x, float push_y,
                                 std::string text, std::string sub_text,
                                 bool degrees) {
        float sx{}, sy{};
        if (!project_to_screen(anchor, sx, sy))
            return;
        const float length = std::hypot(push_x, push_y);
        GizmoLabel label;
        label.x = sx;
        label.y = sy;
        label.dx = length > 1e-6F ? push_x / length : 1.F;
        label.dy = length > 1e-6F ? push_y / length : 0.F;
        label.text = std::move(text);
        label.sub = std::move(sub_text);
        label.tint = g.label;
        label.degrees = degrees;
        gizmo_labels.push_back(std::move(label));
    };
    if (rotating) {
        const float radius = g.ring_radius * pixel;
        constexpr int kRing = 96;
        for (std::size_t a = 0; a < 3; ++a) {
            const bool picked = chosen == static_cast<int>(a);
            const auto u = perpendicular(axes[a]);
            const auto v = cross(axes[a], u);
            line(fixture_circle(pivot, u, v, radius, kRing), true, tints[a],
                 picked ? g.ring_opacity : g.unchosen_opacity,
                 picked ? g.chosen_width : g.ring_width);
        }
        // Free rotation turns about the view axis: the ring round the rest.
        const float view_radius = radius * 1.18F;
        line(fixture_circle(pivot, right, up, view_radius, kRing), true,
             g.view, chosen < 0 ? g.ring_opacity : g.unchosen_opacity,
             chosen < 0 ? g.chosen_width : g.ring_width);
        const auto turn_axis = sample ? axes[2] : normalize(xf_turn_axis);
        const float turned =
            sample ? 0.6981317F
            : xf_numeric.empty()
                ? xf_angle
                : std::strtof(xf_numeric.c_str(), nullptr) * 0.017453292F;
        const Rgb ink =
            chosen < 0 ? g.view : tints[static_cast<std::size_t>(chosen)];
        const float sweep_radius = chosen < 0 ? view_radius : radius;
        // The turn starts toward where the pointer was pressed, in the
        // ring's plane.
        dcc::Vec3 from{};
        if (!sample) {
            int ax{}, ay{};
            scale_mouse(xf_anchor_x, xf_anchor_y, ax, ay);
            dcc::Vec3 origin{}, direction{};
            pointer_ray(ax, ay, origin, direction);
            const float facing = dot(direction, turn_axis);
            if (std::abs(facing) > 1e-4F) {
                const float t = dot(sub(pivot, origin), turn_axis) / facing;
                from = sub(add(origin, scale(direction, t)), pivot);
            }
        } else {
            from = axes[0];
        }
        from = sub(from, scale(turn_axis, dot(from, turn_axis)));
        from = dot(from, from) > 1e-12F ? normalize(from)
                                        : perpendicular(turn_axis);
        const auto side = cross(turn_axis, from);
        const auto at = [&](float t, float r) {
            return add(pivot, add(scale(from, std::cos(t) * r),
                                  scale(side, std::sin(t) * r)));
        };
        constexpr float kTurn = 6.2831853F;
        const float shown = std::clamp(turned, -kTurn, kTurn);
        if (std::abs(shown) > 1e-4F) {
            const int steps = std::max(
                2, static_cast<int>(std::abs(shown) / kTurn * kRing) + 1);
            for (int i = 0; i < steps; ++i) {
                const float t0 =
                    shown * static_cast<float>(i) / static_cast<float>(steps);
                const float t1 = shown * static_cast<float>(i + 1) /
                                 static_cast<float>(steps);
                for (const auto &p :
                     {pivot, at(t0, sweep_radius), at(t1, sweep_radius)})
                    out.push_back(
                        {p.x, p.y, p.z, ink.r, ink.g, ink.b, g.sweep_opacity});
            }
            // A tick every 15 degrees turned, longer at each quarter turn.
            if (g.tick_length > 0.F) {
                constexpr float kTick = 0.2617994F;
                const float sign = shown < 0.F ? -1.F : 1.F;
                for (int k = 1;
                     static_cast<float>(k) * kTick <= std::abs(shown) + 1e-4F;
                     ++k) {
                    const float t = sign * static_cast<float>(k) * kTick;
                    const float reach =
                        g.tick_length * (k % 6 == 0 ? 1.6F : 1.F) * pixel;
                    line({at(t, sweep_radius), at(t, sweep_radius - reach)},
                         false, ink, g.spoke_opacity, g.tick_width);
                }
            }
        }
        line({pivot, at(0.F, sweep_radius)}, false, ink,
             g.spoke_opacity * 0.55F, g.spoke_width);
        line({pivot, at(shown, sweep_radius)}, false, ink, g.spoke_opacity,
             g.spoke_width);
        // The angle, just outside the ring past the current spoke.
        const float degrees = turned * 57.29578F;
        const auto edge = at(shown, sweep_radius + g.label_gap * pixel);
        float px{}, py{}, ex{}, ey{};
        if (project_to_screen(pivot, px, py) &&
            project_to_screen(edge, ex, ey))
            place_label(edge, ex - px, ey - py,
                        fixed_text(degrees, std::abs(degrees) < 100.F ? 1 : 0),
                        {}, true);
    }
    if (moving) {
        const auto start =
            sample ? sub(pivot, scale(axes[0], 1.75F / metres_per_unit()))
                   : xf_pivot;
        const auto travel = sub(pivot, start);
        const float length = std::sqrt(dot(travel, travel));
        // Ticks and readouts count metres, along the shown axes.
        const float metres = metres_per_unit();
        const auto shown_travel = scale(shown_from_stored(travel), metres);
        const Rgb ink = xf_axis >= 0 && !sample
                            ? tints[static_cast<std::size_t>(xf_axis)]
                            : g.trail;
        // Where the object was: a ring facing the view.
        if (g.start_ring > 0.F)
            line(fixture_circle(start, right, up,
                                g.start_ring * pixel_at(start), 32),
                 true, g.trail, g.start_opacity, 1.2F);
        float sx{}, sy{}, ex{}, ey{};
        const bool on_screen = project_to_screen(start, sx, sy) &&
                               project_to_screen(pivot, ex, ey);
        if (length > 1e-6F) {
            line({start, pivot}, false, ink, g.trail_opacity, g.trail_width);
            const auto dir = scale(travel, 1.F / length);
            const float length_m = length * metres;
            const float step =
                on_screen && g.tick_length > 0.F
                    ? tick_step(std::hypot(ex - sx, ey - sy) / length_m, 9.F)
                    : 0.F;
            if (step > 0.F && length_m / step <= 400.F) {
                for (int k = 1;
                     static_cast<float>(k) * step <= length_m + 1e-5F; ++k) {
                    const float d = static_cast<float>(k) * step;
                    const auto p = add(start, scale(dir, d / metres));
                    auto across = cross(dir, sub(eye, p));
                    if (!(dot(across, across) > 1e-20F))
                        continue;
                    across = normalize(across);
                    // Whole units, and every fifth tick when they are
                    // finer than that, stand out.
                    const bool whole =
                        std::abs(d - std::round(d)) < step * 0.01F ||
                        (step < 1.F && k % 5 == 0);
                    const float half = g.tick_length * (whole ? 1.F : 0.55F) *
                                       0.5F * pixel_at(p);
                    line({sub(p, scale(across, half)),
                          add(p, scale(across, half))},
                         false, ink, g.trail_opacity, g.tick_width);
                }
            }
        }
        if (on_screen) {
            const float push_x = length > 1e-6F ? ex - sx : 1.F;
            const float push_y = length > 1e-6F ? ey - sy : 0.F;
            const float norm = std::max(std::hypot(push_x, push_y), 1e-6F);
            const auto anchor = add(
                pivot, add(scale(right, push_x / norm * g.label_gap * pixel),
                           scale(up, -push_y / norm * g.label_gap * pixel)));
            place_label(anchor, push_x, push_y,
                        fixed_text(length * metres, 3) + " m",
                        "x " + fixed_text(shown_travel.x, 3) + "  y " +
                            fixed_text(shown_travel.y, 3) + "  z " +
                            fixed_text(shown_travel.z, 3),
                        false);
        }
    }
}

// The readouts, each pushed off its anchor along its direction so the
// nearest edge of its plate sits there.
void Viewport::draw_gizmo_labels(std::vector<UiVertex> &ui) {
    const auto &g = theme.gizmo;
    const bool sample =
        lookdev_open &&
        lookdev_element == static_cast<int>(LookdevElement::gizmo);
    if (xf == Xf::none && !sample)
        return;
    for (const auto &label : gizmo_labels) {
        const float size = label.size > 0.F ? label.size : g.label_size;
        const float line_h = static_cast<float>(kFontLine) * size;
        const float sub_size = size * 0.78F;
        const float ring = label.degrees ? 7.F * size : 0.F;
        // A small x before a factor reads as a times sign.
        const float times_size = size * 0.7F;
        const float times =
            label.times ? text_width("x", times_size) + 3.F : 0.F;
        const float w = std::max(
            text_width(label.text, size) + ring + times,
            label.sub.empty() ? 0.F : text_width(label.sub, sub_size));
        const float h =
            line_h + (label.sub.empty()
                          ? 0.F
                          : static_cast<float>(kFontLine) * sub_size);
        constexpr float kPad = 5.F;
        const float cx = label.x + label.dx * (w * 0.5F + kPad);
        const float cy = label.y + label.dy * (h * 0.5F + kPad);
        const float left = cx - w * 0.5F, top = cy - h * 0.5F;
        if (g.label_backing > 0.F)
            ui_round_rect(ui, left - kPad, top - kPad * 0.6F, w + kPad * 2.F,
                          h + kPad * 1.2F, 5.F, 0.03F, 0.035F, 0.045F,
                          g.label_backing);
        const auto &t = label.tint;
        if (label.times)
            ui_text(ui, left, top + line_h * 0.22F, "x", t.r, t.g, t.b,
                    label.alpha, times_size);
        ui_text(ui, left + times, top, label.text, t.r, t.g, t.b, label.alpha,
                size);
        if (label.degrees)
            ui_text(ui, left + times + text_width(label.text, size) + 1.F,
                    top - line_h * 0.12F, "o", t.r, t.g, t.b, label.alpha,
                    size * 0.55F);
        if (!label.sub.empty())
            ui_text(ui, left, top + line_h, label.sub, kFgSecondary.r,
                    kFgSecondary.g, kFgSecondary.b, label.alpha * 0.9F,
                    sub_size);
    }
}

} // namespace formwright_viewport
