#include "dcc/brush_materials.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace dcc {
namespace {
BrushMaterial make(std::string name, std::array<float, 3> base, float rough,
                   float metal) {
    BrushMaterial m;
    m.name = std::move(name);
    m.base_color = base;
    m.roughness = rough;
    m.metallic = metal;
    return m;
}
BrushMaterial scattering(BrushMaterial m, float weight,
                         std::array<float, 3> radius, float scale) {
    m.subsurface = weight;
    m.subsurface_radius = radius;
    m.subsurface_scale = scale;
    return m;
}
BrushMaterial glowing(BrushMaterial m, std::array<float, 3> colour,
                      float strength) {
    m.emission = colour;
    m.emission_strength = strength;
    return m;
}

// Name, tree folder, what it is for, comma-separated tags.
struct Filing {
    const char *name, *category, *uses, *tags;
};
constexpr Filing kShippedInfo[]{
    {"Skin (light)", "Skin & Flesh/Skin",
     "Fair human skin: faces, hands, portrait busts", "human,portrait"},
    {"Skin (dark)", "Skin & Flesh/Skin",
     "Deep-toned human skin: faces, hands, portrait busts", "human,portrait"},
    {"Skin (pallid)", "Skin & Flesh/Skin",
     "Sickly or undead skin: ghouls, corpses, vampires", "undead,horror"},
    {"Bone", "Bone, Shell & Scale", "Skulls, horns, teeth, exposed ribs",
     "skeleton,ivory,horn"},
    {"Wax", "Plastic, Rubber & Wax",
     "Candles, wax figures, soft translucent props", "candle"},
    {"Jade", "Stone & Earth/Gems & glass",
     "Carved idols, jewellery, translucent stone", "gem,carving"},
    {"Marble", "Stone & Earth/Natural stone", "Statues, busts, columns",
     "statue,classical"},
    {"Moss", "Nature & Wood", "Overgrowth on rocks, ruins and roots",
     "plant,overgrowth"},
    {"Leather", "Fabric & Leather", "Straps, belts, armour padding, boots",
     "armour,strap"},
    {"Wood (oak)", "Nature & Wood", "Handles, furniture, staffs, carvings",
     "timber"},
    {"Clay (terracotta)", "Stone & Earth/Clay & ceramic",
     "Pots, tiles, a sculpting-clay look", "pottery"},
    {"Stone", "Stone & Earth/Natural stone",
     "Rocks, statues, plinths, dungeon walls", "rock"},
    {"Obsidian", "Stone & Earth/Gems & glass",
     "Volcanic glass, blades, dark polished stone", "glass,volcanic"},
    {"Gold", "Metal/Polished", "Jewellery, crowns, trim, coins",
     "jewellery,precious,treasure"},
    {"Silver", "Metal/Polished", "Cutlery, jewellery, bright trim",
     "jewellery,precious"},
    {"Copper", "Metal/Polished", "Pipes, coins, warm metal trim", "pipe"},
    {"Iron", "Metal/Raw & brushed", "Armour, weapons, tools, hardware",
     "armour,weapon"},
    {"Rust", "Metal/Corroded & worn", "Corrosion on iron, scabs on old metal",
     "corrosion,weathering"},
    {"Plastic (red)", "Plastic, Rubber & Wax", "Toys, casings, product shots",
     "toy,product"},
    {"Rubber (black)", "Plastic, Rubber & Wax", "Tyres, grips, seals, gaskets",
     "grip,tyre"},
    {"Lava", "Glow", "Molten rock, cracks of heat, embers",
     "fire,volcanic,heat"},
    {"Neon (cyan)", "Glow", "Signs, sci-fi lights, tubes", "sci-fi,light"},
    {"Bioluminescence", "Glow",
     "Deep-sea creatures, glowing fungi, spots on skin", "creature,deep sea"},
    {"Flesh (raw)", "Skin & Flesh/Flesh", "Wounds, exposed muscle, gore",
     "gore,horror,muscle"},
    {"Flesh (bruised)", "Skin & Flesh/Flesh",
     "Bruises, swollen or beaten flesh", "gore,horror"},
    {"Flesh (necrotic)", "Skin & Flesh/Flesh",
     "Rotting tissue, zombies, gangrene", "undead,gore,horror"},
    {"Membrane", "Skin & Flesh/Creature parts",
     "Wings, webbing, ears, thin backlit skin", "wing,web"},
    {"Tentacle", "Skin & Flesh/Creature parts",
     "Tentacles, cephalopod skin, eldritch limbs", "eldritch,cephalopod"},
    {"Chitin", "Bone, Shell & Scale", "Insect shells, carapaces, claws",
     "insect,armour,claw"},
    {"Eyeball", "Skin & Flesh/Creature parts", "Eyes, sclera, wet orbs",
     "eye,eldritch"},
    {"Mucus", "Fluids & Slime", "Slime trails, drool, wet coatings",
     "wet,gross"},
    {"Bile", "Fluids & Slime", "Acid, bile, sickly fluid pools", "wet,acid"},
    {"Void ink", "Fluids & Slime", "Ink, tar, black blood, cosmic voids",
     "eldritch,ink,tar"},
    {"Ichor (glowing)", "Glow", "Glowing blood, toxic ooze, wounds that shine",
     "eldritch,toxic,blood"},
    {"Abyssal glow", "Glow", "Deep-sea lures, cold magic, eldritch light",
     "eldritch,magic,deep sea"},
    {"Witch-light eye", "Glow", "Glowing eyes, lanterns, magic runes",
     "eye,magic"},
    {"Toy plastic (yellow)", "Cartoon & Candy",
     "Toys, cartoon props, bright plastic", "toy,plastic"},
    {"Toy plastic (blue)", "Cartoon & Candy",
     "Toys, cartoon props, bright plastic", "toy,plastic"},
    {"Bubblegum", "Cartoon & Candy", "Candy, cartoon flesh, pink gooey props",
     "candy"},
    {"Candy apple", "Cartoon & Candy", "Glossy candy coating, lacquered red",
     "candy,lacquer"},
    {"Gummy", "Cartoon & Candy", "Gummy sweets, jelly creatures",
     "candy,jelly"},
    {"Greasepaint white", "Cartoon & Candy", "Clown faces, theatrical makeup",
     "clown,makeup"},
    {"Toon sickly green", "Cartoon & Candy",
     "Cartoon monsters, toxic cel looks", "toon,monster"},
    {"Rubber-hose black", "Cartoon & Candy",
     "1930s cartoon limbs and outlines", "toon,vintage"},
};
// The procedural library (resources/materials), by file stem.
constexpr Filing kProceduralInfo[]{
    {"asphalt", "Stone & Earth/Built", "Roads, rooftops, rough tarmac",
     "road,tarmac"},
    {"barnacle_crust", "Bone, Shell & Scale",
     "Ship hulls, sea creatures, encrusted rock", "sea,crust"},
    {"brick_wall", "Stone & Earth/Built", "Walls, chimneys, ruins",
     "brick,wall"},
    {"bruised_flesh", "Skin & Flesh/Flesh",
     "Bruising, beaten or diseased flesh", "gore,horror"},
    {"brushed_aluminium", "Metal/Raw & brushed",
     "Appliances, sci-fi panels, machined parts", "sci-fi,machined"},
    {"candy_stripes", "Cartoon & Candy", "Candy canes, circus props, stripes",
     "candy,stripes,circus"},
    {"cast_iron", "Metal/Raw & brushed", "Pans, railings, heavy machinery",
     "iron,machinery"},
    {"ceramic_tiles", "Stone & Earth/Clay & ceramic",
     "Bathrooms, kitchens, tiled floors", "tile,floor"},
    {"chitin_plates", "Bone, Shell & Scale",
     "Insect armour, segmented carapaces", "insect,armour"},
    {"chrome", "Metal/Polished", "Bumpers, robots, mirror trim",
     "mirror,robot"},
    {"cobblestone", "Stone & Earth/Built", "Streets, paths, castle courtyards",
     "street,path"},
    {"concrete", "Stone & Earth/Built",
     "Bunkers, walls, plinths, brutalist forms", "wall,industrial"},
    {"copper_patina", "Metal/Corroded & worn",
     "Weathered statues, roofs, verdigris", "verdigris,weathering,statue"},
    {"eye_cluster", "Skin & Flesh/Creature parts",
     "Clusters of eyes, eldritch growths", "eye,eldritch"},
    {"fabric_weave", "Fabric & Leather", "Clothing, upholstery, sacks",
     "cloth,clothing"},
    {"felt_plush", "Fabric & Leather", "Plush toys, felt, soft props",
     "toy,plush,cloth"},
    {"forest_ground", "Nature & Wood", "Ground cover, dirt, leaf litter",
     "ground,dirt,plant"},
    {"galvanized_steel", "Metal/Raw & brushed",
     "Buckets, ducts, industrial sheet metal", "steel,industrial"},
    {"glossy_plastic", "Plastic, Rubber & Wax", "Product shots, casings, toys",
     "toy,product"},
    {"granite", "Stone & Earth/Natural stone",
     "Countertops, monuments, speckled rock", "rock,monument"},
    {"harlequin_diamonds", "Cartoon & Candy",
     "Jester costumes, circus patterns", "circus,clown,diamond"},
    {"iridescent_scales", "Bone, Shell & Scale",
     "Fish, dragons, reptiles, a rainbow sheen", "scales,dragon,fish"},
    {"leather", "Fabric & Leather", "Grained leather: straps, armour, saddles",
     "armour,strap"},
    {"marble", "Stone & Earth/Natural stone", "Veined marble: statues, floors",
     "statue,classical"},
    {"pallid_wet_skin", "Skin & Flesh/Skin", "Clammy undead or amphibian skin",
     "undead,wet,horror"},
    {"plasticine_thumbprints", "Cartoon & Candy",
     "A claymation look, hand-made figures", "clay,claymation"},
    {"polished_gold", "Metal/Polished", "Treasure, ornate trim, jewellery",
     "gold,treasure,jewellery"},
    {"polka_dot_toy", "Cartoon & Candy", "Toys, cartoon props, polka dots",
     "toy,dots"},
    {"rubber", "Plastic, Rubber & Wax", "Grips, tyres, textured rubber",
     "grip,tyre"},
    {"rusted_steel", "Metal/Corroded & worn", "Wrecks, old machinery, decay",
     "rust,corrosion,weathering"},
    {"sandstone", "Stone & Earth/Natural stone",
     "Desert ruins, cliffs, temples", "rock,desert"},
    {"sickly_cel_paint", "Cartoon & Candy",
     "Toon monsters, cel-shaded sickness", "toon,monster"},
    {"slate_tiles", "Stone & Earth/Built", "Roofs, floors, layered tiles",
     "tile,roof"},
    {"slime", "Fluids & Slime", "Slime, ooze, wet gooey coatings",
     "wet,ooze,gross"},
    {"stucco", "Stone & Earth/Built", "Plaster walls, villas, rough render",
     "plaster,wall"},
    {"sucker_skin", "Skin & Flesh/Creature parts",
     "Tentacle undersides, suckers", "eldritch,cephalopod"},
    {"terracotta", "Stone & Earth/Clay & ceramic",
     "Pots, roof tiles, figurines", "pottery"},
    {"veined_flesh", "Skin & Flesh/Flesh", "Veiny growths, organic horror",
     "gore,horror,veins"},
    {"wrinkled_membrane", "Skin & Flesh/Creature parts",
     "Folded wings, wrinkled hide, loose skin", "wing,wrinkles,eldritch"},
    {"wood_planks", "Nature & Wood", "Floors, crates, ships, fences",
     "timber,planks"},
    {"worn_painted_metal", "Metal/Corroded & worn",
     "Vehicles, props, chipped paint over metal", "paint,chipped,weathering"},
};

std::vector<std::string> split_tags(std::string_view text) {
    std::vector<std::string> out;
    while (!text.empty()) {
        const auto comma = text.find(',');
        auto word = text.substr(0, comma);
        while (!word.empty() && word.front() == ' ')
            word.remove_prefix(1);
        while (!word.empty() && word.back() == ' ')
            word.remove_suffix(1);
        if (!word.empty())
            out.emplace_back(word);
        if (comma == std::string_view::npos)
            break;
        text.remove_prefix(comma + 1);
    }
    return out;
}

// A field of the save file: no tabs or line breaks inside it.
std::string flat(std::string text) {
    std::replace(text.begin(), text.end(), '\t', ' ');
    std::replace(text.begin(), text.end(), '\n', ' ');
    std::replace(text.begin(), text.end(), '\r', ' ');
    return text;
}
} // namespace

BrushMaterialPreview brush_material_preview(const BrushMaterial &m) {
    BrushMaterialPreview out{};
    const auto sized = brush_material_preview(m, kBrushPreviewSize);
    std::copy(sized.begin(), sized.end(), out.begin());
    return out;
}

std::vector<std::array<float, 4>>
brush_material_preview(const BrushMaterial &m, int size) {
    return brush_material_preview(m, size, {});
}

std::vector<std::array<float, 4>>
brush_material_preview(const BrushMaterial &m, int size,
                       const BrushPreviewSurface &surface) {
    size = std::max(size, 1);
    const auto n_pixels =
        static_cast<std::size_t>(size) * static_cast<std::size_t>(size);
    std::vector<std::array<float, 4>> out(n_pixels, std::array<float, 4>{});
    const auto bounded = [](float v, float fallback) {
        return std::isfinite(v) ? std::clamp(v, 0.F, 1.F) : fallback;
    };
    const auto at = [size](int x, int y) {
        return static_cast<std::size_t>(y) * static_cast<std::size_t>(size) +
               static_cast<std::size_t>(x);
    };
    const auto sphere_normal = [size](int x, int y) {
        const float nx = (2.F * (float(x) + 0.5F) / float(size) - 1.F);
        const float ny = 1.F - 2.F * (float(y) + 0.5F) / float(size);
        const float r2 = nx * nx + ny * ny;
        return std::array<float, 4>{nx, ny, std::sqrt(std::max(0.F, 1.F - r2)),
                                    r2};
    };
    // A patterned surface: every pixel's own colour, roughness, metallic
    // and height, the height then tilting the shading normal by its slope.
    std::vector<BrushPreviewTexel> texels;
    if (surface) {
        texels.resize(n_pixels);
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x) {
                const auto n = sphere_normal(x, y);
                // Slightly past the rim too, so the slope there is defined.
                if (n[3] < 1.1F) {
                    const float len =
                        std::sqrt(std::max(n[3], 1e-6F) + n[2] * n[2]);
                    texels[at(x, y)] =
                        surface({n[0] / len, n[1] / len, n[2] / len});
                } else {
                    texels[at(x, y)] = {m.base_color, m.roughness, m.metallic,
                                        0.F};
                }
            }
    }
    // Key light (-.4, .5, .768), camera (0,0,1), normalized half vector.
    constexpr std::array<float, 3> light{-0.4F, 0.5F, 0.7681146F};
    constexpr std::array<float, 3> half{-0.212713F, 0.265891F, 0.940243F};
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            auto [nx, ny, nz, r2] = sphere_normal(x, y);
            if (r2 >= 1.F)
                continue;
            std::array<float, 3> base_color = m.base_color;
            float roughness = m.roughness, metallic = m.metallic;
            float cavity = 1.F;
            if (!texels.empty()) {
                const auto &t = texels[at(x, y)];
                base_color = t.base_color;
                roughness = t.roughness;
                metallic = t.metallic;
                const auto h = [&](int px, int py) {
                    return bounded(texels[at(std::clamp(px, 0, size - 1),
                                             std::clamp(py, 0, size - 1))]
                                       .height,
                                   0.F);
                };
                // Height per pixel, as a slope in sphere units.
                const float k = 0.12F * float(size);
                const float gx = (h(x + 1, y) - h(x - 1, y)) * 0.5F * k;
                const float gy = (h(x, y - 1) - h(x, y + 1)) * 0.5F * k;
                nx -= std::clamp(gx, -1.5F, 1.5F);
                ny -= std::clamp(gy, -1.5F, 1.5F);
                const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
                nx /= len;
                ny /= len;
                nz /= len;
                cavity = 0.7F + 0.3F * bounded(t.height, 0.5F);
            }
            const float rough = std::max(0.08F, bounded(roughness, 0.5F));
            const float metal = bounded(metallic, 0.F);
            const float alpha2 = rough * rough * rough * rough;
            const float nl =
                std::max(0.F, nx * light[0] + ny * light[1] + nz * light[2]);
            const float nh =
                std::max(0.F, nx * half[0] + ny * half[1] + nz * half[2]);
            const float nv = std::max(nz, 0.02F);
            const float denom = nh * nh * (alpha2 - 1.F) + 1.F;
            const float distribution = alpha2 / (3.14159265F * denom * denom);
            const float k = (rough + 1.F) * (rough + 1.F) / 8.F;
            const float geometry =
                nv / (nv * (1.F - k) + k) * nl / (nl * (1.F - k) + k);
            auto &pixel = out[at(x, y)];
            for (std::size_t c = 0; c < 3; ++c) {
                const float srgb = bounded(base_color[c], 0.8F);
                const float base =
                    srgb <= 0.04045F
                        ? srgb / 12.92F
                        : std::pow((srgb + 0.055F) / 1.055F, 2.4F);
                const float f0 = 0.04F * (1.F - metal) + base * metal;
                const float fresnel =
                    f0 + (1.F - f0) * std::pow(1.F - half[2], 5.F);
                const float specular = distribution * geometry * fresnel /
                                       std::max(0.001F, 4.F * nv * nl);
                const float strength =
                    std::isfinite(m.emission_strength)
                        ? std::clamp(m.emission_strength, 0.F, 10.F)
                        : 0.F;
                const float emission = bounded(m.emission[c], 0.F);
                const float linear =
                    cavity * (base * (1.F - metal) * (0.16F + nl * 0.8F) +
                              f0 * (0.12F + 0.3F * (1.F - rough))) +
                    specular * nl * 2.F + emission * emission * strength;
                const float mapped = linear / (1.F + linear);
                pixel[c] =
                    mapped <= 0.0031308F
                        ? 12.92F * mapped
                        : 1.055F * std::pow(mapped, 1.F / 2.4F) - 0.055F;
            }
            pixel[3] =
                std::clamp((1.F - std::sqrt(r2)) * float(size), 0.F, 1.F);
        }
    return out;
}

const std::vector<BrushMaterial> &default_brush_materials() {
    static const std::vector<BrushMaterial> library = [] {
        std::vector<BrushMaterial> list{
            // Organic: skin and the like scatter light under the surface.
            scattering(make("Skin (light)", {0.93F, 0.75F, 0.65F}, 0.45F, 0.F),
                       0.6F, {1.F, 0.35F, 0.2F}, 0.05F),
            scattering(make("Skin (dark)", {0.45F, 0.28F, 0.2F}, 0.45F, 0.F),
                       0.5F, {1.F, 0.35F, 0.2F}, 0.04F),
            scattering(make("Bone", {0.89F, 0.85F, 0.75F}, 0.6F, 0.F), 0.15F,
                       {1.F, 0.8F, 0.6F}, 0.02F),
            scattering(make("Wax", {0.95F, 0.88F, 0.7F}, 0.35F, 0.F), 0.8F,
                       {1.F, 0.6F, 0.3F}, 0.08F),
            scattering(make("Jade", {0.3F, 0.62F, 0.42F}, 0.2F, 0.F), 0.7F,
                       {0.3F, 1.F, 0.5F}, 0.1F),
            scattering(make("Marble", {0.92F, 0.91F, 0.88F}, 0.25F, 0.F), 0.3F,
                       {1.F, 1.F, 1.F}, 0.1F),
            scattering(make("Moss", {0.3F, 0.42F, 0.12F}, 0.95F, 0.F), 0.2F,
                       {0.5F, 1.F, 0.3F}, 0.02F),
            make("Leather", {0.35F, 0.2F, 0.12F}, 0.6F, 0.F),
            make("Wood (oak)", {0.55F, 0.38F, 0.22F}, 0.7F, 0.F),
            // Mineral.
            make("Clay (terracotta)", {0.72F, 0.38F, 0.24F}, 0.85F, 0.F),
            make("Stone", {0.5F, 0.5F, 0.48F}, 0.9F, 0.F),
            make("Obsidian", {0.04F, 0.04F, 0.05F}, 0.05F, 0.F),
            // Metals: colour is the reflection's tint.
            make("Gold", {1.F, 0.77F, 0.34F}, 0.25F, 1.F),
            make("Silver", {0.97F, 0.96F, 0.92F}, 0.15F, 1.F),
            make("Copper", {0.95F, 0.64F, 0.54F}, 0.3F, 1.F),
            make("Iron", {0.56F, 0.57F, 0.58F}, 0.65F, 1.F),
            make("Rust", {0.45F, 0.2F, 0.1F}, 0.9F, 0.F),
            // Manufactured.
            make("Plastic (red)", {0.8F, 0.1F, 0.1F}, 0.15F, 0.F),
            make("Rubber (black)", {0.05F, 0.05F, 0.05F}, 0.9F, 0.F),
            // Light sources.
            glowing(make("Lava", {0.15F, 0.05F, 0.03F}, 0.8F, 0.F),
                    {1.F, 0.35F, 0.05F}, 5.F),
            glowing(make("Neon (cyan)", {0.1F, 0.6F, 0.7F}, 0.3F, 0.F),
                    {0.1F, 0.9F, 1.F}, 4.F),
            scattering(glowing(make("Bioluminescence", {0.2F, 0.3F, 0.25F},
                                    0.4F, 0.F),
                               {0.3F, 1.F, 0.6F}, 2.F),
                       0.5F, {0.4F, 1.F, 0.7F}, 0.05F),
            // Eldritch: wet, translucent flesh and things that should not
            // glow.
            scattering(make("Flesh (raw)", {0.62F, 0.12F, 0.12F}, 0.3F, 0.F),
                       0.7F, {1.F, 0.25F, 0.15F}, 0.05F),
            scattering(
                make("Flesh (bruised)", {0.36F, 0.16F, 0.32F}, 0.4F, 0.F),
                0.55F, {0.9F, 0.3F, 0.5F}, 0.04F),
            scattering(
                make("Flesh (necrotic)", {0.38F, 0.42F, 0.30F}, 0.55F, 0.F),
                0.3F, {0.6F, 0.7F, 0.4F}, 0.03F),
            scattering(
                make("Skin (pallid)", {0.80F, 0.80F, 0.72F}, 0.35F, 0.F), 0.6F,
                {1.F, 0.5F, 0.4F}, 0.05F),
            scattering(make("Membrane", {0.86F, 0.52F, 0.50F}, 0.3F, 0.F),
                       0.9F, {1.F, 0.4F, 0.3F}, 0.12F),
            scattering(make("Tentacle", {0.40F, 0.16F, 0.42F}, 0.22F, 0.F),
                       0.6F, {0.9F, 0.4F, 1.F}, 0.06F),
            make("Chitin", {0.16F, 0.06F, 0.04F}, 0.12F, 0.F),
            scattering(make("Eyeball", {0.94F, 0.92F, 0.86F}, 0.05F, 0.F),
                       0.5F, {1.F, 0.5F, 0.4F}, 0.03F),
            scattering(make("Mucus", {0.66F, 0.74F, 0.40F}, 0.04F, 0.F), 0.85F,
                       {0.8F, 1.F, 0.4F}, 0.1F),
            scattering(make("Bile", {0.78F, 0.66F, 0.10F}, 0.08F, 0.F), 0.6F,
                       {1.F, 0.8F, 0.2F}, 0.06F),
            make("Void ink", {0.01F, 0.008F, 0.02F}, 0.04F, 0.F),
            glowing(make("Ichor (glowing)", {0.30F, 0.42F, 0.08F}, 0.15F, 0.F),
                    {0.55F, 1.F, 0.15F}, 3.F),
            glowing(make("Abyssal glow", {0.04F, 0.08F, 0.16F}, 0.3F, 0.F),
                    {0.15F, 0.45F, 1.F}, 3.F),
            glowing(make("Witch-light eye", {0.6F, 0.3F, 0.02F}, 0.05F, 0.F),
                    {1.F, 0.55F, 0.05F}, 6.F),
            // Surreal cartoon: toys, candy and greasepaint.
            make("Toy plastic (yellow)", {0.98F, 0.80F, 0.08F}, 0.18F, 0.F),
            make("Toy plastic (blue)", {0.10F, 0.32F, 0.86F}, 0.18F, 0.F),
            scattering(make("Bubblegum", {0.98F, 0.52F, 0.72F}, 0.3F, 0.F),
                       0.4F, {1.F, 0.5F, 0.7F}, 0.04F),
            make("Candy apple", {0.75F, 0.02F, 0.05F}, 0.03F, 0.F),
            scattering(make("Gummy", {0.98F, 0.45F, 0.06F}, 0.12F, 0.F), 0.9F,
                       {1.F, 0.6F, 0.2F}, 0.1F),
            make("Greasepaint white", {0.95F, 0.94F, 0.90F}, 0.6F, 0.F),
            make("Toon sickly green", {0.62F, 0.76F, 0.38F}, 0.55F, 0.F),
            make("Rubber-hose black", {0.03F, 0.03F, 0.03F}, 0.45F, 0.F),
        };
        for (auto &m : list)
            for (const auto &entry : kShippedInfo)
                if (m.name == entry.name) {
                    m.category = entry.category;
                    m.uses = entry.uses;
                    m.tags = split_tags(entry.tags);
                }
        return list;
    }();
    return library;
}

BrushMaterialInfo procedural_material_info(std::string_view stem) {
    for (const auto &entry : kProceduralInfo)
        if (stem == entry.name)
            return {entry.category, entry.uses, split_tags(entry.tags)};
    return {"Patterned", "A procedural library material", {}};
}

std::vector<std::string> brush_material_traits(const BrushMaterial &m) {
    std::vector<std::string> out;
    if (m.metallic >= 0.5F)
        out.emplace_back("metal");
    if (m.roughness <= 0.2F)
        out.emplace_back("glossy");
    else if (m.roughness >= 0.8F)
        out.emplace_back("matte");
    if (m.emission_strength > 0.F &&
        m.emission[0] + m.emission[1] + m.emission[2] > 0.F)
        out.emplace_back("glows");
    if (m.subsurface >= 0.2F)
        out.emplace_back("translucent");
    return out;
}

bool brush_material_matches(const BrushMaterial &m, std::string_view query) {
    std::string hay = m.name + ' ' + m.category + ' ' + m.uses;
    for (const auto &t : m.tags)
        hay += ' ' + t;
    for (const auto &t : brush_material_traits(m))
        hay += ' ' + t;
    const auto lower = [](std::string text) {
        for (auto &c : text)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return text;
    };
    hay = lower(std::move(hay));
    std::istringstream words{lower(std::string(query))};
    std::string word;
    while (words >> word)
        if (hay.find(word) == std::string::npos)
            return false;
    return true;
}

std::string brush_materials_to_text(std::span<const BrushMaterial> materials) {
    std::ostringstream out;
    out << std::setprecision(6);
    for (const auto &m : materials) {
        out << flat(m.name);
        const auto put = [&](float v) { out << '\t' << v; };
        for (const float v : m.base_color)
            put(v);
        put(m.roughness);
        put(m.metallic);
        for (const float v : m.emission)
            put(v);
        put(m.emission_strength);
        put(m.subsurface);
        for (const float v : m.subsurface_radius)
            put(v);
        put(m.subsurface_scale);
        std::string tags;
        for (const auto &t : m.tags)
            tags += (tags.empty() ? "" : ",") + t;
        out << '\t' << flat(m.category) << '\t' << flat(tags) << '\t'
            << flat(m.uses);
        out << '\n';
    }
    return out.str();
}

std::vector<BrushMaterial> brush_materials_from_text(std::string_view text) {
    std::vector<BrushMaterial> out;
    std::istringstream lines{std::string(text)};
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const auto tab = line.find('\t');
        if (tab == std::string::npos || tab == 0)
            continue;
        BrushMaterial m;
        m.name = line.substr(0, tab);
        m.custom = true;
        std::vector<std::string> fields;
        for (std::size_t at = tab + 1;;) {
            const auto next = line.find('\t', at);
            fields.push_back(line.substr(at, next - at));
            if (next == std::string::npos)
                break;
            at = next + 1;
        }
        std::array<float, 14> v{};
        bool ok = fields.size() >= v.size();
        for (std::size_t k = 0; ok && k < v.size(); ++k) {
            std::istringstream number(fields[k]);
            ok = static_cast<bool>(number >> v[k]) && std::isfinite(v[k]);
        }
        if (!ok)
            continue;
        const auto text_field = [&](std::size_t k) {
            return k < fields.size() ? fields[k] : std::string();
        };
        m.category = text_field(14);
        if (m.category.empty())
            m.category = kYourMaterials;
        m.tags = split_tags(text_field(15));
        m.uses = text_field(16);
        const auto unit = [](float x) { return std::clamp(x, 0.F, 1.F); };
        m.base_color = {unit(v[0]), unit(v[1]), unit(v[2])};
        m.roughness = unit(v[3]);
        m.metallic = unit(v[4]);
        m.emission = {unit(v[5]), unit(v[6]), unit(v[7])};
        m.emission_strength = std::clamp(v[8], 0.F, 10.F);
        m.subsurface = unit(v[9]);
        m.subsurface_radius = {unit(v[10]), unit(v[11]), unit(v[12])};
        m.subsurface_scale = std::clamp(v[13], 0.F, 1.F);
        out.push_back(std::move(m));
    }
    return out;
}

} // namespace dcc
