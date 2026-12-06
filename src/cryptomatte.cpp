#include "dcc/cryptomatte.hpp"
#include "dcc/render_output.hpp"
#include "json_value.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace dcc {
std::uint32_t crypto_hash(std::string_view name) {
    std::uint32_t hash = 0;
    const auto mix = [](std::uint32_t k) {
        k *= 0xcc9e2d51U;
        k = std::rotl(k, 15);
        return k * 0x1b873593U;
    };
    std::uint32_t tail = 0;
    for (std::size_t i = 0; i < name.size(); ++i) {
        tail |= static_cast<std::uint32_t>(static_cast<unsigned char>(name[i]))
                << ((i % 4) * 8);
        if (i % 4 == 3) {
            hash ^= mix(tail);
            hash = std::rotl(hash, 13) * 5U + 0xe6546b64U;
            tail = 0;
        }
    }
    if (name.size() % 4 != 0)
        hash ^= mix(tail);
    hash ^= static_cast<std::uint32_t>(name.size());
    hash ^= hash >> 16;
    hash *= 0x85ebca6bU;
    hash ^= hash >> 13;
    hash *= 0xc2b2ae35U;
    return hash ^ (hash >> 16);
}
float crypto_float(std::uint32_t hash) {
    const auto exponent = (hash >> 23) & 255U;
    if (exponent == 0 || exponent == 255)
        hash ^= 1U << 23;
    return std::bit_cast<float>(hash);
}
namespace {
std::string hex(std::uint32_t value) {
    std::ostringstream out;
    out << std::hex << std::setw(8) << std::setfill('0') << value;
    return out.str();
}
void record(CryptoAccumulator::Pixel &pixel, std::uint32_t id) {
    if (id == 0)
        return;
    for (auto &[key, count] : pixel)
        if (key == id) {
            ++count;
            return;
        }
    pixel.emplace_back(id, 1);
}
CryptoLayer resolve_layer(const std::vector<CryptoAccumulator::Pixel> &pixels,
                          const std::vector<std::string> &names,
                          std::uint32_t samples, std::string name,
                          std::span<const std::uint32_t> pixel_samples) {
    CryptoLayer layer;
    layer.name = std::move(name);
    layer.ranks.resize(3, std::vector<float>(pixels.size() * 4, 0.F));
    for (std::size_t i = 1; i < names.size(); ++i)
        if (!names[i].empty())
            layer.names.emplace(crypto_hash(names[i]), names[i]);
    if (samples == 0)
        return layer;
    for (std::size_t p = 0; p < pixels.size(); ++p) {
        // Merge equal names/hashes before ranking. Accumulation itself keeps
        // every contributor, so a late winner cannot lose earlier samples.
        std::map<std::uint32_t, std::uint32_t> counts;
        for (const auto &[id, count] : pixels[p])
            if (id < names.size() && !names[id].empty())
                counts[crypto_hash(names[id])] += count;
        std::vector<std::pair<std::uint32_t, std::uint32_t>> sorted(
            counts.begin(), counts.end());
        std::sort(sorted.begin(), sorted.end(),
                  [](const auto &a, const auto &b) {
                      return a.second != b.second ? a.second > b.second
                                                  : a.first < b.first;
                  });
        for (std::size_t rank = 0;
             rank < std::min<std::size_t>(6, sorted.size()); ++rank) {
            auto &plane = layer.ranks[rank / 2];
            const auto at = p * 4 + (rank % 2) * 2;
            plane[at] = crypto_float(sorted[rank].first);
            plane[at + 1] =
                static_cast<float>(sorted[rank].second) /
                static_cast<float>(std::max(
                    pixel_samples.empty() ? samples : pixel_samples[p], 1U));
        }
    }
    return layer;
}
} // namespace
void CryptoAccumulator::reset(std::size_t pixels) {
    objects.assign(pixels, {});
    materials.assign(pixels, {});
}
void CryptoAccumulator::add(std::size_t pixel, std::uint32_t object,
                            std::uint32_t material) {
    record(objects.at(pixel), object);
    record(materials.at(pixel), material);
}
std::vector<CryptoLayer> CryptoAccumulator::resolve(
    std::uint32_t samples,
    std::span<const std::uint32_t> pixel_samples) const {
    if (!enabled())
        return {};
    if (!pixel_samples.empty() && pixel_samples.size() != objects.size())
        throw std::invalid_argument(
            "Cryptomatte sample counts do not match film");
    return {resolve_layer(objects, object_names, samples,
                          "ViewLayer.CryptoObject", pixel_samples),
            resolve_layer(materials, material_names, samples,
                          "ViewLayer.CryptoMaterial", pixel_samples)};
}
CryptoImage read_crypto_exr(const std::filesystem::path &path) {
    const auto image = read_render_exr(path);
    CryptoImage output{image.width, image.height, {}};
    for (const auto &[key, name] : image.metadata) {
        if (!key.starts_with("cryptomatte/") || !key.ends_with("/name"))
            continue;
        const auto prefix = key.substr(0, key.size() - 4);
        const auto manifest = image.metadata.find(prefix + "manifest");
        const auto hash = image.metadata.find(prefix + "hash");
        const auto conversion = image.metadata.find(prefix + "conversion");
        if (manifest == image.metadata.end() || hash == image.metadata.end() ||
            conversion == image.metadata.end() ||
            hash->second != "MurmurHash3_32" ||
            conversion->second != "uint32_to_float32")
            throw std::invalid_argument("unsupported Cryptomatte metadata");
        CryptoLayer layer;
        layer.name = name;
        const auto entries =
            json::parse(manifest->second, "Cryptomatte manifest");
        if (entries.kind != json::Kind::object)
            throw std::invalid_argument(
                "Cryptomatte manifest must be an object");
        for (const auto &[entry, value] : entries.members) {
            std::uint32_t id{};
            const auto result =
                std::from_chars(value.text.data(),
                                value.text.data() + value.text.size(), id, 16);
            if (value.kind != json::Kind::string || value.text.size() != 8 ||
                result.ec != std::errc{} ||
                result.ptr != value.text.data() + value.text.size())
                throw std::invalid_argument(
                    "invalid Cryptomatte manifest hash");
            layer.names.emplace(id, entry);
        }
        for (std::size_t rank = 0; rank < 64; ++rank) {
            const auto part =
                name + (rank < 10 ? "0" : "") + std::to_string(rank) + ".";
            if (!image.channels.contains(part + "R"))
                break;
            auto &plane = layer.ranks.emplace_back(
                static_cast<std::size_t>(image.width) * image.height * 4);
            constexpr const char *channels[]{"R", "G", "B", "A"};
            for (std::size_t c = 0; c < 4; ++c) {
                const auto found = image.channels.find(part + channels[c]);
                if (found == image.channels.end())
                    throw std::invalid_argument("incomplete Cryptomatte rank");
                for (std::size_t i = 0; i < found->second.size(); ++i)
                    plane[i * 4 + c] = found->second[i];
            }
        }
        if (layer.ranks.empty())
            throw std::invalid_argument("Cryptomatte channels missing");
        output.layers.push_back(std::move(layer));
    }
    if (output.layers.empty())
        throw std::invalid_argument("EXR has no Cryptomatte layers");
    return output;
}

std::map<std::string, std::string>
crypto_metadata(const std::vector<CryptoLayer> &layers) {
    std::map<std::string, std::string> metadata;
    for (const auto &layer : layers) {
        const auto prefix =
            "cryptomatte/" + hex(crypto_hash(layer.name)).substr(0, 7) + "/";
        auto manifest = json::Value::object();
        for (const auto &[hash, name] : layer.names)
            manifest.set(name, json::Value::of(hex(hash)));
        metadata[prefix + "name"] = layer.name;
        metadata[prefix + "hash"] = "MurmurHash3_32";
        metadata[prefix + "conversion"] = "uint32_to_float32";
        metadata[prefix + "manifest"] = json::dump(manifest);
    }
    return metadata;
}
} // namespace dcc
