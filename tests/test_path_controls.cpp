#include "path_control_cases.hpp"
#include <iostream>
int main() {
    try {
        path_control_cases([](const dcc::PreviewScene &scene,
                              const dcc::TraceSettings &settings) {
            dcc::TraceSceneInput input;
            input.scene = &scene;
            input.environment = {1, 1, {0, 0, 0}};
            const auto traced = dcc::build_trace_scene(input);
            auto film = dcc::make_trace_film(settings.width, settings.height);
            for (int i = 0; i < 16; ++i)
                (void)dcc::trace_sample_pass(*traced, control_camera(),
                                             settings, film);
            const auto center =
                (static_cast<std::size_t>(settings.height / 2) *
                     settings.width +
                 settings.width / 2) *
                4;
            std::vector<float> px(4);
            for (std::size_t i = 0; i < 4; ++i)
                px[i] = film.rgba[center + i] / float(film.samples);
            return px;
        });
        dcc::TraceSettings invalid;
        invalid.transparent_bounces = 1025;
        bool rejected = false;
        try {
            dcc::validate_trace_limits(invalid);
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
        if (!rejected)
            throw std::runtime_error("Unsupported trace limit accepted");
        std::cout << "path controls passed\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
