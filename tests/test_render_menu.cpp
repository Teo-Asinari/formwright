#include "dcc/path_trace.hpp"
#include "dcc/render_menu.hpp"
#include "dcc/render_output_menu.hpp"

#include <array>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}

void groups_cover_every_setting_once() {
    std::array<int, dcc::kRenderSettingCount> seen{};
    for (const auto &group : dcc::render_menu_groups()) {
        require(!group.name.empty() && !group.settings.empty(),
                "a render section has no name or settings");
        for (const int setting : group.settings) {
            require(setting >= 0 && setting < dcc::kRenderSettingCount,
                    "a render section refers to an invalid setting");
            ++seen[static_cast<std::size_t>(setting)];
        }
    }
    for (const int count : seen)
        require(count == 1, "a render setting is duplicated or missing");
}

void folding_and_navigation_keep_selection_visible() {
    dcc::RenderMenu menu;
    // Render's 13 fields (with Volume bounces) and six headers, Output's 7.
    require(menu.rows().size() == 26, "default menu is not compact");
    menu.move(1);
    require(menu.rows()[1].setting == 17,
            "F12 samples should be the first setting in Render");
    menu.set_expanded(false);
    require(menu.selected == 0 && menu.rows().size() == 13,
            "collapsing a selected field did not select its section");
    menu.set_expanded(true);
    require(menu.rows().size() == 26, "opening Render lost its fields");
    menu.move(-1);
    require(menu.rows()[static_cast<std::size_t>(menu.selected)].group == 5,
            "navigation did not wrap to the last section");
    menu.set_expanded(true);
    menu.move(1);
    menu.ensure_visible(3);
    require(menu.selected >= menu.scroll && menu.selected < menu.scroll + 3,
            "selection scrolled outside a short window");
    menu.set_expanded(false);
    menu.ensure_visible(3);
    require(menu.rows()[static_cast<std::size_t>(menu.selected)].setting < 0,
            "a folded section left selection on an invisible field");
}

void output_selection_explains_and_skips_unavailable_compositing() {
    const auto choices = dcc::render_output_options(true);
    std::array<int, 5> seen{};
    for (const auto &choice : choices) {
        require(choice.mode >= 0 && choice.mode < 5,
                "invalid render output mode");
        ++seen[static_cast<std::size_t>(choice.mode)];
        require(!choice.description.empty(),
                "an output lacks its explanation");
    }
    for (const int count : seen)
        require(count == 1, "an output mode is missing or duplicated");
    require(choices[1].mode == dcc::kTracePassCount,
            "Composite does not map to the renderer's composite slot");
    dcc::RenderOutputMenu picker;
    picker.show(4, true);
    require(picker.open && picker.focused == 1,
            "the selector did not focus the active Composite output");
    picker.show(4, false);
    require(picker.focused == 0 &&
                !dcc::render_output_options(false)[1].enabled,
            "Composite remained selectable without a compositor");
    picker.move(1, false);
    require(picker.focused == 2,
            "navigation did not skip unavailable Composite");
    picker.move(-1, false);
    require(picker.focused == 0, "reverse navigation did not skip Composite");
    picker.move(-1, false);
    require(picker.focused == 4, "output navigation did not wrap");
    const std::vector<std::string> viewers{"A", "B", "C", "D"};
    picker.show(8, true, viewers);
    picker.ensure_visible(3, 9);
    require(picker.focused == 8 && picker.scroll == 6,
            "Viewer selection fell outside a short output menu");
    picker.move(1, true, viewers);
    picker.ensure_visible(3, 9);
    require(picker.focused == 0 && picker.scroll == 0,
            "Viewer navigation did not wrap and scroll");
}

void render_samples_have_a_separate_bounded_budget() {
    require(dcc::kDefaultRenderSamples == 16,
            "the existing F12 default changed");
    require(dcc::step_render_samples(4096, -1) == 2048 &&
                dcc::step_render_samples(4096, 1) == 8192,
            "render sample steps do not cross the old fixed limit");
    require(dcc::step_render_samples(1, -1) == 1 &&
                dcc::step_render_samples(65536, 1) == 65536,
            "render sample limits wrap or overflow");
    for (const auto target : {1U, 10U, 64U, 4096U}) {
        std::uint32_t completed = 0;
        while (dcc::render_sample_pending(completed, target))
            ++completed;
        require(completed == target,
                "a render stopped early or exceeded its sample budget");
    }
}
} // namespace

int main() {
    groups_cover_every_setting_once();
    folding_and_navigation_keep_selection_visible();
    output_selection_explains_and_skips_unavailable_compositing();
    render_samples_have_a_separate_bounded_budget();
    std::cout << "render menu tests passed\n";
}
