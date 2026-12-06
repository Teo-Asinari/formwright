#pragma once
#include "dcc/composite.hpp"

namespace dcc::composite::io {
struct ImageSource {
    std::filesystem::path path;
    std::string layer;
    std::string color_space{"auto"};
    std::string alpha_mode{"auto"};
    ColorSettings color;
    std::string working_space{"scene_linear"};
};
[[nodiscard]] Image load_image(const ImageSource &source);
} // namespace dcc::composite::io
