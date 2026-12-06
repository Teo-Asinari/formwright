#include "dcc/render_output.hpp"
#include "render_output_internal.hpp"

#include <OpenEXR/ImfChannelList.h>
#include <OpenEXR/ImfFrameBuffer.h>
#include <OpenEXR/ImfHeader.h>
#include <OpenEXR/ImfIO.h>
#include <OpenEXR/ImfInputFile.h>
#include <OpenEXR/ImfOutputFile.h>
#include <OpenEXR/ImfStringAttribute.h>
#include <half.h>

#include <algorithm>
#include <fstream>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

namespace dcc {
namespace {
namespace exr = OPENEXR_IMF_NAMESPACE;
constexpr std::size_t kMaxValues = 1024U * 1024U * 1024U;

std::size_t image_pixels(std::uint32_t width, std::uint32_t height) {
    const auto pixels = static_cast<std::size_t>(width) * height;
    if (width == 0 || height == 0 || width > 16384 || height > 16384 ||
        pixels > 64U * 1024U * 1024U)
        throw std::invalid_argument("invalid OpenEXR dimensions");
    return pixels;
}

class ExrOutput final : public exr::OStream {
    using Position = decltype(std::declval<exr::OStream &>().tellp());
    std::ofstream file_;

  public:
    explicit ExrOutput(const std::filesystem::path &path)
        : exr::OStream("render"),
          file_(path, std::ios::binary | std::ios::trunc) {
        if (!file_)
            throw std::runtime_error("cannot open OpenEXR output");
    }
    void write(const char *data, int size) override {
        file_.write(data, size);
        if (!file_)
            throw std::runtime_error("cannot write OpenEXR output");
    }
    Position tellp() override {
        const auto p = file_.tellp();
        if (p < 0)
            throw std::runtime_error("cannot locate OpenEXR output position");
        return static_cast<Position>(p);
    }
    void seekp(Position p) override {
        if (p >
            static_cast<Position>(std::numeric_limits<std::streamoff>::max()))
            throw std::runtime_error("OpenEXR position exceeds stream range");
        file_.seekp(static_cast<std::streamoff>(p));
        if (!file_)
            throw std::runtime_error("cannot seek OpenEXR output");
    }
    void close() {
        file_.flush();
        if (!file_)
            throw std::runtime_error("cannot flush OpenEXR output");
        file_.close();
        if (!file_)
            throw std::runtime_error("cannot close OpenEXR output");
    }
};

class ExrInput final : public exr::IStream {
    using Position = decltype(std::declval<exr::IStream &>().tellg());
    std::ifstream file_;
    std::uintmax_t size_{};

  public:
    explicit ExrInput(const std::filesystem::path &path)
        : exr::IStream("image"), file_(path, std::ios::binary),
          size_(std::filesystem::file_size(path)) {
        if (!file_)
            throw std::runtime_error("cannot open OpenEXR image");
    }
    bool read(char *data, int size) override {
        file_.read(data, size);
        if (!file_)
            throw std::runtime_error("truncated OpenEXR image");
        // Peeking at EOF sets eofbit and makes the subsequent tellg fail.
        // OpenEXR 3 uses tellg after reads to implement positioned I/O.
        return static_cast<std::uintmax_t>(file_.tellg()) < size_;
    }
    Position tellg() override {
        const auto p = file_.tellg();
        if (p < 0)
            throw std::runtime_error("cannot locate OpenEXR input position");
        return static_cast<Position>(p);
    }
    void seekg(Position p) override {
        if (p >
            static_cast<Position>(std::numeric_limits<std::streamoff>::max()))
            throw std::runtime_error("OpenEXR position exceeds stream range");
        file_.clear();
        file_.seekg(static_cast<std::streamoff>(p));
        if (!file_)
            throw std::runtime_error("cannot seek OpenEXR image");
    }
    void clear() override { file_.clear(); }
};

void validate_channels(std::size_t pixels,
                       std::span<const RenderChannel> channels) {
    if (channels.empty() || channels.size() > 256 ||
        pixels > kMaxValues / channels.size())
        throw std::length_error("OpenEXR channel data exceeds image limit");
    std::set<std::string> names;
    for (const auto &c : channels) {
        if (c.name.empty() || c.name.size() > 255 ||
            c.name.find('\0') != std::string::npos ||
            !names.insert(c.name).second)
            throw std::invalid_argument(
                "invalid or duplicate OpenEXR channel");
        if (c.stride == 0 || c.offset >= c.samples.size() ||
            (pixels - 1) > (c.samples.size() - 1 - c.offset) / c.stride)
            throw std::invalid_argument("OpenEXR channel shorter than image");
    }
}

void write_exr(const std::filesystem::path &path, std::uint32_t width,
               std::uint32_t height, std::span<const RenderChannel> channels,
               bool half_precision,
               const std::map<std::string, std::string> &metadata) {
    exr::Header header(static_cast<int>(width), static_cast<int>(height));
    header.compression() = exr::ZIP_COMPRESSION;
    for (const auto &[name, value] : metadata) {
        if (name.empty() || name.size() > 255 ||
            name.find('\0') != std::string::npos ||
            value.size() > 4U * 1024U * 1024U ||
            header.find(name.c_str()) != header.end())
            throw std::invalid_argument("invalid OpenEXR metadata attribute");
        header.insert(name.c_str(), exr::StringAttribute(value));
    }
    exr::FrameBuffer frame;
    std::vector<std::vector<half>> halves(channels.size());
    const auto pixels = static_cast<std::size_t>(width) * height;
    for (std::size_t i = 0; i < channels.size(); ++i) {
        const auto &c = channels[i];
        const auto type =
            half_precision && !c.full_precision ? exr::HALF : exr::FLOAT;
        header.channels().insert(c.name.c_str(), exr::Channel(type));
        if (type == exr::HALF) {
            halves[i].resize(pixels);
            for (std::size_t p = 0; p < pixels; ++p)
                halves[i][p] = c.samples[c.offset + p * c.stride];
            frame.insert(c.name.c_str(),
                         exr::Slice(type,
                                    reinterpret_cast<char *>(halves[i].data()),
                                    sizeof(half), sizeof(half) * width));
        } else {
            frame.insert(
                c.name.c_str(),
                exr::Slice(type,
                           reinterpret_cast<char *>(const_cast<float *>(
                               c.samples.data() + c.offset)),
                           sizeof(float) * c.stride,
                           sizeof(float) * c.stride * width));
        }
    }
    ExrOutput stream(path);
    {
        exr::OutputFile file(stream, header);
        file.setFrameBuffer(frame);
        file.writePixels(static_cast<int>(height));
    }
    stream.close();
}
} // namespace

void save_render_exr(const std::filesystem::path &destination,
                     std::uint32_t width, std::uint32_t height,
                     std::span<const RenderChannel> channels,
                     bool half_precision,
                     const std::map<std::string, std::string> &metadata) {
    validate_channels(image_pixels(width, height), channels);
    detail::write_render_file(destination, [&](const auto &temporary) {
        write_exr(temporary, width, height, channels, half_precision,
                  metadata);
    });
}

RenderImageFile read_render_exr(const std::filesystem::path &source) {
    if (std::filesystem::file_size(source) >
        2ULL * 1024ULL * 1024ULL * 1024ULL)
        throw std::length_error("OpenEXR input exceeds 2 GiB");
    static const bool limits_set = [] {
        exr::Header::setMaxImageSize(16384, 16384);
        exr::Header::setMaxTileSize(16384, 16384);
        return true;
    }();
    static_cast<void>(limits_set);
    ExrInput stream(source);
    exr::InputFile file(stream);
    const auto &window = file.header().dataWindow();
    const auto width =
        static_cast<std::int64_t>(window.max.x) - window.min.x + 1;
    const auto height =
        static_cast<std::int64_t>(window.max.y) - window.min.y + 1;
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384 ||
        std::abs(static_cast<std::int64_t>(window.min.x)) > 65536)
        throw std::length_error("OpenEXR data window exceeds image limits");
    RenderImageFile image;
    image.width = static_cast<std::uint32_t>(width);
    image.height = static_cast<std::uint32_t>(height);
    const auto pixels = image_pixels(image.width, image.height);
    std::map<std::string, std::vector<float>> rows;
    const auto prefix = std::max(0, -window.min.x);
    const auto row_size =
        static_cast<std::size_t>(width + std::abs(window.min.x));
    exr::FrameBuffer frame;
    for (auto i = file.header().channels().begin();
         i != file.header().channels().end(); ++i) {
        if (i.channel().xSampling != 1 || i.channel().ySampling != 1)
            throw std::invalid_argument(
                "subsampled OpenEXR channels unsupported");
        if (image.channels.size() >= 256 ||
            pixels > kMaxValues / (image.channels.size() + 1))
            throw std::length_error("OpenEXR channels exceed image limits");
        image.channels[i.name()].resize(pixels);
        auto &row = rows[i.name()];
        row.resize(row_size);
        frame.insert(i.name(),
                     exr::Slice(exr::FLOAT,
                                reinterpret_cast<char *>(row.data() + prefix),
                                sizeof(float), 0));
    }
    if (image.channels.empty())
        throw std::invalid_argument("OpenEXR image has no channels");
    file.setFrameBuffer(frame);
    for (std::int64_t y = window.min.y; y <= window.max.y; ++y) {
        file.readPixels(static_cast<int>(y));
        const auto offset =
            static_cast<std::size_t>(y - window.min.y) * image.width;
        for (auto &[name, out] : image.channels) {
            const auto &row = rows.at(name);
            std::copy_n(row.begin() + window.min.x + prefix, image.width,
                        out.begin() + static_cast<std::ptrdiff_t>(offset));
        }
    }
    for (auto i = file.header().begin(); i != file.header().end(); ++i)
        if (const auto *s =
                dynamic_cast<const exr::StringAttribute *>(&i.attribute()))
            image.metadata[i.name()] = s->value();
    return image;
}

} // namespace dcc
