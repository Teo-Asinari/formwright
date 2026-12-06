#include "dcc/color_management.hpp"

#include <limits>
#include <stdexcept>
#include <utility>

#if FORMWRIGHT_HAS_OCIO
#include <OpenColorIO/OpenColorIO.h>
namespace ocio = OCIO_NAMESPACE;
#endif

namespace dcc {

struct ColorProcessor::Impl {
#if FORMWRIGHT_HAS_OCIO
    ocio::ConstCPUProcessorRcPtr cpu;
#endif
};

ColorProcessor::ColorProcessor(std::shared_ptr<const Impl> impl)
    : impl_(std::move(impl)) {}
ColorProcessor::~ColorProcessor() = default;

bool color_management_available() { return FORMWRIGHT_HAS_OCIO != 0; }

void ColorProcessor::apply(std::span<float> rgba) const {
    if (rgba.size() % 4 != 0)
        throw std::invalid_argument(
            "color transform needs complete RGBA pixels");
#if FORMWRIGHT_HAS_OCIO
    if (rgba.empty())
        return;
    if (rgba.size() / 4 >
        static_cast<std::size_t>(std::numeric_limits<long>::max()))
        throw std::length_error("color transform image too large");
    ocio::PackedImageDesc image(rgba.data(),
                                static_cast<long>(rgba.size() / 4), 1, 4);
    std::vector<float> alpha(rgba.size() / 4);
    for (std::size_t i = 0; i < alpha.size(); ++i)
        alpha[i] = rgba[i * 4 + 3];
    impl_->cpu->apply(image);
    for (std::size_t i = 0; i < alpha.size(); ++i)
        rgba[i * 4 + 3] = alpha[i];
#else
    throw std::runtime_error("this build has no OpenColorIO support");
#endif
}

ColorConfigInfo color_config_info(const std::string &path) {
#if FORMWRIGHT_HAS_OCIO
    const auto config = ocio::Config::CreateFromFile(path.c_str());
    config->validate();
    ColorConfigInfo info;
    for (int i = 0; i < config->getNumDisplays(); ++i) {
        ColorConfigInfo::Display display;
        display.name = config->getDisplay(i);
        for (int j = 0; j < config->getNumViews(display.name.c_str()); ++j)
            display.views.emplace_back(
                config->getView(display.name.c_str(), j));
        info.displays.push_back(std::move(display));
    }
    for (int i = 0; i < config->getNumColorSpaces(); ++i)
        info.spaces.emplace_back(config->getColorSpaceNameByIndex(i));
    for (int i = 0; i < config->getNumLooks(); ++i)
        info.looks.emplace_back(config->getLookNameByIndex(i));
    info.default_display = config->getDefaultDisplay();
    info.default_view = config->getDefaultView(info.default_display.c_str());
    return info;
#else
    static_cast<void>(path);
    throw std::runtime_error("this build has no OpenColorIO support");
#endif
}

std::shared_ptr<const ColorProcessor>
make_color_processor(const ColorSettings &settings) {
    if (settings.config.empty())
        return {};
#if FORMWRIGHT_HAS_OCIO
    const auto config = ocio::Config::CreateFromFile(settings.config.c_str());
    config->validate();
    const std::string display = settings.display.empty()
                                    ? config->getDefaultDisplay()
                                    : settings.display;
    const std::string view = settings.view.empty()
                                 ? config->getDefaultView(display.c_str())
                                 : settings.view;
    auto group = ocio::GroupTransform::Create();
    if (!settings.look.empty() && settings.look != "None") {
        auto look = ocio::LookTransform::Create();
        look->setSrc(settings.input_space.c_str());
        look->setDst(settings.input_space.c_str());
        look->setLooks(settings.look.c_str());
        group->appendTransform(look);
    }
    auto transform = ocio::DisplayViewTransform::Create();
    transform->setSrc(settings.input_space.c_str());
    transform->setDisplay(display.c_str());
    transform->setView(view.c_str());
    transform->setLooksBypass(!settings.look.empty());
    group->appendTransform(transform);
    auto impl = std::make_shared<ColorProcessor::Impl>();
    impl->cpu = config->getProcessor(group)->getDefaultCPUProcessor();
    return std::shared_ptr<const ColorProcessor>(new ColorProcessor(impl));
#else
    throw std::runtime_error("this build has no OpenColorIO support");
#endif
}

std::shared_ptr<const ColorProcessor>
make_color_space_processor(const ColorSettings &settings,
                           const std::string &working_space) {
#if FORMWRIGHT_HAS_OCIO
    if (settings.config.empty())
        throw std::invalid_argument("image OCIO conversion needs a config");
    const auto config = ocio::Config::CreateFromFile(settings.config.c_str());
    config->validate();
    auto impl = std::make_shared<ColorProcessor::Impl>();
    impl->cpu =
        config
            ->getProcessor(settings.input_space.c_str(), working_space.c_str())
            ->getDefaultCPUProcessor();
    return std::shared_ptr<const ColorProcessor>(new ColorProcessor(impl));
#else
    static_cast<void>(settings);
    static_cast<void>(working_space);
    throw std::runtime_error("this build has no OpenColorIO support");
#endif
}

} // namespace dcc
