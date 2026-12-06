#include "dcc/realtime_render.hpp"

#include "dcc/ibl.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <vector>

using namespace dcc;

namespace {

constexpr float kPi = 3.14159265358979323846F;

bool nearly(float a, float b, float tolerance) {
    return std::abs(a - b) <= tolerance;
}
float dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

void light_visibility_follows_collections_and_render_mode() {
    PreviewScene scene;
    scene.objects.resize(4);
    scene.objects[0].kind = PreviewNodeKind::collection;
    scene.objects[0].type = PreviewObjectType::empty;
    scene.objects[1].kind = PreviewNodeKind::collection;
    scene.objects[1].type = PreviewObjectType::empty;
    scene.objects[1].parent = 0;
    scene.objects[2].type = PreviewObjectType::light;
    scene.objects[2].parent = 1;
    scene.objects[3].type = PreviewObjectType::light;
    scene.lights.resize(2);
    scene.lights[0].intensity = 7.F;
    scene.lights[1].intensity = 11.F;
    const auto baseline = preview_visibility_hash(scene);
    assert(realtime_scene_lights(scene, false).size() == 2);
    scene.objects[0].hide_viewport = true;
    const auto material = realtime_scene_lights(scene, false);
    assert(material.size() == 1 && material[0].intensity == 11.F);
    assert(realtime_scene_lights(scene, true).size() == 2);
    assert(preview_visibility_hash(scene) != baseline);
    scene.objects[0].hide_viewport = false;
    scene.objects[1].hide_render = true;
    const auto rendered = realtime_scene_lights(scene, true);
    assert(rendered.size() == 1 && rendered[0].intensity == 11.F);
    assert(realtime_scene_lights(scene, false).size() == 2);
    assert(preview_visibility_hash(scene) != baseline);
    scene.objects[1].hide_render = false;
    assert(preview_visibility_hash(scene) == baseline);
    assert(realtime_scene_lights(scene, true).size() == 2);
    std::vector<char> deleted(4, 0);
    deleted[0] = 1;
    assert(realtime_scene_lights(scene, false, {}, deleted).size() == 1);
    assert(realtime_scene_lights(scene, true, {}, deleted).size() == 1);
    assert(preview_visibility_hash(scene, deleted) != baseline);
    deleted[0] = 0;
    scene.objects[2].hide_render = true;
    assert(realtime_scene_lights(scene, true).size() == 1);
    scene.objects[2].hide_render = false;
    scene.objects[2].parent = -1;
    assert(preview_visibility_hash(scene) != baseline);
}

void realtime_lights_keep_their_mapping_transforms_and_limit() {
    PreviewScene scene;
    scene.objects.resize(10);
    scene.lights.resize(11); // The last light is an unowned legacy record.
    for (std::size_t i = 0; i < 10; ++i) {
        scene.objects[i].type = PreviewObjectType::light;
        scene.lights[i].intensity = static_cast<float>(i + 1);
        scene.lights[i].position = {1.F, 2.F, 3.F};
        scene.lights[i].direction = {0.F, -1.F, 0.F};
    }
    scene.lights[10].intensity = 20.F;
    const auto all = realtime_scene_lights(scene, true);
    assert(all.size() == 8 && all.back().intensity == 8.F);
    for (std::size_t i = 0; i < 9; ++i)
        scene.objects[i].hide_render = true;
    const std::array<float, 16> translated{1, 0, 0, 0, 0, 1, 0, 0,
                                           0, 0, 1, 0, 4, 5, 6, 1};
    const std::vector<std::array<float, 16>> models(10, translated);
    const auto visible = realtime_scene_lights(scene, true, models);
    assert(visible.size() == 2 && visible[0].intensity == 10.F &&
           visible[1].intensity == 20.F);
    assert((visible[0].position == Vec3{5.F, 7.F, 9.F}));
    assert((visible[0].direction == Vec3{0.F, -1.F, 0.F}));
    assert(scene.lights[9].position == Vec3(1.F, 2.F, 3.F));
}

void probe_frame_round_trips_and_puts_world_up_at_the_pole() {
    const Vec3 world_up{0.F, 1.F, 0.F};
    const auto probe_up = world_to_probe(world_up);
    // The probe's pole is +Z, which is where an equirect's row 0 lives.
    assert(nearly(probe_up.z, 1.F, 1e-6F));
    assert(nearly(probe_up.x, 0.F, 1e-6F) && nearly(probe_up.y, 0.F, 1e-6F));
    const Vec3 samples[]{
        {0.3F, -0.7F, 0.5F}, {1.F, 0.F, 0.F}, {-0.2F, 0.1F, -0.9F}};
    for (const auto &v : samples) {
        const auto back = probe_to_world(world_to_probe(v));
        assert(nearly(back.x, v.x, 1e-6F) && nearly(back.y, v.y, 1e-6F) &&
               nearly(back.z, v.z, 1e-6F));
    }
    // Row 0 of an equirect must be the pole, and the last row the opposite
    // pole.
    const auto top = equirect_direction(0, 0, 8, 4);
    const auto bottom = equirect_direction(0, 3, 8, 4);
    assert(top.z > 0.9F && bottom.z < -0.9F);
    // phi sweeps +X toward +Y: a quarter of the way round the equator lands on
    // +Y.
    const auto start = equirect_direction(0, 16, 64, 32);
    assert(start.x > 0.99F);
    const auto quarter = equirect_direction(16, 16, 64, 32);
    assert(quarter.y > 0.99F);
}

void procedural_sky_is_finite_bright_above_and_holds_a_sun() {
    constexpr std::uint32_t w = 128, h = 64;
    SkyParams params;
    const auto image = build_procedural_env(w, h, params);
    assert(image.size() == static_cast<std::size_t>(w) * h * 3);
    float sky_mean = 0.F, ground_mean = 0.F, peak = 0.F;
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) {
            const auto index = (static_cast<std::size_t>(y) * w + x) * 3;
            for (std::size_t c = 0; c < 3; ++c) {
                const float value = image[index + c];
                assert(std::isfinite(value) && value >= 0.F);
                peak = std::max(peak, value);
            }
            const float luma =
                (image[index] + image[index + 1] + image[index + 2]) / 3.F;
            if (y < h / 2)
                sky_mean += luma;
            else
                ground_mean += luma;
        }
    sky_mean /= static_cast<float>(w * h / 2);
    ground_mean /= static_cast<float>(w * h / 2);
    // The upper half is the sky; it must out-light the ground bounce, and the
    // ground must not be black or the underside of a model reads as a hole.
    assert(sky_mean > ground_mean);
    assert(ground_mean > 0.02F);
    // The sun disc is the only thing far above the dome's radiance.
    assert(peak > 10.F * sky_mean);

    // The sun must land where SkyParams points it, not on the far side.
    const auto sun_probe = world_to_probe(params.sun_direction);
    const auto lit = sample_equirect(image.data(), w, h, sun_probe);
    const auto opposite = sample_equirect(
        image.data(), w, h, Vec3{-sun_probe.x, -sun_probe.y, -sun_probe.z});
    assert(lit.x > 10.F * (opposite.x + 1e-3F));
}

void bilinear_equirect_fetch_matches_texel_centres_and_wraps() {
    constexpr std::uint32_t w = 16, h = 8;
    std::vector<float> image(static_cast<std::size_t>(w) * h * 3, 0.F);
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) {
            const auto index = (static_cast<std::size_t>(y) * w + x) * 3;
            image[index] = static_cast<float>(x);
            image[index + 1] = static_cast<float>(y);
            image[index + 2] = 1.F;
        }
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) {
            const auto value = sample_equirect(image.data(), w, h,
                                               equirect_direction(x, y, w, h));
            assert(nearly(value.x, static_cast<float>(x), 1e-3F));
            assert(nearly(value.y, static_cast<float>(y), 1e-3F));
        }
    // Longitude has no seam: a direction just past the last column blends the
    // last column with the first, never a clamped edge.
    const float phi = 2.F * kPi - 1e-4F;
    const auto seam = sample_equirect(image.data(), w, h,
                                      Vec3{std::cos(phi), std::sin(phi), 0.F});
    assert(seam.x > 7.F); // between column 15 and column 0, not clamped to one
}

void prefilter_preserves_a_constant_environment() {
    constexpr std::uint32_t w = 32, h = 16;
    const std::vector<float> flat(static_cast<std::size_t>(w) * h * 3, 0.5F);
    assert(nearly(prefilter_roughness(0, 6), 0.F, 1e-6F));
    assert(nearly(prefilter_roughness(5, 6), 1.F, 1e-6F));
    assert(nearly(prefilter_roughness(0, 1), 0.F, 1e-6F));
    for (std::uint32_t level = 1; level < 4; ++level) {
        const auto roughness = prefilter_roughness(level, 6);
        const auto out = prefilter_env_level(flat.data(), w, h, w >> level,
                                             h >> level, roughness, 32);
        assert(out.size() ==
               static_cast<std::size_t>(w >> level) * (h >> level) * 3);
        // A constant environment convolved with any lobe is still that
        // constant.
        for (float value : out)
            assert(nearly(value, 0.5F, 1e-3F));
    }
}

void prefilter_blurs_a_hot_spot_as_roughness_rises() {
    constexpr std::uint32_t w = 64, h = 32;
    std::vector<float> image(static_cast<std::size_t>(w) * h * 3, 0.F);
    // One bright column at the equator: the sharpest possible probe of the
    // lobe.
    const auto hot = (static_cast<std::size_t>(h / 2) * w + w / 4) * 3;
    image[hot] = image[hot + 1] = image[hot + 2] = 100.F;
    const auto direction = equirect_direction(w / 4, h / 2, w, h);
    float previous = 1e30F;
    for (std::uint32_t level = 1; level <= 3; ++level) {
        const auto filtered = prefilter_env_level(
            image.data(), w, h, w, h, prefilter_roughness(level, 6), 256);
        const auto peak = sample_equirect(filtered.data(), w, h, direction);
        assert(peak.x < previous); // the highlight spreads, so its peak drops
        previous = peak.x;
    }
}

void directional_shadow_fit_encloses_the_bounds() {
    const Vec3 lo{-2.F, -0.5F, -3.F}, hi{4.F, 2.5F, 1.F};
    const Vec3 directions[]{
        {0.3F, -1.F, 0.2F}, {0.F, -1.F, 0.F}, {1.F, -0.2F, -0.7F}};
    for (const auto &direction : directions) {
        const auto fit = fit_directional_shadow(direction, lo, hi);
        assert(fit.valid);
        float min_z = 1e30F, max_z = -1e30F;
        for (int corner = 0; corner < 8; ++corner) {
            const Vec3 p{(corner & 1) != 0 ? hi.x : lo.x,
                         (corner & 2) != 0 ? hi.y : lo.y,
                         (corner & 4) != 0 ? hi.z : lo.z};
            const auto &m = fit.view_projection;
            const float x = m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12];
            const float y = m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13];
            const float z = m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14];
            const float w = m[3] * p.x + m[7] * p.y + m[11] * p.z + m[15];
            assert(
                nearly(w, 1.F, 1e-6F)); // orthographic: no perspective divide
            assert(x >= -1.F && x <= 1.F && y >= -1.F && y <= 1.F &&
                   z >= -1.F && z <= 1.F);
            min_z = std::min(min_z, z);
            max_z = std::max(max_z, z);
        }
        // Depth must actually vary along the light, or nothing can be
        // occluded.
        assert(max_z - min_z > 1.F);
        // Clip depth has to grow away from the light, so the nearest surface
        // wins.
        Vec3 unit = direction;
        const float length = std::sqrt(dot3(unit, unit));
        unit = {unit.x / length, unit.y / length, unit.z / length};
        const auto &m = fit.view_projection;
        const Vec3 depth_axis{m[2], m[6], m[10]};
        assert(dot3(depth_axis, unit) > 0.F);
    }
    // A zero direction or an inverted box has no usable fit.
    assert(!fit_directional_shadow({0.F, 0.F, 0.F}, lo, hi).valid);
    assert(!fit_directional_shadow({0.F, -1.F, 0.F}, hi, lo).valid);
    // A flat plane lit edge-on still produces a finite matrix.
    const auto flat = fit_directional_shadow(
        {1.F, 0.F, 0.F}, {-1.F, 0.F, -1.F}, {1.F, 0.F, 1.F});
    assert(flat.valid);
    for (float value : flat.view_projection)
        assert(std::isfinite(value));
}

void shadow_cache_only_invalidates_on_a_real_change() {
    const ShadowCacheKey base{
        {0.2F, -1.F, 0.3F}, {-1.F, -1.F, -1.F}, {1.F, 1.F, 1.F}, 7, 2048};
    assert(!shadow_cache_stale(base, base));
    auto moved_light = base;
    moved_light.direction.x += 1e-3F;
    assert(shadow_cache_stale(base, moved_light));
    auto moved_object = base;
    moved_object.transform_revision = 8;
    assert(shadow_cache_stale(base, moved_object));
    auto grown = base;
    grown.hi.y = 2.F;
    assert(shadow_cache_stale(base, grown));
    auto resized = base;
    resized.resolution = 1024;
    assert(shadow_cache_stale(base, resized));
    auto hidden = base;
    hidden.visibility_hash = 1;
    assert(shadow_cache_stale(base, hidden));
}

// The GPU probe is projected with the same function the shader mirrors, so a
// uniform sky must still integrate to the analytic pi * L.
void procedural_probe_projects_to_a_sane_irradiance() {
    constexpr std::uint32_t w = 128, h = 64;
    SkyParams params;
    params.sun_intensity = 0.F;
    params.zenith = params.horizon = params.ground = {0.5F, 0.5F, 0.5F};
    const auto image = build_procedural_env(w, h, params);
    const auto sh = sh9_project_equirect(image.data(), w, h);
    const auto up = sh9_irradiance(sh, world_to_probe({0.F, 1.F, 0.F}));
    assert(nearly(up.x, kPi * 0.5F, 0.02F));
    const auto down = sh9_irradiance(sh, world_to_probe({0.F, -1.F, 0.F}));
    assert(nearly(down.x, kPi * 0.5F, 0.02F));

    // With the real sky the up-facing normal must collect more than a
    // down-facing one, which is the whole point of a probe with a ground half.
    const auto lit =
        sh9_project_equirect(build_procedural_env(w, h).data(), w, h);
    const auto sky_up = sh9_irradiance(lit, world_to_probe({0.F, 1.F, 0.F}));
    const auto sky_down =
        sh9_irradiance(lit, world_to_probe({0.F, -1.F, 0.F}));
    assert(sky_up.y > sky_down.y);
    assert(sky_down.y > 0.F);
}

} // namespace

int main() {
    light_visibility_follows_collections_and_render_mode();
    realtime_lights_keep_their_mapping_transforms_and_limit();
    probe_frame_round_trips_and_puts_world_up_at_the_pole();
    procedural_sky_is_finite_bright_above_and_holds_a_sun();
    bilinear_equirect_fetch_matches_texel_centres_and_wraps();
    prefilter_preserves_a_constant_environment();
    prefilter_blurs_a_hot_spot_as_roughness_rises();
    directional_shadow_fit_encloses_the_bounds();
    shadow_cache_only_invalidates_on_a_real_change();
    procedural_probe_projects_to_a_sane_irradiance();
    std::cout << "realtime render ok\n";
    return 0;
}
