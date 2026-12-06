#pragma once
#include "dcc/world_graph.hpp"
#include <string>
#include <vector>

struct WorldNodeCase {
    std::string name, json;
};
inline std::vector<WorldNodeCase> world_node_cases() {
    std::vector<WorldNodeCase> cases;
    const auto add = [&](std::string name, std::string type,
                         std::string params, std::string output = {}) {
        cases.push_back({std::move(name),
                         R"({"nodes":{"coords":{"type":"combine",
            "r":0.31,"g":0.72,"b":-0.18},
            "gain":{"type":"value","value":0.7},
            "n":{"type":")" + type +
                             "\"" + params + R"(},
            "out":{"type":"output","input":"n)" +
                             (output.empty() ? "" : ":" + output) + "\"}}}"});
    };
    add("stars", "stars",
        R"(,"density":0.5,"brightness":20,"size":1.3,"seed":7)");
    const std::vector<std::string> primitives{"direction",
                                              "value",
                                              "smoothstep",
                                              "clamp",
                                              "hsv",
                                              "separate",
                                              "combine",
                                              "angle",
                                              "transform",
                                              "plane",
                                              "swirl",
                                              "warp",
                                              "gradient_texture",
                                              "wave",
                                              "magic",
                                              "checker",
                                              "brick",
                                              "white_noise",
                                              "invert",
                                              "gamma",
                                              "bright_contrast",
                                              "rgb_to_bw",
                                              "blackbody",
                                              "wavelength",
                                              "vector_rotate",
                                              "noise",
                                              "voronoi"};
    for (const auto &type : primitives) {
        std::string params;
        for (const auto &p : dcc::world::node_params(type)) {
            if (p.name == "vector")
                params += ",\"vector\":\"coords\"";
            if (p.name == "input")
                params += ",\"input\":\"coords\"";
            if (p.name == "value")
                params += ",\"value\":0.4";
        }
        const auto outputs = dcc::world::node_outputs(type);
        for (const auto &out : outputs)
            add(type + ":" + out.name, type, params, out.name);
    }
    for (const auto &type : {"math", "vector_math"})
        for (const auto &op : dcc::world::word_choices(type, "op")) {
            const std::string params =
                ",\"op\":\"" + op +
                "\",\"a\":[0.3,0.7,0.2],\"b\":[0.1,0.4,0.8]";
            add(std::string(type) + ":" + op, type, params);
            if (std::string(type) == "vector_math")
                add(std::string(type) + ":" + op + ":value", type, params,
                    "value");
        }
    for (const auto &mode :
         dcc::world::word_choices("gradient_texture", "gradient_type"))
        add("gradient:" + mode, "gradient_texture",
            ",\"vector\":\"coords\",\"gradient_type\":\"" + mode + "\"");
    for (const auto &mode : {"saw", "triangle", "sine"})
        add(std::string("wave:") + mode, "wave",
            std::string(",\"vector\":\"coords\",\"wave_type\":\"rings\","
                        "\"profile\":\"") +
                mode + "\",\"distortion\":0.4,\"direction\":\"y\"");
    for (const int depth : {0, 1, 5, 10})
        add("magic:" + std::to_string(depth), "magic",
            ",\"vector\":\"coords\",\"depth\":" + std::to_string(depth));
    for (const auto &mode : {"axis_angle", "x", "y", "z"})
        add(std::string("rotation:") + mode, "vector_rotate",
            std::string(",\"vector\":\"coords\",\"rotation_type\":\"") + mode +
                "\",\"angle\":35,\"center\":[0.2,0.1,0.3],\"axis\":[1,2,3],"
                "\"invert\":1");
    add("linked HSV", "hsv",
        ",\"input\":\"coords\",\"hue\":\"gain\",\"saturation\":\"gain\","
        "\"value\":\"gain\"");
    add("linked noise", "noise",
        ",\"vector\":\"coords\",\"scale\":\"gain\",\"detail\":4,\"billow\":0."
        "8,\"distortion\":0.2",
        "color");
    add("linked brick", "brick",
        ",\"vector\":\"coords\",\"color1\":\"coords\",\"mortar_smooth\":0.4,"
        "\"bias\":0.3",
        "fac");
    add("linked shader", "emission",
        ",\"color\":\"coords\",\"strength\":\"gain\"");
    cases.push_back({"direction mapping noise", R"({"nodes":{
      "map":{"type":"transform","turn":35,"tilt":20,"offset":[0.13,0.2,0.3]},
      "n":{"type":"noise","vector":"map","seed":3,"billow":0.8},
      "out":{"type":"output","input":"n:color","rotation":15}}})"});
    add("linked Voronoi", "voronoi",
        ",\"vector\":\"coords\",\"scale\":\"gain\",\"seed\":3", "position");
    add("linked range", "map_range",
        ",\"input\":\"coords\",\"from_max\":\"gain\",\"to_max\":2");
    cases.push_back({"shader controls", R"({"nodes":{
      "v":{"type":"value","value":0.4},
      "a":{"type":"rgb","color":[0.2,0.3,0.4]},
      "b":{"type":"background","color":"a","strength":"v"},
      "m":{"type":"mix_shader","a":"a","b":"b","fac":"v"},
      "out":{"type":"output","input":"m","strength":"v"}}})"});
    return cases;
}
