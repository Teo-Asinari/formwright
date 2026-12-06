#pragma once

#include <algorithm>
#include <span>
#include <string>
#include <vector>

namespace dcc {

inline const std::vector<std::pair<std::string, std::string>> &
render_aov_names() {
    static const std::vector<std::pair<std::string, std::string>> names{
        {"emission", "Emission"},
        {"diffuse_direct", "Diffuse Direct"},
        {"diffuse_indirect", "Diffuse Indirect"},
        {"diffuse_color", "Diffuse Color"},
        {"glossy_direct", "Glossy Direct"},
        {"glossy_indirect", "Glossy Indirect"},
        {"glossy_color", "Glossy Color"},
        {"ao", "Ambient Occlusion"},
        {"mist", "Mist"},
        {"object_index", "Object Index"},
        {"material_index", "Material Index"}};
    return names;
}

struct RenderOutputOption {
    int mode{}; // Passes 0..3, Composite 4, Viewer nodes 5 and above.
    std::string name, description;
    bool enabled = true;
};

[[nodiscard]] inline std::vector<RenderOutputOption>
render_output_options(bool compositor,
                      std::span<const std::string> viewers = {},
                      bool passes = false) {
    std::vector<RenderOutputOption> options{
        {0, "Combined", "Colour render, before compositing", true},
        {4, "Composite",
         compositor ? "Applies the project's compositor effects"
                    : "No compositor is loaded for this project",
         compositor},
        {1, "Albedo", "Surface colours without lighting", true},
        {2, "Normal", "Surface directions, displayed as colour", true},
        {3, "Depth", "Distance from the camera, in grayscale", true}};
    if (compositor)
        for (std::size_t i = 0; i < viewers.size(); ++i)
            options.push_back({5 + static_cast<int>(i),
                               "Viewer: " + viewers[i],
                               "Inspect this Viewer node", true});
    if (passes) {
        const auto &names = render_aov_names();
        for (std::size_t i = 0; i < names.size(); ++i)
            options.push_back({10000 + static_cast<int>(i), names[i].second,
                               "Captured render pass", true});
    }
    return options;
}

struct RenderOutputMenu {
    bool open{};
    int focused{}, scroll{};

    void show(int current, bool compositor,
              std::span<const std::string> viewers = {}, bool passes = false) {
        open = true;
        focused = scroll = 0;
        const auto choices =
            render_output_options(compositor, viewers, passes);
        for (std::size_t i = 0; i < choices.size(); ++i)
            if (choices[i].mode == current && choices[i].enabled)
                focused = static_cast<int>(i);
    }
    void move(int direction, bool compositor,
              std::span<const std::string> viewers = {}, bool passes = false) {
        const auto choices =
            render_output_options(compositor, viewers, passes);
        const int count = static_cast<int>(choices.size());
        do {
            focused = (focused + direction + count) % count;
        } while (!choices[static_cast<std::size_t>(focused)].enabled);
    }
    void ensure_visible(int capacity, int count) {
        capacity = std::max(1, capacity);
        focused = std::clamp(focused, 0, std::max(0, count - 1));
        scroll = std::clamp(scroll, 0, std::max(0, count - capacity));
        if (focused < scroll)
            scroll = focused;
        if (focused >= scroll + capacity)
            scroll = focused - capacity + 1;
    }
};

} // namespace dcc
