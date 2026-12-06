#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace dcc {

inline constexpr int kRenderSettingCount = 37;
inline constexpr std::uint32_t kDefaultRenderSamples = 16;
inline constexpr std::array<std::uint32_t, 18> kRenderSampleSteps{
    1,   2,   4,    8,    10,   16,   32,    64,    128,
    256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536};

[[nodiscard]] inline std::uint32_t step_render_samples(std::uint32_t value,
                                                       int direction) {
    auto at = std::lower_bound(kRenderSampleSteps.begin(),
                               kRenderSampleSteps.end(), value);
    auto index = static_cast<int>(at - kRenderSampleSteps.begin());
    index = std::clamp(index + direction, 0,
                       static_cast<int>(kRenderSampleSteps.size()) - 1);
    return kRenderSampleSteps[static_cast<std::size_t>(index)];
}

[[nodiscard]] constexpr bool render_sample_pending(std::uint32_t completed,
                                                   std::uint32_t limit) {
    return completed < std::max(limit, 1U);
}

struct RenderMenuGroup {
    std::string_view name;
    std::vector<int> settings;
};

[[nodiscard]] inline const std::array<RenderMenuGroup, 6> &
render_menu_groups() {
    static const std::array<RenderMenuGroup, 6> groups{{
        {"Render", {17, 16, 3, 4, 28, 29, 30, 31, 32, 36, 33, 34, 35}},
        {"Output", {13, 14, 15, 18, 19, 26, 27}},
        {"Viewport Preview", {5, 6, 2}},
        {"Color Management", {0, 1, 20, 21, 22, 23, 24, 25}},
        {"World", {7, 8, 9, 10, 11}},
        {"Materials", {12}},
    }};
    return groups;
}

struct RenderMenuRow {
    int group{};
    int setting = -1; // A negative setting denotes a collapsible header.
};

struct RenderMenu {
    std::array<bool, 6> expanded{true, true, false, false, false, false};
    int selected{};
    int scroll{};

    [[nodiscard]] std::vector<RenderMenuRow> rows() const {
        std::vector<RenderMenuRow> out;
        const auto &groups = render_menu_groups();
        for (std::size_t g = 0; g < groups.size(); ++g) {
            out.push_back({static_cast<int>(g), -1});
            if (expanded[g])
                for (const int setting : groups[g].settings)
                    out.push_back({static_cast<int>(g), setting});
        }
        return out;
    }

    void move(int direction) {
        const int count = static_cast<int>(rows().size());
        selected = (selected + direction % count + count) % count;
    }

    void set_expanded(bool open) {
        const auto before = rows();
        const auto row = before[static_cast<std::size_t>(selected)];
        expanded[static_cast<std::size_t>(row.group)] = open;
        const auto after = rows();
        for (std::size_t i = 0; i < after.size(); ++i)
            if (after[i].group == row.group &&
                (after[i].setting == row.setting ||
                 (!open && after[i].setting < 0))) {
                selected = static_cast<int>(i);
                break;
            }
    }

    void ensure_visible(int capacity) {
        capacity = std::max(capacity, 1);
        const int count = static_cast<int>(rows().size());
        selected = std::clamp(selected, 0, count - 1);
        scroll = std::clamp(scroll, 0, std::max(0, count - capacity));
        if (selected < scroll)
            scroll = selected;
        if (selected >= scroll + capacity)
            scroll = selected - capacity + 1;
    }
};

} // namespace dcc
