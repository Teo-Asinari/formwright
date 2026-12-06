#include "dcc/headless_render.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace dcc {
namespace {
class Hash {
  public:
    void byte(std::uint8_t value) noexcept {
        value_ ^= value;
        value_ *= 1099511628211ULL;
    }
    [[nodiscard]] std::uint64_t get() const noexcept { return value_; }

  private:
    std::uint64_t value_{1469598103934665603ULL};
};

float edge(float ax, float ay, float bx, float by, float x, float y) {
    return (x - ax) * (by - ay) - (y - ay) * (bx - ax);
}
} // namespace

HeadlessRenderResult render_snapshot(const SceneSnapshot &snapshot,
                                     const HeadlessRenderOptions &options) {
    if (options.width == 0 || options.height == 0)
        throw std::invalid_argument(
            "headless render dimensions must be non-zero");
    const auto pixel_count =
        static_cast<std::size_t>(options.width) * options.height;
    if (pixel_count > static_cast<std::size_t>(8192) * 8192)
        throw std::invalid_argument(
            "headless render dimensions are too large");

    HeadlessRenderResult result;
    result.width = options.width;
    result.height = options.height;
    result.revision = snapshot.revision;
    result.content_hash = snapshot.content_hash;
    result.rgba.assign(pixel_count * 4, 0);
    std::vector<float> depth(pixel_count,
                             std::numeric_limits<float>::infinity());

    bool have_bounds = false;
    float min_x{}, min_y{}, max_x{}, max_y{};
    for (const auto &[ignored, object] : snapshot.scene.objects()) {
        if (!object.mesh)
            continue;
        const auto mesh = snapshot.scene.meshes().find(*object.mesh);
        if (mesh == snapshot.scene.meshes().end())
            continue;
        ++result.object_count;
        result.triangle_count +=
            static_cast<std::uint32_t>(mesh->second.indices.size() / 3);
        for (const auto &vertex : mesh->second.vertices) {
            const auto x = object.transform.translation.x +
                           vertex.position.x * object.transform.scale.x;
            const auto y = object.transform.translation.y +
                           vertex.position.y * object.transform.scale.y;
            if (!have_bounds) {
                min_x = max_x = x;
                min_y = max_y = y;
                have_bounds = true;
            } else {
                min_x = std::min(min_x, x);
                max_x = std::max(max_x, x);
                min_y = std::min(min_y, y);
                max_y = std::max(max_y, y);
            }
        }
    }
    const float span_x = std::max(max_x - min_x, 1.0e-6F);
    const float span_y = std::max(max_y - min_y, 1.0e-6F);
    const float margin = 0.05F;
    const float sx = (1.0F - 2.0F * margin) / span_x;
    const float sy = (1.0F - 2.0F * margin) / span_y;
    const float scale = std::min(sx, sy);
    const float cx = (min_x + max_x) * 0.5F, cy = (min_y + max_y) * 0.5F;

    for (const auto &[object_id, object] : snapshot.scene.objects()) {
        if (!object.mesh)
            continue;
        const auto mesh = snapshot.scene.meshes().find(*object.mesh);
        if (mesh == snapshot.scene.meshes().end())
            continue;
        const auto color_seed = object_id.value * 0x9e3779b97f4a7c15ULL;
        const std::uint8_t r =
            static_cast<std::uint8_t>(64U + ((color_seed >> 16U) & 127U));
        const std::uint8_t g =
            static_cast<std::uint8_t>(64U + ((color_seed >> 32U) & 127U));
        const std::uint8_t b =
            static_cast<std::uint8_t>(64U + ((color_seed >> 48U) & 127U));
        // A lambda may not capture a structured binding before C++20 support
        // in Clang 16, so the transform it needs gets a name of its own.
        const auto &transform = object.transform;
        for (std::size_t t = 0; t + 2 < mesh->second.indices.size(); t += 3) {
            const auto ia = mesh->second.indices[t],
                       ib = mesh->second.indices[t + 1],
                       ic = mesh->second.indices[t + 2];
            if (ia >= mesh->second.vertices.size() ||
                ib >= mesh->second.vertices.size() ||
                ic >= mesh->second.vertices.size())
                continue;
            const auto project = [&](const Vertex &vertex) {
                const float x = transform.translation.x +
                                vertex.position.x * transform.scale.x;
                const float y = transform.translation.y +
                                vertex.position.y * transform.scale.y;
                return std::array<float, 3>{
                    ((x - cx) * scale + 0.5F) *
                        static_cast<float>(options.width - 1),
                    (0.5F - (y - cy) * scale) *
                        static_cast<float>(options.height - 1),
                    transform.translation.z +
                        vertex.position.z * transform.scale.z};
            };
            const auto a = project(mesh->second.vertices[ia]),
                       bb = project(mesh->second.vertices[ib]),
                       c = project(mesh->second.vertices[ic]);
            const float area = edge(a[0], a[1], bb[0], bb[1], c[0], c[1]);
            if (std::abs(area) < 1.0e-7F)
                continue;
            const int x0 = std::max(0, static_cast<int>(std::floor(
                                           std::min({a[0], bb[0], c[0]}))));
            const int x1 = std::min(
                static_cast<int>(options.width) - 1,
                static_cast<int>(std::ceil(std::max({a[0], bb[0], c[0]}))));
            const int y0 = std::max(0, static_cast<int>(std::floor(
                                           std::min({a[1], bb[1], c[1]}))));
            const int y1 = std::min(
                static_cast<int>(options.height) - 1,
                static_cast<int>(std::ceil(std::max({a[1], bb[1], c[1]}))));
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) {
                    const float fx = static_cast<float>(x) + 0.5F,
                                fy = static_cast<float>(y) + 0.5F;
                    const float w0 =
                        edge(bb[0], bb[1], c[0], c[1], fx, fy) / area;
                    const float w1 =
                        edge(c[0], c[1], a[0], a[1], fx, fy) / area;
                    const float w2 = 1.0F - w0 - w1;
                    if (w0 < 0.0F || w1 < 0.0F || w2 < 0.0F)
                        continue;
                    const auto pixel =
                        static_cast<std::size_t>(y) * options.width +
                        static_cast<std::size_t>(x);
                    const float z = w0 * a[2] + w1 * bb[2] + w2 * c[2];
                    if (z >= depth[pixel])
                        continue;
                    if (result.rgba[pixel * 4 + 3] == 0)
                        ++result.covered_pixels;
                    depth[pixel] = z;
                    result.rgba[pixel * 4] = r;
                    result.rgba[pixel * 4 + 1] = g;
                    result.rgba[pixel * 4 + 2] = b;
                    result.rgba[pixel * 4 + 3] = 255;
                }
        }
    }
    Hash hash;
    for (const auto byte : result.rgba)
        hash.byte(byte);
    result.image_hash = hash.get();
    return result;
}

HeadlessRenderResult render_evaluation(const EvaluationGraph &graph,
                                       const HeadlessRenderOptions &options) {
    return render_snapshot(*graph.snapshot(), options);
}
} // namespace dcc
