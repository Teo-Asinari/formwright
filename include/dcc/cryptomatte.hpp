#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dcc {
// MurmurHash3 x86_32, seed zero, and the Cryptomatte finite-float mapping.
[[nodiscard]] std::uint32_t crypto_hash(std::string_view name);
[[nodiscard]] float crypto_float(std::uint32_t hash);
struct CryptoLayer {
    std::string name;
    // Each RGBA plane holds two (ID, coverage) pairs, sorted by coverage.
    std::vector<std::vector<float>> ranks;
    std::map<std::uint32_t, std::string> names;
};
struct CryptoImage {
    std::uint32_t width{}, height{};
    std::vector<CryptoLayer> layers;
};
[[nodiscard]] CryptoImage read_crypto_exr(const std::filesystem::path &path);
struct CryptoAccumulator {
    using Pixel = std::vector<std::pair<std::uint32_t, std::uint32_t>>;
    std::vector<Pixel> objects, materials;
    // Index zero is background; other indices match the tracer's indices.
    std::vector<std::string> object_names, material_names;
    [[nodiscard]] bool enabled() const { return !objects.empty(); }
    void reset(std::size_t pixels);
    void add(std::size_t pixel, std::uint32_t object, std::uint32_t material);
    [[nodiscard]] std::vector<CryptoLayer>
    resolve(std::uint32_t samples,
            std::span<const std::uint32_t> pixel_samples = {}) const;
};
[[nodiscard]] std::map<std::string, std::string>
crypto_metadata(const std::vector<CryptoLayer> &layers);
} // namespace dcc
