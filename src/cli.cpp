#include "dcc/core.hpp"
#include "dcc/headless_reference.hpp"
#include "dcc/headless_render.hpp"
#include "dcc/material_graph.hpp"

#include <charconv>

#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
std::string json_string(std::string_view value) {
    std::string result{"\""};
    for (const char raw_character : value) {
        const auto character = static_cast<unsigned char>(raw_character);
        switch (character) {
        case '"':
            result += "\\\"";
            break;
        case '\\':
            result += "\\\\";
            break;
        case '\b':
            result += "\\b";
            break;
        case '\f':
            result += "\\f";
            break;
        case '\n':
            result += "\\n";
            break;
        case '\r':
            result += "\\r";
            break;
        case '\t':
            result += "\\t";
            break;
        default:
            if (character < 0x20U) {
                constexpr char digits[] = "0123456789abcdef";
                result += "\\u00";
                result += digits[character >> 4U];
                result += digits[character & 0x0fU];
            } else {
                result += static_cast<char>(character);
            }
        }
    }
    result += '"';
    return result;
}

void emit_ok(const dcc::History &history) {
    std::cout << "{\"ok\":true,\"version\":1,\"state\":"
              << json_string(history.scene().canonical_state()) << "}\n";
}

std::optional<std::size_t> json_value_at(std::string_view input,
                                         std::string_view key) {
    const auto marker = '"' + std::string(key) + '"';
    auto at = input.find(marker);
    if (at == std::string_view::npos)
        return {};
    at += marker.size();
    while (at < input.size() && (input[at] == ' ' || input[at] == '\t'))
        ++at;
    if (at == input.size() || input[at++] != ':')
        return {};
    while (at < input.size() && (input[at] == ' ' || input[at] == '\t'))
        ++at;
    return at;
}
std::optional<std::string> json_field(std::string_view input,
                                      std::string_view key) {
    const auto start = json_value_at(input, key);
    if (!start || *start >= input.size() || input[*start] != '"')
        return {};
    auto at = *start + 1;
    std::string value;
    for (; at < input.size(); ++at) {
        if (input[at] == '"')
            return value;
        if (input[at] == '\\') {
            if (++at >= input.size())
                return {};
            const char c = input[at];
            if (c == '"' || c == '\\' || c == '/')
                value += c;
            else if (c == 'n')
                value += '\n';
            else
                return {};
        } else
            value += input[at];
    }
    return {};
}
bool protocol_version_ok(std::string_view input) {
    const auto at = json_value_at(input, "version");
    return at && *at < input.size() && input[*at] == '1' &&
           (*at + 1 == input.size() || input[*at + 1] == ',' ||
            input[*at + 1] == '}' || input[*at + 1] == ' ');
}
void emit_scene(const dcc::History &history) {
    const auto &s = history.scene();
    std::cout << "{\"meshes\":[";
    bool comma = false;
    for (const auto &[id, v] : s.meshes()) {
        if (comma)
            std::cout << ',';
        comma = true;
        std::cout << "{\"id\":" << id.value
                  << ",\"name\":" << json_string(v.name)
                  << ",\"vertices\":" << v.vertices.size()
                  << ",\"triangles\":" << v.indices.size() / 3 << '}';
    }
    std::cout << "],\"materials\":[";
    comma = false;
    for (const auto &[id, v] : s.materials()) {
        if (comma)
            std::cout << ',';
        comma = true;
        std::cout << "{\"id\":" << id.value
                  << ",\"name\":" << json_string(v.name) << '}';
    }
    std::cout << "],\"images\":[";
    comma = false;
    for (const auto &[id, v] : s.images()) {
        if (comma)
            std::cout << ',';
        comma = true;
        std::cout << "{\"id\":" << id.value
                  << ",\"name\":" << json_string(v.name)
                  << ",\"width\":" << v.width << ",\"height\":" << v.height
                  << '}';
    }
    std::cout << "],\"objects\":[";
    comma = false;
    for (const auto &[id, v] : s.objects()) {
        if (comma)
            std::cout << ',';
        comma = true;
        std::cout << "{\"id\":" << id.value
                  << ",\"name\":" << json_string(v.name) << '}';
    }
    std::cout << "]}";
}
std::optional<std::uint32_t> json_uint(std::string_view input,
                                       std::string_view key) {
    const auto at = json_value_at(input, key);
    if (!at)
        return {};
    std::size_t end = *at;
    while (end < input.size() && input[end] >= '0' && input[end] <= '9')
        ++end;
    if (end == *at)
        return {};
    try {
        return static_cast<std::uint32_t>(
            std::stoul(std::string(input.substr(*at, end - *at))));
    } catch (...) {
        return {};
    }
}
std::optional<bool> json_bool(std::string_view input, std::string_view key) {
    const auto at = json_value_at(input, key);
    if (!at)
        return {};
    if (input.substr(*at, 4) == "true")
        return true;
    if (input.substr(*at, 5) == "false")
        return false;
    return {};
}

std::string hex_bytes(const std::vector<std::uint8_t> &bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2U);
    for (const auto byte : bytes) {
        result += digits[byte >> 4U];
        result += digits[byte & 0x0fU];
    }
    return result;
}

void emit_render(const dcc::HeadlessRenderResult &render,
                 bool include_pixels) {
    std::cout << "{\"ok\":true,\"version\":1,\"render\":{\"width\":"
              << render.width << ",\"height\":" << render.height
              << ",\"revision\":" << render.revision
              << ",\"content_hash\":" << render.content_hash
              << ",\"image_hash\":" << render.image_hash
              << ",\"covered_pixels\":" << render.covered_pixels
              << ",\"objects\":" << render.object_count
              << ",\"triangles\":" << render.triangle_count;
    if (include_pixels)
        std::cout << ",\"rgba_hex\":" << json_string(hex_bytes(render.rgba));
    std::cout << "}}\n";
}

void emit_error(std::string_view kind, std::string_view message,
                std::optional<std::size_t> command_index = std::nullopt) {
    std::cout << "{\"ok\":false,\"version\":1,\"error\":{\"kind\":"
              << json_string(kind) << ",\"message\":" << json_string(message);
    if (command_index)
        std::cout << ",\"command_index\":" << *command_index;
    std::cout << "}}\n";
}

std::optional<std::uint32_t> parse_count(std::string_view text) {
    std::uint32_t value = 0;
    const auto *end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end)
        return {};
    return value;
}

// Renders the scene every transaction on the command line produced with the
// shaded reference renderer and writes it as a PPM. The same scene and
// options give the same file and content_hash at every thread count; see
// include/dcc/headless_reference.hpp for what that claim does and does not
// cover.
bool emit_reference_render(const dcc::EvaluationGraph &evaluation,
                           const dcc::HeadlessRenderSettings &settings,
                           const std::filesystem::path &path) {
    const auto snapshot = evaluation.snapshot();
    const auto image = dcc::render_headless(*snapshot, settings);
    if (image.empty() && settings.width != 0 && settings.height != 0) {
        emit_error("render", "render produced no pixels");
        return false;
    }
    try {
        dcc::write_ppm(path, image);
    } catch (const std::exception &failure) {
        emit_error("render", failure.what());
        return false;
    }
    std::cout << "{\"ok\":true,\"version\":1,\"render\":{\"width\":"
              << image.width << ",\"height\":" << image.height
              << ",\"samples\":" << settings.supersample
              << ",\"threads\":" << settings.threads
              << ",\"revision\":" << snapshot->revision << ",\"scene_hash\":"
              << json_string(dcc::hex_hash(image.scene_hash))
              << ",\"content_hash\":"
              << json_string(dcc::hex_hash(image.content_hash))
              << ",\"path\":" << json_string(path.generic_string()) << "}}\n";
    return true;
}

int usage() {
    std::cerr
        << "Usage: formwright_cli [--journal PATH] [--protocol | --command "
           "TRANSACTION ...]\n"
           "                    [--render OUT.ppm] [--render-width N] "
           "[--render-height N]\n"
           "                    [--render-samples N] [--render-threads N]\n"
           "Without --command, one serialized transaction is read per stdin "
           "line.\n"
           "Protocol methods also include deterministic render.get.\n"
           "--render writes a shaded reference render of the resulting scene: "
           "the\n"
           "same scene and options give the same bytes at any thread count.\n"
           "       formwright_cli --material GRAPH.json --material-out DIR "
           "[--material-size N]\n"
           "                    [--material-preview]\n"
           "renders a procedural material graph to one PNG per output;\n"
           "--material-preview feeds it stand-in baked maps of a swatch.\n";
    return 2;
}

// Renders a material graph file to DIR/<output>.png.
int render_material(const std::filesystem::path &graph_path,
                    const std::filesystem::path &out_dir,
                    std::optional<std::uint32_t> size, bool preview) {
    try {
        std::ifstream file(graph_path, std::ios::binary);
        if (!file)
            throw std::runtime_error("cannot read " + graph_path.string());
        std::ostringstream text;
        text << file.rdbuf();
        const auto graph = dcc::material_graph_from_json(text.str());
        const std::uint32_t n = size.value_or(graph.size);
        const auto images = dcc::render_material_graph(
            graph, n,
            preview ? dcc::material_preview_inputs(n) : dcc::GraphInputs{});
        std::filesystem::create_directories(out_dir);
        for (const auto &[name, image] : images) {
            const auto path = out_dir / (name + ".png");
            dcc::write_graph_image_png(image, path.string());
            std::cout << path.generic_string() << '\n';
        }
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "material: " << error.what() << '\n';
        return 1;
    }
}
} // namespace

int main(int argc, char **argv) {
    std::optional<std::filesystem::path> journal_path;
    std::vector<std::string> commands;
    bool protocol = false;
    std::vector<std::string> requests;
    std::optional<std::filesystem::path> render_path;
    dcc::HeadlessRenderSettings render_settings;
    std::optional<std::filesystem::path> material_path, material_out;
    std::optional<std::uint32_t> material_size;
    bool material_preview = false;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument{argv[index]};
        // Numeric render options are rejected rather than clamped: a typo that
        // silently rendered a different size would break the one property the
        // render exists to provide.
        const auto count_option = [&](std::uint32_t &target) {
            if (index + 1 >= argc)
                return false;
            const auto value = parse_count(argv[++index]);
            if (!value)
                return false;
            target = *value;
            return true;
        };
        if (argument == "--journal" && index + 1 < argc) {
            journal_path = argv[++index];
        } else if (argument == "--command" && index + 1 < argc) {
            commands.emplace_back(argv[++index]);
        } else if (argument == "--protocol") {
            protocol = true;
        } else if (argument == "--request" && index + 1 < argc) {
            protocol = true;
            requests.emplace_back(argv[++index]);
        } else if (argument == "--render" && index + 1 < argc) {
            render_path = argv[++index];
        } else if (argument == "--render-width") {
            if (!count_option(render_settings.width))
                return usage();
        } else if (argument == "--render-height") {
            if (!count_option(render_settings.height))
                return usage();
        } else if (argument == "--render-samples") {
            if (!count_option(render_settings.supersample))
                return usage();
        } else if (argument == "--render-threads") {
            if (!count_option(render_settings.threads))
                return usage();
        } else if (argument == "--material" && index + 1 < argc) {
            material_path = argv[++index];
        } else if (argument == "--material-out" && index + 1 < argc) {
            material_out = argv[++index];
        } else if (argument == "--material-size") {
            std::uint32_t value{};
            if (!count_option(value))
                return usage();
            material_size = value;
        } else if (argument == "--material-preview") {
            material_preview = true;
        } else if (argument == "--help") {
            return usage();
        } else {
            return usage();
        }
    }

    if (material_path || material_out) {
        if (!material_path || !material_out)
            return usage();
        return render_material(*material_path, *material_out, material_size,
                               material_preview);
    }

    try {
        dcc::History history =
            journal_path ? dcc::History::recover(dcc::Journal{*journal_path})
                         : dcc::History{};
        dcc::EvaluationGraph evaluation;
        evaluation.publish(history.scene());
        auto process = [&](std::string_view encoded) {
            try {
                const auto transaction = dcc::deserialize(encoded);
                if (const auto error = history.commit(transaction)) {
                    emit_error("validation", error->message,
                               error->command_index);
                    return false;
                }
                evaluation.publish(history.scene());
                emit_ok(history);
                return true;
            } catch (const std::exception &error) {
                emit_error("decode", error.what());
                return false;
            }
        };

        bool succeeded = true;
        if (protocol) {
            auto handle = [&](const std::string &line) {
                if (!protocol_version_ok(line)) {
                    emit_error("protocol",
                               "unsupported or missing protocol version");
                    succeeded = false;
                    return;
                }
                const auto method = json_field(line, "method");
                if (!method) {
                    emit_error("protocol", "missing method");
                    succeeded = false;
                } else if (*method == "capabilities")
                    std::cout << "{\"ok\":true,\"version\":1,\"capabilities\":"
                                 "[\"apply\",\"capabilities\",\"scene.get\","
                                 "\"render.get\",\"undo\",\"redo\"]}\n";
                else if (*method == "scene.get") {
                    std::cout << "{\"ok\":true,\"version\":1,\"scene\":";
                    emit_scene(history);
                    std::cout << "}\n";
                } else if (*method == "render.get") {
                    dcc::HeadlessRenderOptions options{};
                    if (const auto width = json_uint(line, "width"))
                        options.width = *width;
                    if (const auto height = json_uint(line, "height"))
                        options.height = *height;
                    const bool include_pixels =
                        json_bool(line, "include_pixels").value_or(false);
                    try {
                        emit_render(
                            dcc::render_evaluation(evaluation, options),
                            include_pixels);
                    } catch (const std::exception &error) {
                        emit_error("render", error.what());
                        succeeded = false;
                    }
                } else if (*method == "apply") {
                    const auto transaction = json_field(line, "transaction");
                    if (!transaction) {
                        emit_error("protocol", "missing transaction");
                        succeeded = false;
                    } else
                        succeeded = process(*transaction) && succeeded;
                } else if (*method == "undo" || *method == "redo") {
                    const auto error =
                        *method == "undo" ? history.undo() : history.redo();
                    if (error) {
                        emit_error("validation", error->message,
                                   error->command_index);
                        succeeded = false;
                    } else {
                        evaluation.publish(history.scene());
                        emit_ok(history);
                    }
                } else {
                    emit_error("protocol", "unknown method");
                    succeeded = false;
                }
            };
            if (!requests.empty())
                for (const auto &request : requests)
                    handle(request);
            else {
                std::string line;
                while (std::getline(std::cin, line))
                    handle(line);
                if (!std::cin.eof())
                    throw std::runtime_error("cannot read stdin");
            }
        } else if (!commands.empty()) {
            for (const auto &command : commands)
                succeeded = process(command) && succeeded;
        } else if (!render_path) {
            std::string line;
            while (std::getline(std::cin, line))
                succeeded = process(line) && succeeded;
            if (!std::cin.eof())
                throw std::runtime_error("cannot read stdin");
        }
        // Rendering comes last, so the picture is of the scene every
        // transaction on the command line produced. A rejected transaction
        // leaves the scene unrendered rather than rendering a partial edit.
        if (!protocol && render_path && succeeded)
            succeeded = emit_reference_render(evaluation, render_settings,
                                              *render_path);
        return succeeded ? 0 : 1;
    } catch (const std::exception &error) {
        emit_error("journal", error.what());
        return 1;
    }
}
