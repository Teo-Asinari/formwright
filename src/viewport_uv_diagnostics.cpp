// Cached triangle diagnostics shared by the atlas and model overlay.
#include "viewport_app.hpp"

#include <algorithm>
#include <cmath>

namespace formwright_viewport {
std::uint32_t Viewport::uv_texture_resolution() const {
    return static_cast<std::uint32_t>(
        paint.active() ? paint.resolution
                       : kPaintResolutions[static_cast<std::size_t>(
                             paint_resolution_choice)]);
}
double Viewport::uv_density_reference() const {
    return uv_density_target > 0.F ? static_cast<double>(uv_density_target) /
                                         uv_texture_resolution()
                                   : uv_average_density;
}
void Viewport::set_uv_visualization(dcc::UvVisualization mode) {
    uv_visualization = mode;
    show_uv_islands = true;
    uv_diagnostics_uploaded = false;
    ensure_uv_layout();
    if (uv_layout.textured_triangles > 0 && atlas_view == AtlasView::off)
        atlas_view = AtlasView::docked;
    say(mode == dcc::UvVisualization::islands ? "UV islands: distinct hues"
        : mode == dcc::UvVisualization::density
            ? "Texel density checker: even squares are even density; blue is "
              "below the target, red above"
        : mode == dcc::UvVisualization::islands_density
            ? "Islands + density: island hue under the texel checker"
            : "UV stretch: darker is more directional distortion; magenta is "
              "invalid");
}
void Viewport::ensure_uv_diagnostics() {
    ensure_uv_layout();
    if (models_dirty)
        rebuild_models();
    if (uv_diagnostics_ready && uv_diagnostics_transform == transform_revision)
        return;
    dcc::UvMetricTransform transform;
    if (uv_layout_object >= 0 &&
        static_cast<std::size_t>(uv_layout_object) < object_model.size()) {
        const auto &m =
            object_model[static_cast<std::size_t>(uv_layout_object)].m;
        for (std::size_t column = 0; column < 3; ++column)
            for (std::size_t row = 0; row < 3; ++row)
                transform.linear[column * 3 + row] =
                    static_cast<double>(m[column * 4 + row]) *
                    scene.unit_scale;
    }
    uv_triangle_metrics =
        dcc::measure_uv_triangles(uv_vertices, uv_path_indices, transform);
    uv_average_density = dcc::uv_average_density(uv_triangle_metrics);
    uv_diagnostic_islands.assign(uv_layout.islands, {});
    uv_min_density = std::numeric_limits<double>::infinity();
    uv_max_density = uv_max_stretch = 0;
    uv_invalid_triangles = 0;
    for (std::size_t t = 0; t < uv_triangle_metrics.size(); ++t) {
        const auto &m = uv_triangle_metrics[t];
        if (m.valid()) {
            uv_min_density = std::min(uv_min_density, m.density());
            uv_max_density = std::max(uv_max_density, m.density());
            uv_max_stretch = std::max(uv_max_stretch, m.stretch);
        } else
            ++uv_invalid_triangles;
        if (t < uv_layout.triangle_islands.size()) {
            const auto island = uv_layout.triangle_islands[t];
            if (island < uv_diagnostic_islands.size()) {
                auto &total = uv_diagnostic_islands[island];
                total.surface_area += m.surface_area;
                total.uv_area += m.uv_area;
                total.max_stretch = std::max(total.max_stretch, m.stretch);
                ++total.triangles;
            }
        }
    }
    if (!std::isfinite(uv_min_density))
        uv_min_density = 0;
    uv_diagnostics_transform = transform_revision;
    uv_diagnostics_ready = true;
    uv_diagnostics_uploaded = false;
    ++uv_diagnostics_rebuilds;
}
void Viewport::upload_atlas_diagnostics() {
    if (atlas_vao == 0)
        return;
    if (uv_visualization != dcc::UvVisualization::islands)
        ensure_uv_diagnostics();
    std::vector<std::array<float, 6>> data;
    data.reserve(static_cast<std::size_t>(atlas_fill_vertices));
    for (std::size_t t = 0; t < uv_layout.triangle_islands.size() &&
                            t * 3 + 2 < uv_path_indices.size();
         ++t) {
        if (uv_layout.triangle_islands[t] ==
            std::numeric_limits<std::uint32_t>::max())
            continue;
        const auto a = uv_path_indices[t * 3], b = uv_path_indices[t * 3 + 1],
                   c = uv_path_indices[t * 3 + 2];
        if (a >= uv_vertices.size() || b >= uv_vertices.size() ||
            c >= uv_vertices.size())
            continue;
        const auto length2 = [&](std::uint32_t i, std::uint32_t j) {
            const auto &p = uv_vertices[i], &q = uv_vertices[j];
            const float u = p.u - q.u, v = p.v - q.v;
            return u * u + v * v;
        };
        std::array<float, 3> entry{
            0, 0,
            std::sqrt(
                std::min({length2(a, b), length2(b, c), length2(c, a)}))};
        if (uv_diagnostics_ready && t < uv_triangle_metrics.size()) {
            entry[0] = static_cast<float>(uv_triangle_metrics[t].density());
            entry[1] = static_cast<float>(uv_triangle_metrics[t].stretch);
        }
        for (const auto i : {a, b, c}) {
            const float key =
                uv_island_selected(uv_layout.triangle_islands[t])
                    ? -static_cast<float>(uv_layout.triangle_islands[t]) - 1.F
                    : static_cast<float>(uv_layout.triangle_islands[t]);
            data.push_back({uv_vertices[i].u, uv_vertices[i].v, key, entry[0],
                            entry[1], entry[2]});
        }
    }
    glBindVertexArray(atlas_vao);
    glBindBuffer(GL_ARRAY_BUFFER, atlas_vbo);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(data.size() * sizeof(data[0])),
                 data.data(), GL_DYNAMIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(data[0]), nullptr);
    glVertexAttribPointer(1, 1, GL_FLOAT, GL_FALSE, sizeof(data[0]),
                          reinterpret_cast<void *>(2 * sizeof(float)));
    glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, sizeof(data[0]),
                          reinterpret_cast<void *>(3 * sizeof(float)));
    glEnableVertexAttribArray(2);
    glBindVertexArray(0);
    uv_diagnostics_uploaded = true;
}
Rgb Viewport::uv_triangle_color(std::uint32_t island,
                                std::size_t triangle) const {
    const auto &look = theme.islands;
    IslandLook palette{look.hue_start, look.hue_span, look.saturation,
                       look.value, look.shade_step};
    if (uv_visualization == dcc::UvVisualization::density) {
        if (triangle >= uv_triangle_metrics.size() ||
            !uv_triangle_metrics[triangle].valid())
            return {1.F, 0.05F, 0.65F};
        const auto tint = dcc::uv_density_tint(
            uv_triangle_metrics[triangle].density(), uv_density_reference());
        return {tint[0], tint[1], tint[2]};
    }
    if (uv_visualization == dcc::UvVisualization::stretch) {
        if (triangle >= uv_triangle_metrics.size() ||
            !uv_triangle_metrics[triangle].valid())
            return {1.F, 0.05F, 0.65F};
        palette.value = dcc::uv_diagnostic_value(uv_visualization,
                                                 uv_triangle_metrics[triangle],
                                                 uv_density_reference());
        palette.shade_step = 0.F;
    }
    return uv_island_color(island, palette);
}
} // namespace formwright_viewport
