// The font and icon atlases, compiled here and only here. Their layout --
// sizes, line heights, glyph and icon rectangles -- is in the *_layout.inc
// headers every viewport source includes; the half megabyte of tables and
// pixels is not.
#include "stb_image.h"
#include "viewport_common.hpp"

namespace formwright_viewport {
#include "icons.inc"
#include "font_atlas.inc"

std::filesystem::path executable_directory() {
#if defined(_WIN32)
    std::array<char, 4096> path{};
    const auto size = GetModuleFileNameA(nullptr, path.data(),
                                         static_cast<DWORD>(path.size()));
    if (size == 0 || size >= path.size())
        return {};
    return std::filesystem::path(path.data()).parent_path();
#else
    std::array<char, 4096> path{};
    const auto size = readlink("/proc/self/exe", path.data(), path.size() - 1);
    if (size <= 0)
        return {};
    path[static_cast<std::size_t>(size)] = '\0';
    return std::filesystem::path(path.data()).parent_path();
#endif
}

const unsigned char *icon_atlas_pixels() {
    static const std::vector<unsigned char> pixels = [] {
        const auto size = static_cast<std::size_t>(kIconAtlasW) *
                          static_cast<std::size_t>(kIconAtlasH) * 4;
        std::vector<unsigned char> out(size, 0);
        int w{}, h{}, channels{};
        unsigned char *decoded = stbi_load_from_memory(
            kIconAtlasPng, static_cast<int>(sizeof kIconAtlasPng), &w, &h,
            &channels, 4);
        // The PNG is generated with the layout, so a mismatch means a broken
        // build. Leave the icons blank rather than read past the image.
        if (decoded != nullptr && w == kIconAtlasW && h == kIconAtlasH)
            std::memcpy(out.data(), decoded, size);
        else
            std::cerr << "icon atlas: embedded PNG did not decode\n";
        stbi_image_free(decoded);
        return out;
    }();
    return pixels.data();
}

GLuint upload_splash_texture(int &width, int &height) {
    const std::filesystem::path candidates[]{
        executable_directory() / "formwright_splash.png",
        std::filesystem::path(FORMWRIGHT_RESOURCE_DIR) / "formwright_splash.png",
        std::filesystem::path("resources") / "formwright_splash.png",
        std::filesystem::path("formwright_splash.png")};
    unsigned char *pixels = nullptr;
    int channels{};
    for (const auto &path : candidates) {
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in)
            continue;
        const auto size = in.tellg();
        if (size <= 0 || size > 16 * 1024 * 1024)
            continue;
        std::vector<unsigned char> bytes(static_cast<std::size_t>(size));
        in.seekg(0);
        if (!in.read(reinterpret_cast<char *>(bytes.data()), size))
            continue;
        pixels =
            stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()),
                                  &width, &height, &channels, 4);
        if (pixels != nullptr)
            break;
    }
    if (pixels == nullptr)
        return 0;
    GLuint texture{};
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, pixels);
    stbi_image_free(pixels);
    // Mipmapped: the loading screen blurs it by sampling coarse levels.
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                    GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return texture;
}
} // namespace formwright_viewport
