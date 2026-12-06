#include "viewport_app.hpp"

#include <algorithm>
#include <cmath>

namespace formwright_viewport {
namespace {
using ProjectionRows = std::array<std::array<double, 4>, 3>;

ProjectionRows world_projection(const Viewport &v, int width, int height) {
    const auto eye = add(v.target, scale(v.view_back_direction(), v.distance));
    const auto forward = normalize(sub(v.target, eye));
    const auto up =
        std::abs(forward.y) > .999F ? dcc::Vec3{0, 0, 1} : dcc::Vec3{0, 1, 0};
    const auto right = normalize(cross(forward, up));
    const auto vertical = cross(right, forward);
    const float tangent = std::tan(std::max(v.view_half, .01F));
    const float frame =
        v.camera_ortho_half > 0 ? v.camera_ortho_half : v.distance * tangent;
    const double factor = v.ortho ? 1.0 / frame : 1.0 / tangent;
    const double aspect = static_cast<double>(width) / height;
    const std::array<double, 4> w{
        v.ortho ? 0 : forward.x, v.ortho ? 0 : forward.y,
        v.ortho ? 0 : forward.z, v.ortho ? 1 : -dot(forward, eye)};
    std::array<std::array<double, 4>, 3> world{};
    world[2] = w;
    world[0] = {right.x * factor / aspect, right.y * factor / aspect,
                right.z * factor / aspect, -dot(right, eye) * factor / aspect};
    world[1] = {vertical.x * factor, vertical.y * factor, vertical.z * factor,
                -dot(vertical, eye) * factor};
    for (std::size_t i = 0; i < 4; ++i) {
        world[0][i] += v.view_shift[0] * w[i];
        world[1][i] += v.view_shift[1] * w[i];
    }
    return world;
}

bool stable_projection(const Viewport &v, const Mat4 &model) {
    const auto object = static_cast<std::size_t>(v.paint.object);
    if (object >= v.object_frames.size())
        return false;
    const auto &frame = v.object_frames[object];
    const double magnitude = std::max(
        {std::abs(frame.lo.x), std::abs(frame.lo.y), std::abs(frame.lo.z),
         std::abs(frame.hi.x), std::abs(frame.hi.y), std::abs(frame.hi.z)});
    const auto eye = add(v.target, scale(v.view_back_direction(), v.distance));
    for (std::size_t row = 0; row < 3; ++row) {
        double extent =
            std::abs(model.m[12 + row]) +
            std::max({std::abs(eye.x), std::abs(eye.y), std::abs(eye.z)});
        for (std::size_t c = 0; c < 3; ++c)
            extent += magnitude * std::abs(model.m[c * 4 + row]);
        // Large cancellation in the shader's float transforms can exceed
        // the screen-space rounding margin. Keep the exact path in that case.
        if (extent > std::max(v.distance, 1e-5F) * 1000.0)
            return false;
    }
    return true;
}

dcc::PaintCoverageProjection
object_projection(const ProjectionRows &world, const Mat4 &model,
                  const std::array<float, 3> &image, dcc::DabBounds ndc) {
    dcc::PaintCoverageProjection p;
    p.ndc = ndc;
    for (std::size_t row = 0; row < 3; ++row)
        for (std::size_t c = 0; c < 4; ++c) {
            double value = 0;
            for (std::size_t k = 0; k < 4; ++k)
                value += world[row][k] * model.m[c * 4 + k];
            p.matrix[row * 4 + c] = value * (c < 3 ? image[c] : 1.F);
        }
    return p;
}
} // namespace

dcc::PaintCoverageGeometry Viewport::paint_coverage_geometry() const {
    if (paint.object < 0 ||
        static_cast<std::size_t>(paint.object) >= scene.objects.size())
        return {};
    const auto &object = scene.objects[static_cast<std::size_t>(paint.object)];
    const auto first = static_cast<std::size_t>(object.first_draw);
    if (first > scene.draws.size() ||
        object.draw_count > scene.draws.size() - first)
        return {};
    return {scene.vertices, scene.indices,
            std::span<const dcc::PreviewDraw>(scene.draws)
                .subspan(first, object.draw_count)};
}

void Viewport::prepare_paint_coverage() {
    if (paint_coverage_object == paint.object &&
        paint_coverage_revision == geometry_revision)
        return;
    const auto started = PaintClock::now();
    (void)paint_coverage_index.reset(paint_coverage_geometry());
    paint_coverage_build_ms = paint_ms_since(started);
    paint_coverage_object = paint.object;
    paint_coverage_revision = geometry_revision;
}

std::optional<dcc::TileMask>
Viewport::conservative_paint_tiles(dcc::DabBounds bounds, bool mirrored,
                                   std::size_t max_tiles) {
    if (bounds.empty() || paint.object < 0 ||
        static_cast<std::size_t>(paint.object) >= object_model.size())
        return std::nullopt;
    prepare_paint_coverage();
    int width{}, height{};
    drawable_size(width, height);
    if (width <= 0 || height <= 0)
        return std::nullopt;
    const auto &model = object_model[static_cast<std::size_t>(paint.object)];
    if (!stable_projection(*this, model))
        return std::nullopt;
    const auto world = world_projection(*this, width, height);
    const auto images = dcc::mirror_images(mirrored && paint_mirror[0],
                                           mirrored && paint_mirror[1],
                                           mirrored && paint_mirror[2]);
    std::vector<dcc::PaintCoverageProjection> projections;
    const auto fw = static_cast<float>(width), fh = static_cast<float>(height);
    // Match the shader's logical pixels, with two pixels of rounding slack.
    const dcc::DabBounds ndc{
        std::max(-1.F, (bounds.min_x - 2.F) * 2.F / fw - 1.F),
        std::max(-1.F, (bounds.min_y - 2.F) * 2.F / fh - 1.F),
        std::min(1.F, (bounds.max_x + 2.F) * 2.F / fw - 1.F),
        std::min(1.F, (bounds.max_y + 2.F) * 2.F / fh - 1.F)};
    for (const auto &image : images)
        projections.push_back(object_projection(world, model, image, ndc));
    const auto size = static_cast<std::uint32_t>(paint.resolution);
    return paint_coverage_index.query(paint_coverage_geometry(), projections,
                                      {size, size}, max_tiles);
}
} // namespace formwright_viewport
