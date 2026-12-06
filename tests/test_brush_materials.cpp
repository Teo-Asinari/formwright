#include "dcc/brush_materials.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <set>

namespace {
void require(bool ok, const char *what) {
    if (!ok) {
        std::cerr << "brush materials: " << what << '\n';
        std::exit(1);
    }
}
} // namespace

int main() {
    const auto &library = dcc::default_brush_materials();
    require(library.size() >= 20, "the starter library is short");
    std::set<std::string> names;
    bool glows = false, scatters = false, metal = false;
    for (const auto &m : library) {
        require(!m.name.empty() && names.insert(m.name).second,
                "names must be unique and non-empty");
        require(!m.custom, "shipped materials are not custom");
        glows = glows || m.emission_strength > 0.F;
        scatters = scatters || m.subsurface > 0.F;
        metal = metal || m.metallic == 1.F;
    }
    require(glows && scatters && metal,
            "the library covers emission, subsurface and metals");

    // Studio sphere thumbnails react to PBR values and remain finite.
    dcc::BrushMaterial test;
    const auto matte = dcc::brush_material_preview(test);
    test.metallic = 1.F;
    const auto metallic = dcc::brush_material_preview(test);
    test.roughness = 0.1F;
    const auto polished = dcc::brush_material_preview(test);
    test.emission = {0.F, 1.F, 0.F};
    test.emission_strength = 5.F;
    const auto glowing = dcc::brush_material_preview(test);
    require(matte != metallic && metallic != polished && polished != glowing,
            "PBR channels change the sphere preview");
    require(matte.front()[3] == 0.F, "sphere corners are transparent");
    // The sized sphere the menus' texture uses: the small one at its size,
    // and a large one with a soft rim, opaque at the centre.
    const auto small =
        dcc::brush_material_preview(test, dcc::kBrushPreviewSize);
    require(std::equal(small.begin(), small.end(), glowing.begin()),
            "sized preview matches the fixed one");
    const auto large = dcc::brush_material_preview(test, 128);
    require(large.size() == 128U * 128U && large.front()[3] == 0.F &&
                large[64U * 128U + 64U][3] == 1.F,
            "large preview: transparent corner, opaque centre");
    for (const auto &pixel : glowing)
        for (const float value : pixel)
            require(std::isfinite(value) && value >= 0.F && value <= 1.F,
                    "preview is finite display RGBA");
    test.roughness = NAN;
    test.emission_strength = INFINITY;
    for (const auto &pixel : dcc::brush_material_preview(test))
        for (const float value : pixel)
            require(std::isfinite(value),
                    "invalid material cannot poison UI vertices");

    // A patterned surface: stripes of colour and height show on the sphere,
    // not one flat colour, and stay finite.
    {
        dcc::BrushMaterial flat;
        const auto stripes = [](const std::array<float, 3> &p) {
            const bool band = std::sin(p[0] * 20.F) > 0.F;
            dcc::BrushPreviewTexel t;
            t.base_color = band ? std::array<float, 3>{0.9F, 0.1F, 0.1F}
                                : std::array<float, 3>{0.1F, 0.1F, 0.9F};
            t.height = band ? 1.F : 0.F;
            return t;
        };
        const auto plain = dcc::brush_material_preview(flat, 64);
        const auto patterned = dcc::brush_material_preview(flat, 64, stripes);
        require(plain != patterned, "a surface changes the sphere");
        float reddest = 0.F, bluest = 0.F;
        for (const auto &pixel : patterned) {
            for (const float v : pixel)
                require(std::isfinite(v) && v >= 0.F && v <= 1.F,
                        "patterned preview is finite display RGBA");
            if (pixel[3] > 0.99F) {
                reddest = std::max(reddest, pixel[0] - pixel[2]);
                bluest = std::max(bluest, pixel[2] - pixel[0]);
            }
        }
        require(reddest > 0.2F && bluest > 0.2F,
                "both stripes' colours appear on the sphere");
        require(dcc::brush_material_preview(flat, 64, {}) == plain,
                "no surface draws the flat sphere");
    }

    // Round trip, with a tab in a name turned into a space.
    std::vector<dcc::BrushMaterial> mine(library.begin(), library.begin() + 3);
    mine[0].name = "My\tskin";
    const auto text = dcc::brush_materials_to_text(mine);
    const auto back = dcc::brush_materials_from_text(text + "garbage line\n");
    require(back.size() == 3, "three materials, the garbage line skipped");
    require(back[0].name == "My skin" && back[0].custom, "name and flag");
    for (std::size_t i = 0; i < 3; ++i) {
        require(std::abs(back[i].subsurface - mine[i].subsurface) < 1e-5F &&
                    std::abs(back[i].base_color[1] - mine[i].base_color[1]) <
                        1e-5F &&
                    std::abs(back[i].subsurface_scale -
                             mine[i].subsurface_scale) < 1e-6F,
                "values survive the file");
    }
    // Every shipped material is filed in the tree, with what it is for.
    for (const auto &m : library)
        require(!m.category.empty() && !m.uses.empty() &&
                    m.category.find("//") == std::string::npos &&
                    m.category.front() != '/' && m.category.back() != '/',
                "shipped materials have a category path and uses");
    // Category, tags and uses survive the file; a material saved without
    // a category (and an older file's line) files under Yours.
    {
        std::vector<dcc::BrushMaterial> filed(library.begin(),
                                              library.begin() + 2);
        filed[0].category = "Metal/My\tmetals";
        filed[0].tags = {"shiny", "armour"};
        filed[0].uses = "Knight helmets";
        filed[1].category.clear();
        filed[1].tags.clear();
        filed[1].uses.clear();
        const auto round = dcc::brush_materials_from_text(
            dcc::brush_materials_to_text(filed));
        require(round.size() == 2 && round[0].category == "Metal/My metals" &&
                    round[0].tags ==
                        std::vector<std::string>{"shiny", "armour"} &&
                    round[0].uses == "Knight helmets",
                "category, tags and uses round-trip");
        require(round[1].category == dcc::kYourMaterials,
                "no category files under Yours");
        const auto old = dcc::brush_materials_from_text(
            "Old\t0.5\t0.5\t0.5\t0.5\t0\t0\t0\t0\t0\t0\t1\t0.2\t0.1\t0.05\n");
        require(old.size() == 1 && old[0].category == dcc::kYourMaterials &&
                    old[0].uses.empty(),
                "an older file's line still loads, under Yours");
        require(dcc::brush_materials_from_text("Short\t0.5\t0.5\n").empty(),
                "a line missing numbers is skipped");
    }
    // Search: every word must match name, category, uses, tags or traits.
    {
        const auto find = [&](const char *name) -> const dcc::BrushMaterial & {
            for (const auto &m : library)
                if (m.name == name)
                    return m;
            require(false, "material missing");
            return library.front();
        };
        const auto &gold = find("Gold");
        require(dcc::brush_material_matches(gold, ""), "empty query matches");
        require(dcc::brush_material_matches(gold, "METAL treasure"),
                "case-free words across tags and traits");
        require(dcc::brush_material_matches(gold, "crowns polished"),
                "uses and category match");
        require(!dcc::brush_material_matches(gold, "metal glows"),
                "every word must match");
        require(dcc::brush_material_matches(find("Lava"), "glows"),
                "the glows trait");
        require(dcc::brush_material_matches(find("Wax"), "translucent"),
                "the translucent trait");
    }
    // Procedural library materials file by stem; unknown ones still file.
    require(dcc::procedural_material_info("rusted_steel").category ==
                "Metal/Corroded & worn",
            "a known procedural material is filed");
    require(dcc::procedural_material_info("mystery").category == "Patterned",
            "an unknown procedural material files under Patterned");
    std::cout << "brush materials: " << library.size() << " shipped\n";
    return 0;
}
