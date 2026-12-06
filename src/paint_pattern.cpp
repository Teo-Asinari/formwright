#include "dcc/paint_pattern.hpp"

#include <algorithm>
#include <cmath>

namespace dcc {

PaintPattern PaintPattern::from_graph(const MaterialGraph &graph,
                                      std::uint32_t size) {
    return from_images(graph.name,
                       render_material_graph(graph, std::max(size, 8U), {}));
}

PaintPattern
PaintPattern::from_images(std::string name,
                          std::map<std::string, GraphImage> images) {
    PaintPattern out;
    out.name_ = std::move(name);
    for (const char *keep : {"base_color", "roughness", "metallic", "height"})
        if (auto it = images.find(keep); it != images.end())
            out.images_.emplace(keep, std::move(it->second));
    out.height_ = out.images_.contains("height");
    if (const auto it = out.images_.find("height"); it != out.images_.end()) {
        double sum = 0.0;
        for (std::uint32_t y = 0; y < it->second.height; ++y)
            for (std::uint32_t x = 0; x < it->second.width; ++x)
                sum += std::clamp(it->second.rgba(x, y)[0], 0.F, 1.F);
        out.height_mean_ = static_cast<float>(
            sum / std::max(static_cast<double>(it->second.texels()), 1.0));
    }
    return out;
}

float PaintPattern::triplanar(const GraphImage &image, std::uint32_t c, Vec3 p,
                              Vec3 n, float tile) const noexcept {
    const float t = std::isfinite(tile) && tile > 1e-9F ? tile : 1.F;
    float wx = n.x * n.x, wy = n.y * n.y, wz = n.z * n.z;
    wx *= wx;
    wy *= wy;
    wz *= wz;
    const float total = std::max(wx + wy + wz, 1e-12F);
    const auto wrap = [](float v) { return v - std::floor(v); };
    float out = 0.F;
    if (wx > 0.F)
        out += wx * image.sample(wrap(p.y / t), wrap(p.z / t), c);
    if (wy > 0.F)
        out += wy * image.sample(wrap(p.x / t), wrap(p.z / t), c);
    if (wz > 0.F)
        out += wz * image.sample(wrap(p.x / t), wrap(p.y / t), c);
    return out / total;
}

VoxelPbr PaintPattern::material(Vec3 p, Vec3 n, float tile,
                                const VoxelPbr &base) const {
    VoxelPbr out = base;
    const auto byte = [](float v) {
        return static_cast<std::uint8_t>(std::lround(
            std::clamp(std::isfinite(v) ? v : 0.F, 0.F, 1.F) * 255.F));
    };
    if (const auto it = images_.find("base_color"); it != images_.end())
        for (std::uint32_t c = 0; c < 3; ++c)
            out.color[c] = byte(triplanar(it->second, c, p, n, tile));
    if (const auto it = images_.find("roughness"); it != images_.end())
        out.roughness = byte(triplanar(it->second, 0, p, n, tile));
    if (const auto it = images_.find("metallic"); it != images_.end())
        out.metallic = byte(triplanar(it->second, 0, p, n, tile));
    return out;
}

float PaintPattern::height(Vec3 p, Vec3 n, float tile) const noexcept {
    const auto it = images_.find("height");
    if (it == images_.end())
        return 0.F;
    return std::clamp(triplanar(it->second, 0, p, n, tile), 0.F, 1.F);
}

PaintPattern::Average PaintPattern::average() const {
    Average out;
    const auto mean = [](const GraphImage &image, std::uint32_t c) {
        double sum = 0.0;
        for (std::uint32_t y = 0; y < image.height; ++y)
            for (std::uint32_t x = 0; x < image.width; ++x)
                sum += image.rgba(x, y)[c];
        return static_cast<float>(
            sum / std::max(static_cast<double>(image.texels()), 1.0));
    };
    if (const auto it = images_.find("base_color"); it != images_.end())
        for (std::uint32_t c = 0; c < 3; ++c)
            out.color[c] = std::clamp(mean(it->second, c), 0.F, 1.F);
    if (const auto it = images_.find("roughness"); it != images_.end())
        out.roughness = std::clamp(mean(it->second, 0), 0.F, 1.F);
    if (const auto it = images_.find("metallic"); it != images_.end())
        out.metallic = std::clamp(mean(it->second, 0), 0.F, 1.F);
    return out;
}

} // namespace dcc
