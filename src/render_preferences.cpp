#include "dcc/render_preferences.hpp"
#include "json_value.hpp"
#include "render_output_internal.hpp"

#include <cmath>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace dcc {
namespace {
using json::Value;
void check_keys(const Value &value,
                std::initializer_list<const char *> names) {
    if (value.kind != json::Kind::object)
        throw std::invalid_argument("render settings must be an object");
    for (const auto &[key, ignored] : value.members) {
        static_cast<void>(ignored);
        bool found = false;
        for (const char *name : names)
            found = found || key == name;
        if (!found)
            throw std::invalid_argument("unknown render setting: " + key);
    }
}
std::string text(const Value &object, const char *key,
                 std::string fallback = {}) {
    const auto *v = object.get(key);
    if (!v)
        return fallback;
    if (v->kind != json::Kind::string)
        throw std::invalid_argument(
            std::string("render setting needs text: ") + key);
    return v->text;
}
constexpr const char *kFormats[]{"png8",
                                 "png16",
                                 "exr_half",
                                 "exr_float",
                                 "exr_multilayer_half",
                                 "exr_multilayer_float"};
} // namespace

void validate_viewport_trace_preferences(const ViewportTracePreferences &p) {
    if (static_cast<unsigned>(p.tone_map) > 2 ||
        static_cast<unsigned>(p.denoiser) > 2 || p.resolution < 0 ||
        p.resolution > 5 || p.samples < 1 || p.samples > 65536 ||
        !std::isfinite(p.exposure) || p.exposure < -6.F || p.exposure > 6.F ||
        !std::isfinite(p.denoise_strength) || p.denoise_strength < .25F ||
        p.denoise_strength > 4.F)
        throw std::invalid_argument("invalid viewport trace settings");
}

std::array<std::uint32_t, 2> viewport_trace_extent(int width, int height,
                                                   int resolution,
                                                   int auto_divisor,
                                                   bool navigating) {
    const int w = std::max(width, 1), h = std::max(height, 1);
    if (resolution == 5) {
        double factor = std::min({1.0, 1920.0 / w, 1080.0 / h});
        if (navigating)
            factor *= .5;
        return {
            static_cast<std::uint32_t>(std::max(1.0, std::floor(w * factor))),
            static_cast<std::uint32_t>(std::max(1.0, std::floor(h * factor)))};
    }
    const int divisor = std::clamp(
        (resolution > 0 ? resolution : std::clamp(auto_divisor, 1, 4)) *
            (navigating ? 2 : 1),
        1, 8);
    return {static_cast<std::uint32_t>(std::max(w / divisor, 1)),
            static_cast<std::uint32_t>(std::max(h / divisor, 1))};
}

RenderPreferences load_render_preferences(const std::filesystem::path &path) {
    if (std::filesystem::file_size(path) > 1024U * 1024U)
        throw std::length_error("render settings exceed 1 MiB");
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("cannot open render settings");
    const std::string source((std::istreambuf_iterator<char>(in)), {});
    const auto root = json::parse(source, "render settings");
    check_keys(root,
               {"format", "version", "file_format", "transparent", "passes",
                "cryptomatte", "color", "light_paths", "viewport"});
    const auto *version = root.get("version");
    if (text(root, "format") != "formwright-render-settings" || !version ||
        version->kind != json::Kind::number || version->number != 1)
        throw std::invalid_argument(
            "unsupported render settings format/version");
    RenderPreferences settings;
    const auto name = text(root, "file_format", "png8");
    bool found = false;
    for (std::size_t i = 0; i < std::size(kFormats); ++i)
        if (name == kFormats[i]) {
            settings.format = static_cast<RenderFormat>(i);
            found = true;
        }
    if (!found)
        throw std::invalid_argument("unknown render file format");
    if (const auto *v = root.get("transparent")) {
        if (v->kind != json::Kind::boolean)
            throw std::invalid_argument("transparent needs true or false");
        settings.transparent = v->boolean;
    }
    for (const auto &[key, dest] : {std::pair{"passes", &settings.passes},
                                    {"cryptomatte", &settings.cryptomatte}})
        if (const auto *v = root.get(key)) {
            if (v->kind != json::Kind::boolean)
                throw std::invalid_argument(std::string(key) +
                                            " needs true or false");
            *dest = v->boolean;
        }
    if (const auto *limits = root.get("light_paths")) {
        check_keys(*limits,
                   {"total", "diffuse", "glossy", "transmission",
                    "transparent", "volume", "adaptive", "noise_threshold",
                    "min_samples", "light_tree", "emission_sampling"});
        for (const auto &[key, dest] :
             {std::pair{"light_tree", &settings.light_paths.light_tree},
              std::pair{"emission_sampling",
                        &settings.light_paths.emission_sampling}})
            if (const auto *enabled = limits->get(key)) {
                if (enabled->kind != json::Kind::boolean)
                    throw std::invalid_argument(std::string(key) +
                                                " needs a boolean");
                *dest = enabled->boolean;
            }
        if (const auto *volume = limits->get("volume")) {
            if (volume->kind != json::Kind::number ||
                !std::isfinite(volume->number) || volume->number < 0 ||
                volume->number > 64 ||
                std::floor(volume->number) != volume->number)
                throw std::invalid_argument("invalid bounce limit: volume");
            settings.light_paths.volume_bounces =
                static_cast<std::uint32_t>(volume->number);
        }
        if (const auto *enabled = limits->get("adaptive")) {
            if (enabled->kind != json::Kind::boolean)
                throw std::invalid_argument("adaptive needs a boolean");
            settings.light_paths.adaptive_sampling = enabled->boolean;
        }
        if (const auto *threshold = limits->get("noise_threshold")) {
            if (threshold->kind != json::Kind::number)
                throw std::invalid_argument("noise threshold needs a number");
            settings.light_paths.noise_threshold =
                static_cast<float>(threshold->number);
        }
        if (const auto *minimum = limits->get("min_samples")) {
            if (minimum->kind != json::Kind::number ||
                !std::isfinite(minimum->number) || minimum->number < 16 ||
                minimum->number > 4096 ||
                std::floor(minimum->number) != minimum->number)
                throw std::invalid_argument(
                    "invalid adaptive minimum samples");
            settings.light_paths.adaptive_min_samples =
                static_cast<std::uint32_t>(minimum->number);
        }
        for (const auto &limit : kTraceLimits)
            if (const auto *v = limits->get(limit.key)) {
                if (v->kind != json::Kind::number ||
                    !std::isfinite(v->number) || v->number < 0 ||
                    v->number > limit.maximum ||
                    std::floor(v->number) != v->number)
                    throw std::invalid_argument(
                        std::string("invalid bounce limit: ") + limit.key);
                settings.light_paths.*limit.member =
                    static_cast<std::uint32_t>(v->number);
            }
    }
    if (const auto *view = root.get("viewport")) {
        check_keys(*view,
                   {"tone_map", "denoiser", "exposure", "denoise_strength",
                    "samples", "resolution", "gpu"});
        const auto number = [&](const char *key, double fallback,
                                bool integer) {
            const auto *value = view->get(key);
            if (!value)
                return fallback;
            if (value->kind != json::Kind::number ||
                !std::isfinite(value->number) ||
                (integer && std::floor(value->number) != value->number))
                throw std::invalid_argument(
                    std::string("invalid viewport setting: ") + key);
            return value->number;
        };
        auto &v = settings.viewport;
        const auto bounded = [&](const char *key, double fallback, double lo,
                                 double hi) {
            const auto n = number(key, fallback, true);
            if (n < lo || n > hi)
                throw std::invalid_argument(
                    std::string("invalid viewport setting: ") + key);
            return n;
        };
        v.tone_map = static_cast<TraceToneMap>(
            static_cast<int>(bounded("tone_map", 2, 0, 2)));
        v.denoiser = static_cast<TraceDenoiser>(
            static_cast<int>(bounded("denoiser", 0, 0, 2)));
        v.resolution = static_cast<int>(bounded("resolution", 5, 0, 5));
        v.samples =
            static_cast<std::uint32_t>(bounded("samples", 10, 1, 65536));
        v.exposure = static_cast<float>(number("exposure", 0, false));
        v.denoise_strength =
            static_cast<float>(number("denoise_strength", 1, false));
        if (const auto *gpu = view->get("gpu")) {
            if (gpu->kind != json::Kind::boolean)
                throw std::invalid_argument("viewport gpu needs a boolean");
            v.gpu = gpu->boolean;
        }
        validate_viewport_trace_preferences(v);
    }
    validate_trace_limits(settings.light_paths);
    if (const auto *color = root.get("color")) {
        check_keys(*color,
                   {"config", "input_space", "display", "view", "look"});
        settings.color.config = text(*color, "config");
        settings.color.input_space =
            text(*color, "input_space", "scene_linear");
        settings.color.display = text(*color, "display");
        settings.color.view = text(*color, "view");
        settings.color.look = text(*color, "look");
        if (!settings.color.config.empty()) {
            std::filesystem::path config(settings.color.config);
            if (config.is_relative())
                config = path.parent_path() / config;
            settings.color.config = std::filesystem::absolute(config).string();
        }
    }
    return settings;
}

void save_render_preferences(const std::filesystem::path &path,
                             const RenderPreferences &settings) {
    validate_trace_limits(settings.light_paths);
    validate_viewport_trace_preferences(settings.viewport);
    const auto index = static_cast<std::size_t>(settings.format);
    if (index >= std::size(kFormats))
        throw std::invalid_argument("unknown render file format");
    std::string config = settings.color.config;
    if (!config.empty()) {
        const auto relative = std::filesystem::path(config).lexically_relative(
            std::filesystem::absolute(path).parent_path());
        if (!relative.empty() && *relative.begin() != "..")
            config = relative.generic_string();
    }
    auto color = Value::object();
    color.set("config", Value::of(config));
    color.set("input_space", Value::of(settings.color.input_space));
    color.set("display", Value::of(settings.color.display));
    color.set("view", Value::of(settings.color.view));
    color.set("look", Value::of(settings.color.look));
    auto root = Value::object();
    root.set("format", Value::of(std::string("formwright-render-settings")));
    root.set("version", Value::of(1.0));
    root.set("file_format", Value::of(std::string(kFormats[index])));
    root.set("transparent", Value::of(settings.transparent));
    root.set("passes", Value::of(settings.passes));
    root.set("cryptomatte", Value::of(settings.cryptomatte));
    root.set("color", std::move(color));
    auto limits = Value::object();
    for (const auto &limit : kTraceLimits) {
        const auto value = settings.light_paths.*limit.member;
        if (value > limit.maximum)
            throw std::invalid_argument("invalid bounce limit");
        limits.set(limit.key, Value::of(static_cast<double>(value)));
    }
    // Only when set, so files without volumes read as they did.
    if (settings.light_paths.volume_bounces > 64)
        throw std::invalid_argument("invalid bounce limit");
    if (settings.light_paths.volume_bounces != 0)
        limits.set("volume", Value::of(static_cast<double>(
                                 settings.light_paths.volume_bounces)));
    // Only when off, so files from before these switches read as they did.
    if (!settings.light_paths.light_tree)
        limits.set("light_tree", Value::of(false));
    if (!settings.light_paths.emission_sampling)
        limits.set("emission_sampling", Value::of(false));
    limits.set("adaptive", Value::of(settings.light_paths.adaptive_sampling));
    limits.set("noise_threshold", Value::of(static_cast<double>(
                                      settings.light_paths.noise_threshold)));
    limits.set("min_samples", Value::of(static_cast<double>(
                                  settings.light_paths.adaptive_min_samples)));
    root.set("light_paths", std::move(limits));
    auto view = Value::object();
    const auto &v = settings.viewport;
    view.set("tone_map", Value::of(static_cast<double>(v.tone_map)));
    view.set("denoiser", Value::of(static_cast<double>(v.denoiser)));
    view.set("exposure", Value::of(static_cast<double>(v.exposure)));
    view.set("denoise_strength",
             Value::of(static_cast<double>(v.denoise_strength)));
    view.set("samples", Value::of(static_cast<double>(v.samples)));
    view.set("resolution", Value::of(static_cast<double>(v.resolution)));
    view.set("gpu", Value::of(v.gpu));
    root.set("viewport", std::move(view));
    const auto source = json::dump(root) + "\n";
    detail::write_render_file(path, [&](const auto &temporary) {
        std::ofstream out(temporary, std::ios::binary);
        out.write(source.data(), static_cast<std::streamsize>(source.size()));
        out.flush();
        if (!out)
            throw std::runtime_error("cannot write render settings");
        out.close();
        if (!out)
            throw std::runtime_error("cannot close render settings");
    });
}
} // namespace dcc
