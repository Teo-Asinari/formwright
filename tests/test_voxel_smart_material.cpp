#include "dcc/sculpt_session.hpp"
#include "dcc/voxel_smart_material.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>

namespace {
void require(bool ok, const char *what) {
    if (!ok) {
        std::cerr << "voxel smart material: " << what << '\n';
        std::exit(1);
    }
}

// A 24-cell block with a groove two cells wide and four deep cut across its
// top, at voxel size 0.1: flat faces, convex edges, and a concave crease.
dcc::SparseVoxelVolume block() {
    dcc::SparseVoxelVolume v(0.1F);
    for (int z = 0; z < 24; ++z)
        for (int y = 0; y < 24; ++y)
            for (int x = 0; x < 24; ++x) {
                const bool groove = x >= 11 && x <= 12 && y >= 20;
                if (!groove)
                    v.set_density({x, y, z}, 1.F);
            }
    return v;
}

// The same block's outside with a soft density band, as sculpted clay has:
// relief takes hold where the band is, never on a hard 0/1 step.
dcc::SparseVoxelVolume soft_block() {
    dcc::SparseVoxelVolume v(0.1F);
    for (int z = -2; z < 26; ++z)
        for (int y = -2; y < 26; ++y)
            for (int x = -2; x < 26; ++x) {
                const auto in = [](int c) {
                    const float centre = float(c) + 0.5F;
                    return std::min(centre, 24.F - centre);
                };
                const float d = std::min({in(x), in(y), in(z)});
                const float density = dcc::sculpt_density_of(d);
                if (density > 0.F)
                    v.set_density({x, y, z}, density);
            }
    return v;
}

std::size_t find(const dcc::VoxelSurfaceMaps &s, dcc::VoxelCoord c) {
    for (std::size_t i = 0; i < s.cells.size(); ++i)
        if (s.cells[i] == c)
            return i;
    require(false, "expected surface cell missing");
    return 0;
}

dcc::MaterialGraph flat(std::array<float, 3> color) {
    dcc::MaterialGraph g;
    g.name = "flat";
    g.size = 64;
    const auto c =
        g.add("uniform",
              {{"color", std::vector<float>{color[0], color[1], color[2]}}});
    g.output("base_color", c);
    const auto r = g.add("uniform", {{"color", std::vector<float>{0.5F}}});
    g.output("roughness", r);
    return g;
}
} // namespace

int main(int argc, char **argv) {
    const auto volume = block();
    const auto s = dcc::measure_voxel_surface(volume);
    require(!s.cells.empty() && s.side * s.side >= s.cells.size() &&
                s.points.size() == s.cells.size(),
            "surface cells measured into a square map");
    require(std::abs(s.extent - 2.4F) < 0.25F, "extent is the block's side");

    // Top face centre, a top edge, the groove's floor.
    const auto top = find(s, {5, 23, 12});
    const auto edge = find(s, {23, 23, 12});
    const auto floor = find(s, {11, 19, 12});
    const auto &curv = s.maps.at("curvature");
    const auto &ao = s.maps.at("ambient_occlusion");
    const auto &wn = s.maps.at("world_normal");
    require(std::abs(curv.pixels[top] - 0.5F) < 0.08F, "flat face reads flat");
    require(curv.pixels[edge] > 0.6F, "a convex edge reads bright");
    require(curv.pixels[floor] < 0.4F, "the groove reads concave");
    require(ao.pixels[top] > 0.9F, "an open face is unoccluded");
    require(ao.pixels[floor] < ao.pixels[top] - 0.2F,
            "the groove floor is occluded");
    require(wn.pixels[top * 4 + 1] > 0.95F, "the top face's normal is up");
    require(s.maps.at("thickness").pixels[top] > 0.3F,
            "a solid block reads thick");

    // Red on convex edges over blue: wear lands on the edges only.
    dcc::SmartMaterial worn;
    worn.name = "Edge wear";
    dcc::SmartLayer base;
    base.name = "Blue";
    base.fill = flat({0.1F, 0.2F, 0.9F});
    worn.layers.push_back(base);
    dcc::SmartLayer wear;
    wear.name = "Red";
    wear.fill = flat({0.9F, 0.1F, 0.1F});
    dcc::MaterialGraph mask;
    mask.name = "edges";
    const auto mask_in = mask.add(
        "input", {{"name", std::string("curvature")}, {"default", 0.5F}});
    const auto scan =
        mask.add("histogram_scan", {{"position", 0.4F}, {"contrast", 0.9F}},
                 {{"input", mask_in}});
    mask.output("mask", scan);
    dcc::MaskEffect effect;
    effect.kind = dcc::MaskEffectKind::generator;
    effect.generator = mask;
    wear.mask = dcc::MaskStack{0.F, {effect}};
    worn.layers.push_back(wear);
    const dcc::SparseVoxelMaterial none;
    const dcc::VoxelPbr plain{};
    const auto laid =
        dcc::apply_smart_material_to_voxels(worn, s, none, plain);
    require(laid.size() == s.cells.size(), "every surface cell is laid");
    std::map<dcc::VoxelCoord, dcc::VoxelPbr> at(laid.begin(), laid.end());
    require(at.at({23, 23, 12}).color[0] > 180 &&
                at.at({23, 23, 12}).color[2] < 80,
            "the edge is worn red");
    require(at.at({5, 23, 12}).color[2] > 180 &&
                at.at({5, 23, 12}).color[0] < 80,
            "the flat face stays blue");
    require(at.at({5, 23, 12}).roughness == 128, "roughness laid");

    // Noise before the maps is read in 3D: it varies over the surface,
    // the same on every run.
    dcc::SmartMaterial noisy;
    dcc::SmartLayer speckle;
    speckle.fill = flat({0.5F, 0.5F, 0.5F});
    auto &sg = *speckle.fill;
    const auto speckle_noise =
        sg.add("perlin_noise", {{"scale", 4.F}, {"seed", 3.F}});
    const auto curv_in = sg.add(
        "input", {{"name", std::string("curvature")}, {"default", 0.5F}});
    const auto mix =
        sg.add("blend", {{"mode", std::string("multiply")}},
               {{"background", speckle_noise}, {"foreground", curv_in}});
    sg.outputs["base_color"] = mix;
    noisy.layers.push_back(speckle);
    const auto first =
        dcc::apply_smart_material_to_voxels(noisy, s, none, plain);
    const auto again =
        dcc::apply_smart_material_to_voxels(noisy, s, none, plain);
    std::set<int> values;
    for (std::size_t i = 0; i < first.size(); ++i) {
        require(first[i].second == again[i].second, "deterministic");
        values.insert(first[i].second.color[0]);
    }
    require(values.size() > 20, "noise varies over the surface");

    // Written into a sculpt as one undo step.
    dcc::SculptSession session(block());
    require(session.write_material(laid), "written");
    require(session.material().sample({23, 23, 12}) != nullptr &&
                session.material().sample({23, 23, 12})->color[0] > 180,
            "the session holds the wear");
    require(session.undo(), "one undo step");
    require(session.material().sample({23, 23, 12}) == nullptr,
            "undo takes it back");

    // A fill's height becomes relief: a bumpy top layer on the edges only.
    {
        dcc::SmartMaterial bumpy = worn;
        auto &upper = bumpy.layers.back();
        const auto bumps =
            upper.fill->add("perlin_noise", {{"scale", 8.F}, {"seed", 5.F}});
        upper.fill->output("height", bumps);
        const auto laid_relief = dcc::lay_smart_material_on_voxels(bumpy, s);
        require(static_cast<bool>(laid_relief.relief) &&
                    laid_relief.relief_depth > 0.F,
                "a height output gives relief");
        const auto on = [&](std::size_t i) {
            return laid_relief.relief(s.points[i]);
        };
        require(on(edge) && on(edge)->second > 0.9F,
                "the height layer covers the worn edge");
        require(on(top) && on(top)->second < 0.1F,
                "and leaves the flat face's relief alone");
        std::set<int> heights;
        for (std::size_t i = 0; i < s.cells.size(); ++i)
            if (const auto v = on(i); v && v->second > 0.9F)
                heights.insert(static_cast<int>(v->first * 100.F));
        require(heights.size() > 5, "the relief follows the fill's height");
        require(!dcc::lay_smart_material_on_voxels(worn, s).relief,
                "no height output, no relief");

        dcc::SculptSession bumped(soft_block());
        dcc::SculptSession::SurfaceReliefLay lay{laid_relief.relief,
                                                 laid_relief.relief_depth};
        require(bumped.write_material(laid_relief.cells, &lay),
                "written with relief");
        require(!bumped.relief().empty(), "the session holds the relief");
        require(bumped.undo() && bumped.relief().empty() &&
                    bumped.material().sample({23, 23, 12}) == nullptr,
                "one undo takes back relief and colour together");
    }

    // Neighbour-reading nodes after a map read run over the surface.
    {
        // Red of each cell for a one-layer fill whose colour is `build`'s
        // node applied to the curvature map.
        const auto red = [&](const auto &build) {
            dcc::SmartMaterial m;
            dcc::SmartLayer layer;
            layer.fill = flat({0.F, 0.F, 0.F});
            auto &g = *layer.fill;
            const auto in = g.add("input", {{"name", std::string("curvature")},
                                            {"default", 0.5F}});
            g.outputs["base_color"] = build(g, in);
            m.layers.push_back(layer);
            std::map<dcc::VoxelCoord, int> out;
            for (const auto &[cell, value] :
                 dcc::lay_smart_material_on_voxels(m, s).cells)
                out[cell] = value.color[0];
            return out;
        };
        const auto unfiltered = red(
            [](dcc::MaterialGraph &, const std::string &in) { return in; });
        const auto blurred =
            red([](dcc::MaterialGraph &g, const std::string &in) {
                return g.add("blur", {{"radius", 0.1F}}, {{"input", in}});
            });
        const dcc::VoxelCoord near_edge{20, 23, 12}; // three cells in
        require(blurred.at({23, 23, 12}) < unfiltered.at({23, 23, 12}) - 10,
                "blur softens the edge's peak");
        require(blurred.at(near_edge) > unfiltered.at(near_edge) + 5,
                "and spreads it onto the face beside it");
        require(
            std::abs(blurred.at({5, 23, 12}) - unfiltered.at({5, 23, 12})) < 6,
            "a flat face far from edges stays as it was");

        const auto warped =
            red([](dcc::MaterialGraph &g, const std::string &in) {
                const auto noise =
                    g.add("perlin_noise", {{"scale", 3.F}, {"seed", 2.F}});
                return g.add("warp", {{"intensity", 40.F}},
                             {{"input", in}, {"gradient", noise}});
            });
        int moved = 0, lo = 255, hi = 0;
        for (const auto &[cell, v] : unfiltered) {
            lo = std::min(lo, v);
            hi = std::max(hi, v);
        }
        bool inside_range = true;
        for (const auto &[cell, v] : warped) {
            moved += v != unfiltered.at(cell) ? 1 : 0;
            inside_range = inside_range && v >= lo - 1 && v <= hi + 1;
        }
        require(moved > 100, "warp moves values along the surface");
        require(inside_range, "warp only moves values, never invents them");

        const auto edges = red([](dcc::MaterialGraph &g,
                                  const std::string &in) {
            return g.add("edge_detect", {{"width", 0.02F}, {"contrast", 4.F}},
                         {{"input", in}});
        });
        require(edges.at({5, 23, 12}) < 20,
                "edge detect: dark on a flat face");
        int brightest = 0;
        for (int x = 19; x <= 23; ++x)
            brightest = std::max(brightest, edges.at({x, 23, 12}));
        require(
            brightest > 60,
            "edge detect: bright beside the edge, where curvature changes");
    }

    // Transform on voxels: a cell's place across the plane it faces, moved
    // as the image node moves UVs, read back from the surface there.
    {
        const auto red_of = [&](std::optional<std::vector<float>> offset) {
            dcc::SmartMaterial m;
            dcc::SmartLayer layer;
            layer.fill = flat({0.F, 0.F, 0.F});
            auto &g = *layer.fill;
            std::string out =
                g.add("input",
                      {{"name", std::string("position")}, {"default", 0.5F}});
            if (offset)
                out = g.add("transform", {{"offset", *offset}},
                            {{"input", out}});
            g.outputs["base_color"] = out;
            m.layers.push_back(layer);
            std::map<dcc::VoxelCoord, int> reds;
            for (const auto &[cell, value] :
                 dcc::lay_smart_material_on_voxels(m, s).cells)
                reds[cell] = value.color[0];
            return reds;
        };
        const auto still = red_of(std::nullopt);
        const auto same = red_of(std::vector<float>{0.F, 0.F});
        const auto moved = red_of(std::vector<float>{0.1F, 0.F});
        const dcc::VoxelCoord on_top{6, 23, 6};
        require(std::abs(same.at(on_top) - still.at(on_top)) <= 2,
                "an identity transform changes nothing");
        // A tenth of a tile (2.4 cells) back along x on the top face: the
        // position map's red there is about 25 lower.
        const int drop = still.at(on_top) - moved.at(on_top);
        require(drop > 15 && drop < 35,
                "an offset moves the map across the face");
    }

    // Normal, curvature and occlusion filters over the surface.
    {
        // Each cell's colour for a fill whose colour is `node` (with
        // `params`) applied to map `map`.
        const auto colour =
            [&](const char *map, const char *node,
                std::map<std::string, dcc::GraphValue> params) {
                dcc::SmartMaterial m;
                dcc::SmartLayer layer;
                layer.fill = flat({0.F, 0.F, 0.F});
                auto &g = *layer.fill;
                const auto in = g.add(
                    "input", {{"name", std::string(map)}, {"default", 0.5F}});
                g.outputs["base_color"] =
                    g.add(node, std::move(params), {{"input", in}});
                m.layers.push_back(layer);
                std::map<dcc::VoxelCoord, std::array<std::uint8_t, 4>> out;
                for (const auto &[cell, value] :
                     dcc::lay_smart_material_on_voxels(m, s).cells)
                    out[cell] = value.color;
                return out;
            };
        const dcc::VoxelCoord flat_top{5, 23, 12}, at_edge{23, 23, 12};
        const auto ridges = colour("curvature", "curvature",
                                   {{"radius", 0.05F}, {"intensity", 4.F}});
        require(std::abs(int(ridges.at(flat_top)[0]) - 128) < 8,
                "curvature filter: a flat stretch reads 0.5");
        require(ridges.at(at_edge)[0] > ridges.at(flat_top)[0] + 15,
                "curvature filter: the edge's peak stands out");

        const auto level =
            colour("curvature", "normal_from_height", {{"intensity", 0.2F}});
        require(std::abs(int(level.at(flat_top)[0]) - 128) < 4 &&
                    level.at(flat_top)[2] > 250,
                "normal from a level height points straight out");
        const auto sloped =
            colour("position", "normal_from_height", {{"intensity", 1.F}});
        require(sloped.at(flat_top)[0] < 120,
                "normal from a rising height tips against the rise");

        // Beside the bright edge the curvature map is lower than what
        // surrounds it: higher ground there darkens it, as in an image.
        const auto shade = colour("curvature", "ambient_occlusion",
                                  {{"radius", 0.05F}, {"intensity", 20.F}});
        require(shade.at(flat_top)[0] > 240,
                "occlusion filter: open on a flat face");
        int darkest = 255;
        for (int x = 19; x <= 22; ++x)
            darkest = std::min(darkest, int(shade.at({x, 23, 12})[0]));
        require(darkest < int(shade.at(flat_top)[0]) - 10,
                "occlusion filter: darker below higher ground");
    }

    // Every shipped smart material runs on voxels.
    if (argc > 1) {
        std::size_t ran = 0;
        for (const auto &entry :
             std::filesystem::directory_iterator(argv[1])) {
            if (entry.path().extension() != ".json")
                continue;
            std::ifstream file(entry.path(), std::ios::binary);
            std::ostringstream text;
            text << file.rdbuf();
            const auto material = dcc::smart_material_from_json(text.str());
            const auto cells =
                dcc::apply_smart_material_to_voxels(material, s, none, plain);
            require(cells.size() == s.cells.size(), "shipped material laid");
            std::set<int> reds;
            for (const auto &[cell, value] : cells)
                reds.insert(value.color[0]);
            require(reds.size() > 1,
                    "shipped material is not one flat colour");
            ++ran;
        }
        require(ran >= 15, "all shipped smart materials ran");
        std::cout << "voxel smart material: " << ran << " shipped ran, ";
    }
    std::cout << s.cells.size() << " surface cells\n";
    return 0;
}
