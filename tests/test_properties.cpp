#include "dcc/core.hpp"
#include "dcc/tiled_image.hpp"
#include "scratch_path.hpp"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void require(bool value, const char *message) {
    if (!value)
        throw std::runtime_error(message);
}

template <class Function>
void must_throw(Function function, const char *message) {
    try {
        function();
    } catch (const std::exception &) {
        return;
    }
    throw std::runtime_error(message);
}

void generated_history_sequences() {
    for (std::uint32_t seed = 0; seed < 40; ++seed) {
        std::mt19937 random{seed};
        dcc::History history;
        const auto mesh = history.scene().allocate_id<dcc::MeshId>();
        const auto object = history.scene().allocate_id<dcc::ObjectId>();
        require(!history.commit(
                    {{dcc::CreateMesh{{mesh, "Mesh"}},
                      dcc::CreateObject{{object, "Object", mesh, {}}}}}),
                "generated setup failed");
        const auto baseline = history.scene().canonical_state();
        std::vector<std::string> states;
        states.push_back(baseline);
        const auto count = 1U + random() % 50U;
        for (std::uint32_t step = 0; step < count; ++step) {
            const auto name =
                "Object_" + std::to_string(seed) + "_" + std::to_string(step);
            dcc::Transform transform;
            transform.translation.x =
                static_cast<float>(random() % 1000U) / 10.0F;
            transform.rotation.y =
                static_cast<float>(random() % 100U) / 100.0F;
            transform.scale.z = 1.0F + static_cast<float>(random() % 20U);
            const dcc::Transaction transaction =
                (random() & 1U)
                    ? dcc::Transaction{{dcc::RenameObject{object, name}}}
                    : dcc::Transaction{
                          {dcc::SetObjectTransform{object, transform}}};
            require(!history.commit(transaction),
                    "generated valid commit failed");
            states.push_back(history.scene().canonical_state());
        }
        for (std::size_t index = states.size() - 1; index > 0; --index) {
            require(!history.undo(), "generated undo failed");
            require(history.scene().canonical_state() == states[index - 1],
                    "undo state diverged");
        }
        for (std::size_t index = 1; index < states.size(); ++index) {
            require(!history.redo(), "generated redo failed");
            require(history.scene().canonical_state() == states[index],
                    "redo state diverged");
        }
    }
}

void malformed_codec_inputs() {
    const std::vector<std::string> corpus{";",
                                          "XX,1",
                                          "CM",
                                          "CM,x,00",
                                          "CM,1,0",
                                          "CM,1,gg",
                                          "CI,1,0,1,41,extra",
                                          "CI,1,4294967296,1,41",
                                          "CO,1,0,0,41,0:0",
                                          "RO,1,abc",
                                          "DM,-1",
                                          "SX,1,0:0:0,0:0:0,0:0:not-a-number",
                                          "CM,1,41,1.2.3,0"};
    for (const auto &input : corpus)
        must_throw([&] { (void)dcc::deserialize(input); },
                   "malformed codec input accepted");

    std::mt19937 random{0xC0DEC0DEU};
    const std::string alphabet = "CMODRISTX,;:.0123456789abcdefxyz-";
    for (std::size_t iteration = 0; iteration < 1000; ++iteration) {
        std::string input;
        input.reserve(random() % 80U);
        while (input.size() < input.capacity())
            input.push_back(alphabet[random() % alphabet.size()]);
        std::optional<dcc::Transaction> decoded;
        try {
            decoded = dcc::deserialize(input);
        } catch (const std::exception &) {
            continue;
        }
        const auto canonical = dcc::serialize(*decoded);
        require(dcc::serialize(dcc::deserialize(canonical)) == canonical,
                "accepted codec input was not canonicalizable");
    }
}

void damaged_journal_prefixes() {
    const auto base = dcc::test::scratch_path("formwright_property_journal");
    dcc::Journal journal{base};
    const dcc::Transaction first{{dcc::CreateMesh{{dcc::MeshId{1}, "One"}}}};
    const dcc::Transaction second{
        {dcc::CreateMaterial{{dcc::MaterialId{2}, "Two"}}}};
    journal.append(first);
    journal.append(second);
    std::ifstream source(base, std::ios::binary);
    const std::string complete((std::istreambuf_iterator<char>(source)), {});
    source.close();
    for (std::size_t size = 0; size < complete.size(); ++size) {
        const auto path = base.string() + ".cut";
        {
            std::ofstream output(path, std::ios::binary | std::ios::trunc);
            output.write(complete.data(), static_cast<std::streamsize>(size));
        }
        const auto recovered = dcc::Journal{path}.recover();
        require(recovered.size() <= 2, "truncated journal invented records");
        if (!recovered.empty())
            require(dcc::serialize(recovered[0]) == dcc::serialize(first),
                    "journal prefix changed");
        dcc::test::remove_scratch(path);
    }
    auto corrupt = complete;
    corrupt.back() = 'x';
    const auto corrupt_path = base.string() + ".corrupt";
    {
        std::ofstream output(corrupt_path, std::ios::binary);
        output << corrupt;
    }
    require(dcc::Journal{corrupt_path}.recover().size() == 1,
            "corrupt tail was accepted");
    dcc::test::remove_scratch(corrupt_path);
    dcc::test::remove_scratch(base);
}

void generated_image_regions() {
    std::mt19937 random{0x71E5U};
    constexpr std::uint32_t width = 17, height = 13;
    dcc::TiledRgbaImage image{width, height, 5};
    std::vector<std::uint8_t> reference(static_cast<std::size_t>(width) *
                                        height * 4);
    for (std::size_t iteration = 0; iteration < 500; ++iteration) {
        const auto x = static_cast<std::uint32_t>(random() % width);
        const auto y = static_cast<std::uint32_t>(random() % height);
        const auto region_width =
            static_cast<std::uint32_t>(1U + random() % (width - x));
        const auto region_height =
            static_cast<std::uint32_t>(1U + random() % (height - y));
        std::vector<std::uint8_t> pixels(
            static_cast<std::size_t>(region_width) * region_height * 4);
        for (auto &byte : pixels)
            byte = static_cast<std::uint8_t>(random());
        image.write_region({x, y, region_width, region_height}, pixels);
        for (std::uint32_t row = 0; row < region_height; ++row)
            for (std::uint32_t column = 0; column < region_width; ++column)
                for (std::uint32_t channel = 0; channel < 4; ++channel)
                    reference[((static_cast<std::size_t>(y + row) * width + x +
                                column) *
                               4) +
                              channel] =
                        pixels[((static_cast<std::size_t>(row) * region_width +
                                 column) *
                                4) +
                               channel];
        require(image.read_region({0, 0, width, height}) == reference,
                "random region model diverged");
    }
    must_throw([&] { (void)image.read_region({width, 0, 1, 1}); },
               "out-of-range region accepted");
    must_throw([&] { image.write_region({0, 0, width, height}, {}); },
               "wrong region byte count accepted");
}
} // namespace

int main() {
    const char *stage = "generated history";
    try {
        generated_history_sequences();
        stage = "malformed codec";
        malformed_codec_inputs();
        stage = "damaged journal";
        damaged_journal_prefixes();
        stage = "generated image regions";
        generated_image_regions();
    } catch (const std::exception &error) {
        std::fprintf(stderr, "core.generated_properties failed in %s: %s\n",
                     stage, error.what());
        return 1;
    }
}
