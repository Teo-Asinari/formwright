#pragma once

#include <memory>
#include <span>
#include <string>
#include <vector>

namespace dcc {

struct ColorSettings {
    std::string config;
    std::string input_space{"scene_linear"};
    std::string display;
    std::string view;
    std::string look;
};

struct ColorConfigInfo {
    struct Display {
        std::string name;
        std::vector<std::string> views;
    };
    std::vector<Display> displays;
    std::vector<std::string> spaces, looks;
    std::string default_display, default_view;
};

// Immutable compiled OCIO processor; safe to share between render jobs.
// Inputs and outputs have straight alpha. Display encoding is included;
// applying a second sRGB transfer afterwards would be incorrect.
class ColorProcessor {
  public:
    ~ColorProcessor();
    void apply(std::span<float> rgba) const;

  private:
    struct Impl;
    explicit ColorProcessor(std::shared_ptr<const Impl> impl);
    std::shared_ptr<const Impl> impl_;
    friend std::shared_ptr<const ColorProcessor>
    make_color_processor(const ColorSettings &);
    friend std::shared_ptr<const ColorProcessor>
    make_color_space_processor(const ColorSettings &, const std::string &);
};

[[nodiscard]] bool color_management_available();
[[nodiscard]] ColorConfigInfo color_config_info(const std::string &path);
// An empty config selects the application's existing tone maps (null).
// Invalid configurations and selections throw before changing live state.
[[nodiscard]] std::shared_ptr<const ColorProcessor>
make_color_processor(const ColorSettings &settings);
// Decode an image's named input space into the chosen linear working space.
[[nodiscard]] std::shared_ptr<const ColorProcessor>
make_color_space_processor(const ColorSettings &settings,
                           const std::string &working_space);

} // namespace dcc
