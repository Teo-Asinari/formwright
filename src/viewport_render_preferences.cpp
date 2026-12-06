#include "viewport_app.hpp"

#include <algorithm>
#include <cmath>

namespace formwright_viewport {

std::filesystem::path Viewport::render_preferences_path() const {
    auto path = paint_project_path;
    path.replace_extension(".render.json");
    return path;
}

std::string
Viewport::apply_render_preferences(const dcc::RenderPreferences &next,
                                   bool persist) {
    try {
        dcc::validate_trace_limits(next.light_paths);
        dcc::validate_viewport_trace_preferences(next.viewport);
        auto processor = dcc::make_color_processor(next.color);
        auto info = next.color.config.empty()
                        ? dcc::ColorConfigInfo{}
                        : dcc::color_config_info(next.color.config);
        if (persist) {
            dcc::save_render_preferences(render_preferences_path(), next);
            render_preferences_file = render_preferences_path();
            render_preferences_stamp =
                std::filesystem::last_write_time(render_preferences_file);
        }
        const bool limits_changed = !dcc::equal_trace_controls(
            render_preferences.light_paths, next.light_paths);
        const bool needs_passes =
            (!dcc::render_format_is_multilayer(render_preferences.format) &&
             dcc::render_format_is_multilayer(next.format)) ||
            (!render_preferences.passes && next.passes) ||
            (render_preferences.cryptomatte != next.cryptomatte);
        const auto &view = next.viewport;
        if (gpu_tracing != view.gpu) {
            gpu_tracing = view.gpu;
            gpu_error.clear();
            live_trace.reset();
        }
        trace_tone_map = view.tone_map;
        trace_exposure = view.exposure;
        viewport_denoiser = view.denoiser;
        denoise_strength = view.denoise_strength;
        viewport_resolution = view.resolution;
        viewport_samples = view.samples;
        render_preferences = next;
        render_color_info = std::move(info);
        render_color_processor = std::move(processor);
        render_preferences_error.clear();
        if ((needs_passes || limits_changed) && render_view_open)
            open_render_view();
        else
            publish_trace_display();
        return {};
    } catch (const std::exception &e) {
        render_preferences_error = e.what();
        return render_preferences_error;
    }
}

std::string Viewport::persist_viewport_preferences() {
    auto next = render_preferences;
    next.viewport = {trace_tone_map,   viewport_denoiser, trace_exposure,
                     denoise_strength, viewport_samples,  viewport_resolution,
                     gpu_tracing};
    return apply_render_preferences(next, true);
}

void Viewport::watch_render_preferences() {
    const auto now = formwright_sdl::ticks();
    if (render_preferences_checked != 0 &&
        now - render_preferences_checked < 500)
        return;
    render_preferences_checked = now;
    const auto path = render_preferences_path();
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(path, ec);
    const bool new_project = path != render_preferences_file;
    if (!new_project && (ec || stamp == render_preferences_stamp))
        return;
    render_preferences_file = path;
    render_preferences_stamp = stamp;
    if (ec) {
        if (new_project)
            static_cast<void>(apply_render_preferences({}, false));
        return;
    }
    try {
        const auto next = dcc::load_render_preferences(path);
        const auto error = apply_render_preferences(next, false);
        if (!error.empty())
            say_error("Render settings: " + error);
    } catch (const std::exception &e) {
        render_preferences_error = e.what();
        say_error("Render settings: " + render_preferences_error);
    }
}

std::string Viewport::render_output_setting_label(int row) const {
    if (row >= 28 && row < 33) {
        const auto &limit =
            dcc::kTraceLimits[static_cast<std::size_t>(row - 28)];
        return std::string(limit.label) + ":  " +
               std::to_string(render_preferences.light_paths.*limit.member);
    }
    const auto &paths = render_preferences.light_paths;
    if (row == 36)
        return "Volume bounces:  " + std::to_string(paths.volume_bounces);
    if (row == 33)
        return std::string("Adaptive sampling:  ") +
               (paths.adaptive_sampling ? "On" : "Off");
    if (row == 34)
        return "Noise threshold:  " + dcc::rec::number(paths.noise_threshold);
    if (row == 35)
        return "Minimum samples:  " +
               std::to_string(paths.adaptive_min_samples);
    const auto &color = render_preferences.color;
    switch (row) {
    case 26:
        return std::string("Capture passes:  ") +
               (render_preferences.passes ? "On" : "Off");
    case 27:
        return std::string("Cryptomatte:  ") +
               (render_preferences.cryptomatte ? "Object + Material" : "Off");
    case 18:
        return std::string("File format:  ") +
               dcc::kRenderFormatNames[static_cast<std::size_t>(
                   render_preferences.format)];
    case 19:
        return std::string("PNG transparent:  ") +
               (render_preferences.transparent ? "On" : "Off");
    case 20:
        return "OCIO config:  " +
               (color.config.empty()
                    ? std::string("Built-in (Enter loads, left clears)")
                    : std::filesystem::path(color.config).filename().string());
    case 21:
        return "Input color space:  " + color.input_space;
    case 22:
        return "Display:  " + (color.display.empty()
                                   ? render_color_info.default_display
                                   : color.display);
    case 23:
        return "View transform:  " + (color.view.empty()
                                          ? render_color_info.default_view
                                          : color.view);
    case 24:
        return "Look:  " +
               (color.look.empty() ? "Config default" : color.look);
    case 25:
        return "Reload OCIO:  " + (render_preferences_error.empty()
                                       ? std::string("Reload config and LUTs")
                                       : render_preferences_error);
    default:
        return {};
    }
}

namespace {
void step_choice(std::string &value, const std::vector<std::string> &choices,
                 int direction) {
    if (choices.empty())
        return;
    const auto it = std::find(choices.begin(), choices.end(), value);
    const int count = static_cast<int>(choices.size());
    const int at =
        it == choices.end() ? 0 : static_cast<int>(it - choices.begin());
    value =
        choices[static_cast<std::size_t>((at + direction + count) % count)];
}
} // namespace

void Viewport::adjust_render_output_setting(int row, int direction) {
    auto next = render_preferences;
    if (row == 33)
        next.light_paths.adaptive_sampling =
            !next.light_paths.adaptive_sampling;
    else if (row == 34)
        next.light_paths.noise_threshold = std::clamp(
            next.light_paths.noise_threshold *
                std::pow(2.F, static_cast<float>(direction) * 0.25F),
            0.0001F, 1.F);
    else if (row == 35)
        next.light_paths.adaptive_min_samples =
            static_cast<std::uint32_t>(std::clamp(
                static_cast<int>(next.light_paths.adaptive_min_samples) +
                    direction * 8,
                16, 4096));
    else if (row == 36)
        next.light_paths.volume_bounces =
            static_cast<std::uint32_t>(std::clamp(
                static_cast<int>(next.light_paths.volume_bounces) + direction,
                0, 64));
    else if (row >= 28 && row < 33) {
        const auto &limit =
            dcc::kTraceLimits[static_cast<std::size_t>(row - 28)];
        auto &value = next.light_paths.*limit.member;
        value = static_cast<std::uint32_t>(
            std::clamp(static_cast<int>(value) + direction, 0,
                       static_cast<int>(limit.maximum)));
    } else if (row == 26) {
        next.passes = !next.passes;
    } else if (row == 27) {
        next.cryptomatte = !next.cryptomatte;
    } else if (row == 18) {
        const int count = static_cast<int>(std::size(dcc::kRenderFormatNames));
        next.format = static_cast<dcc::RenderFormat>(
            (static_cast<int>(next.format) + direction + count) % count);
    } else if (row == 19) {
        next.transparent = !next.transparent;
    } else if (row == 20) {
        if (direction < 0)
            next.color = {};
        else {
            const auto path = ask_for_color_config_file();
            if (path.empty())
                return;
            next.color = {};
            next.color.config = path.string();
        }
    } else if (next.color.config.empty()) {
        say("Load an OCIO config to choose its display, view and looks");
        return;
    } else if (row == 21) {
        auto spaces = render_color_info.spaces;
        spaces.insert(spaces.begin(), "scene_linear");
        step_choice(next.color.input_space, spaces, direction);
    } else if (row == 22) {
        std::vector<std::string> choices;
        for (const auto &d : render_color_info.displays)
            choices.push_back(d.name);
        if (next.color.display.empty())
            next.color.display = render_color_info.default_display;
        step_choice(next.color.display, choices, direction);
        next.color.view.clear();
    } else if (row == 23) {
        const auto display = next.color.display.empty()
                                 ? render_color_info.default_display
                                 : next.color.display;
        for (const auto &d : render_color_info.displays)
            if (d.name == display) {
                if (next.color.view.empty())
                    next.color.view = render_color_info.default_view;
                step_choice(next.color.view, d.views, direction);
            }
    } else if (row == 24) {
        auto looks = render_color_info.looks;
        looks.insert(looks.begin(), {"", "None"});
        step_choice(next.color.look, looks, direction);
    }
    const auto error = apply_render_preferences(next, true);
    if (!error.empty())
        say_error("Render settings: " + error);
}

} // namespace formwright_viewport
