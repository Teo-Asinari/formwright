// Python face of dcc::MaterialGraph: build procedural materials as programs.
//
//   import _andcc_material as mat
//   g = mat.Graph("Rust", size=1024)
//   clouds = g.node("perlin_noise", scale=3, seed=4)
//   mask = g.node("histogram_scan", input=clouds, position=0.4)
//   g.output("roughness", mask)
//   g.save_pngs("out/")
//
// Keyword arguments that name one of the node type's input ports connect a
// node (by the id `node` returned); every other keyword is a parameter.
#include "dcc/material_graph.hpp"
#include "dcc/smart_material.hpp"

#include <nanobind/nanobind.h>
#include <nanobind/stl/filesystem.h>
#include <nanobind/stl/map.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace nb = nanobind;

namespace {

dcc::GraphValue to_value(const std::string &key, nb::handle value) {
    if (nb::isinstance<nb::str>(value))
        return nb::cast<std::string>(value);
    if (nb::isinstance<nb::bool_>(value))
        return nb::cast<bool>(value) ? 1.F : 0.F;
    if (nb::isinstance<nb::int_>(value) || nb::isinstance<nb::float_>(value))
        return nb::cast<float>(value);
    if (nb::isinstance<nb::list>(value) || nb::isinstance<nb::tuple>(value)) {
        std::vector<float> list;
        for (nb::handle item : value)
            list.push_back(nb::cast<float>(item));
        return list;
    }
    throw nb::type_error(("parameter '" + key +
                          "' must be a number, a string or a list of numbers")
                             .c_str());
}

nb::object from_value(const dcc::GraphValue &value) {
    if (const auto *f = std::get_if<float>(&value))
        return nb::float_(*f);
    if (const auto *s = std::get_if<std::string>(&value))
        return nb::str(s->c_str());
    nb::list list;
    for (const float f : std::get<std::vector<float>>(value))
        list.append(nb::float_(f));
    return list;
}

struct PyImage {
    dcc::GraphImage image;
    [[nodiscard]] nb::bytes pixels() const {
        return nb::bytes(image.pixels.data(),
                         image.pixels.size() * sizeof(float));
    }
    [[nodiscard]] std::vector<float> texel(std::int64_t x,
                                           std::int64_t y) const {
        const auto rgba = image.rgba(x, y);
        return {rgba.begin(), rgba.end()};
    }
    void save_png(const std::filesystem::path &path) const {
        dcc::write_graph_image_png(image, path.string());
    }
};

dcc::GraphInputs to_inputs(const std::optional<nb::dict> &inputs) {
    dcc::GraphInputs result;
    if (!inputs)
        return result;
    for (auto [key, value] : *inputs)
        result[nb::cast<std::string>(key)] = nb::cast<PyImage>(value).image;
    return result;
}

class PyGraph {
  public:
    explicit PyGraph(std::string name, std::uint32_t size) {
        graph_.name = std::move(name);
        graph_.size = size;
    }
    explicit PyGraph(dcc::MaterialGraph graph) : graph_(std::move(graph)) {}

    std::string node(const std::string &type, std::optional<std::string> id,
                     const nb::kwargs &kwargs) {
        const auto *spec = dcc::find_material_node_spec(type);
        if (spec == nullptr)
            throw nb::value_error(
                ("unknown node type '" + type + "'").c_str());
        std::map<std::string, dcc::GraphValue> params;
        std::map<std::string, std::string> inputs;
        for (auto [key, value] : kwargs) {
            const auto name = nb::cast<std::string>(key);
            if (std::ranges::find(spec->inputs, name) != spec->inputs.end()) {
                if (value.is_none())
                    continue;
                inputs[name] = nb::cast<std::string>(value);
            } else {
                params[name] = to_value(name, value);
            }
        }
        const auto made =
            graph_.add(type, std::move(params), std::move(inputs),
                       id.value_or(std::string{}));
        try {
            dcc::validate_material_graph(graph_);
        } catch (...) {
            graph_.nodes.pop_back();
            throw;
        }
        return made;
    }

    void output(const std::string &name, const std::string &node) {
        if (graph_.find(node) == nullptr)
            throw nb::value_error(("no node '" + node + "'").c_str());
        graph_.output(name, node);
    }

    [[nodiscard]] std::map<std::string, PyImage>
    render(std::optional<std::uint32_t> size,
           const std::optional<nb::dict> &inputs) const {
        const auto images = dcc::render_material_graph(
            graph_, size.value_or(graph_.size), to_inputs(inputs));
        std::map<std::string, PyImage> result;
        for (const auto &[name, image] : images)
            result[name] = PyImage{image};
        return result;
    }

    [[nodiscard]] PyImage render_node(const std::string &node,
                                      std::optional<std::uint32_t> size,
                                      const std::optional<nb::dict> &inputs) {
        return PyImage{dcc::render_material_node(
            graph_, node, size.value_or(graph_.size), to_inputs(inputs))};
    }

    [[nodiscard]] std::vector<std::filesystem::path>
    save_pngs(const std::filesystem::path &directory,
              std::optional<std::uint32_t> size,
              const std::optional<nb::dict> &inputs) const {
        std::filesystem::create_directories(directory);
        std::vector<std::filesystem::path> written;
        for (const auto &[name, image] : render(size, inputs)) {
            written.push_back(directory / (name + ".png"));
            image.save_png(written.back());
        }
        return written;
    }

    [[nodiscard]] nb::list nodes() const {
        nb::list list;
        for (const auto &n : graph_.nodes) {
            nb::dict params;
            for (const auto &[k, v] : n.params)
                params[k.c_str()] = from_value(v);
            nb::dict entry;
            entry["id"] = n.id;
            entry["type"] = n.type;
            entry["params"] = params;
            entry["inputs"] = n.inputs;
            list.append(entry);
        }
        return list;
    }

    dcc::MaterialGraph graph_;
};

} // namespace

NB_MODULE(_andcc_material, m) {
    m.doc() = "Procedural PBR material graphs (Substance Designer style).";

    nb::class_<PyImage>(m, "Image")
        .def_prop_ro("width", [](const PyImage &i) { return i.image.width; })
        .def_prop_ro("height", [](const PyImage &i) { return i.image.height; })
        .def_prop_ro("channels",
                     [](const PyImage &i) { return i.image.channels; })
        .def_prop_ro("pixels", &PyImage::pixels,
                     "row-major float32 bytes, row 0 at v = 0")
        .def("texel", &PyImage::texel, nb::arg("x"), nb::arg("y"),
             "RGBA at a texel; coordinates wrap")
        .def("save_png", &PyImage::save_png, nb::arg("path"))
        .def_static(
            "constant",
            [](std::uint32_t width, std::uint32_t height, float value) {
                return PyImage{dcc::GraphImage(width, height, 1, value)};
            },
            nb::arg("width"), nb::arg("height"), nb::arg("value"),
            "a gray image, e.g. a stand-in baked map")
        .def_static(
            "from_floats",
            [](std::uint32_t width, std::uint32_t height,
               std::uint32_t channels, std::vector<float> values) {
                if (channels != 1 && channels != 4)
                    throw nb::value_error("channels must be 1 or 4");
                if (values.size() !=
                    static_cast<std::size_t>(width) * height * channels)
                    throw nb::value_error("wrong number of values");
                dcc::GraphImage image(width, height, channels);
                image.pixels = std::move(values);
                return PyImage{std::move(image)};
            },
            nb::arg("width"), nb::arg("height"), nb::arg("channels"),
            nb::arg("values"));

    nb::class_<PyGraph>(m, "Graph")
        .def(nb::init<std::string, std::uint32_t>(), nb::arg("name") = "",
             nb::arg("size") = 512)
        .def_static(
            "from_json",
            [](const std::string &text) {
                return PyGraph{dcc::material_graph_from_json(text)};
            },
            nb::arg("text"))
        .def_static(
            "load",
            [](const std::filesystem::path &path) {
                const nb::object io = nb::module_::import_("pathlib");
                const auto text = nb::cast<std::string>(
                    io.attr("Path")(path.string()).attr("read_text")());
                return PyGraph{dcc::material_graph_from_json(text)};
            },
            nb::arg("path"))
        .def_prop_rw(
            "name", [](const PyGraph &g) { return g.graph_.name; },
            [](PyGraph &g, std::string name) {
                g.graph_.name = std::move(name);
            })
        .def_prop_rw(
            "size", [](const PyGraph &g) { return g.graph_.size; },
            [](PyGraph &g, std::uint32_t size) { g.graph_.size = size; })
        .def("node", &PyGraph::node, nb::arg("type"), nb::kw_only(),
             nb::arg("id") = nb::none(), nb::arg("kwargs"),
             "add a node; returns its id")
        .def("output", &PyGraph::output, nb::arg("name"), nb::arg("node"))
        .def_prop_ro("outputs",
                     [](const PyGraph &g) { return g.graph_.outputs; })
        .def_prop_ro("nodes", &PyGraph::nodes)
        .def("to_json",
             [](const PyGraph &g) {
                 return dcc::material_graph_to_json(g.graph_);
             })
        .def(
            "save",
            [](const PyGraph &g, const std::filesystem::path &path) {
                const nb::object io = nb::module_::import_("pathlib");
                io.attr("Path")(path.string())
                    .attr("write_text")(dcc::material_graph_to_json(g.graph_));
            },
            nb::arg("path"))
        .def("hash",
             [](const PyGraph &g) {
                 return dcc::material_graph_hash(g.graph_);
             })
        .def("render", &PyGraph::render, nb::arg("size") = nb::none(),
             nb::arg("inputs") = nb::none(),
             "render every output; returns {name: Image}")
        .def("render_node", &PyGraph::render_node, nb::arg("node"),
             nb::arg("size") = nb::none(), nb::arg("inputs") = nb::none())
        .def("save_pngs", &PyGraph::save_pngs, nb::arg("directory"),
             nb::arg("size") = nb::none(), nb::arg("inputs") = nb::none());

    m.def(
        "mask_generators",
        [] {
            nb::dict result;
            for (const auto &preset : dcc::mask_generator_library())
                result[preset.name] = PyGraph{preset.build()};
            return result;
        },
        "the built-in smart-mask generators, {name: Graph}");
    m.def(
        "check_smart_material",
        [](const std::string &text) {
            return dcc::smart_material_from_json(text).name;
        },
        nb::arg("text"),
        "validate a formwright.smart_material/1 document; returns its name");
    m.def(
        "render_smart_material_preview",
        [](const std::string &text, std::uint32_t size) {
            return PyImage{dcc::render_smart_material_preview(
                dcc::smart_material_from_json(text), size,
                dcc::material_preview_inputs(size))};
        },
        nb::arg("text"), nb::arg("size") = 256,
        "base colour of a smart material on the preview swatch");
    m.def(
        "preview_inputs",
        [](std::uint32_t size) {
            nb::dict result;
            for (auto &[name, image] : dcc::material_preview_inputs(size))
                result[name.c_str()] = PyImage{std::move(image)};
            return result;
        },
        nb::arg("size"),
        "stand-in baked maps of a swatch, to pass as render(inputs=...)");
    m.def(
        "catalog",
        [] {
            nb::list list;
            for (const auto &spec : dcc::material_node_catalog()) {
                nb::dict params;
                for (const auto &p : spec.params) {
                    nb::dict entry;
                    entry["default"] = from_value(p.fallback);
                    entry["doc"] = p.doc;
                    if (!p.choices.empty())
                        entry["choices"] = p.choices;
                    params[p.name.c_str()] = entry;
                }
                nb::dict entry;
                entry["type"] = spec.type;
                entry["category"] = spec.category;
                entry["inputs"] = spec.inputs;
                entry["params"] = params;
                entry["doc"] = spec.doc;
                list.append(entry);
            }
            return list;
        },
        "every node type with its inputs, parameters and defaults");
}
