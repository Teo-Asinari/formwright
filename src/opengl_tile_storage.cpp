#include "dcc/opengl_tile_storage.hpp"
#include <GL/glew.h>
#include <map>
#include <stdexcept>

namespace dcc {
struct OpenGlGpuTileStorage::Impl {
    struct Allocation {
        GLuint name{};
        std::uint32_t width{}, height{};
    };
    std::map<GpuTileHandle, Allocation> allocations;
    GpuTileHandle next{1};
    bool context{true};
};
OpenGlGpuTileStorage::OpenGlGpuTileStorage()
    : impl_(std::make_unique<Impl>()) {}
OpenGlGpuTileStorage::~OpenGlGpuTileStorage() {
    if (impl_->context)
        for (const auto &[handle, a] : impl_->allocations) {
            (void)handle;
            if (a.name)
                glDeleteTextures(1, &a.name);
        }
}
GpuTileHandle OpenGlGpuTileStorage::create(std::uint32_t width,
                                           std::uint32_t height) {
    if (!impl_->context)
        throw std::logic_error("OpenGL context was abandoned");
    GLuint name{};
    glGenTextures(1, &name);
    if (!name)
        throw std::runtime_error("cannot allocate OpenGL texture");
    glBindTexture(GL_TEXTURE_2D, name);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(width),
                 static_cast<GLsizei>(height), 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 nullptr);
    const auto handle = impl_->next++;
    impl_->allocations.emplace(handle, Impl::Allocation{name, width, height});
    return handle;
}
void OpenGlGpuTileStorage::destroy(GpuTileHandle handle) noexcept {
    const auto it = impl_->allocations.find(handle);
    if (it == impl_->allocations.end())
        return;
    if (impl_->context)
        glDeleteTextures(1, &it->second.name);
    impl_->allocations.erase(it);
}
void OpenGlGpuTileStorage::upload(GpuTileHandle handle,
                                  std::span<const std::uint8_t> bytes) {
    if (!impl_->context)
        throw std::logic_error("OpenGL context was abandoned");
    const auto it = impl_->allocations.find(handle);
    if (it == impl_->allocations.end())
        throw std::invalid_argument("unknown OpenGL tile handle");
    const auto &a = it->second;
    if (bytes.size() != static_cast<std::size_t>(a.width) * a.height * 4)
        throw std::invalid_argument("OpenGL tile upload byte count mismatch");
    glBindTexture(GL_TEXTURE_2D, a.name);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>(a.width),
                    static_cast<GLsizei>(a.height), GL_RGBA, GL_UNSIGNED_BYTE,
                    bytes.data());
}
void OpenGlGpuTileStorage::download(GpuTileHandle handle,
                                    std::span<std::uint8_t> bytes) {
    if (!impl_->context)
        throw std::logic_error("OpenGL context was abandoned");
    const auto it = impl_->allocations.find(handle);
    if (it == impl_->allocations.end())
        throw std::invalid_argument("unknown OpenGL tile handle");
    const auto &a = it->second;
    if (bytes.size() != static_cast<std::size_t>(a.width) * a.height * 4)
        throw std::invalid_argument(
            "OpenGL tile download byte count mismatch");
    glBindTexture(GL_TEXTURE_2D, a.name);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, bytes.data());
}
void OpenGlGpuTileStorage::abandon_context() noexcept {
    if (!impl_->context)
        return;
    impl_->context = false;
    for (auto &[handle, a] : impl_->allocations) {
        (void)handle;
        a.name = 0;
    }
}
void OpenGlGpuTileStorage::restore_context() {
    if (impl_->context)
        throw std::logic_error("OpenGL context is already active");
    for (auto &[handle, a] : impl_->allocations) {
        (void)handle;
        GLuint name{};
        glGenTextures(1, &name);
        if (!name) {
            for (auto &[rollback, old] : impl_->allocations) {
                (void)rollback;
                if (old.name)
                    glDeleteTextures(1, &old.name);
                old.name = 0;
            }
            throw std::runtime_error("cannot restore OpenGL texture");
        }
        a.name = name;
        glBindTexture(GL_TEXTURE_2D, name);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(a.width),
                     static_cast<GLsizei>(a.height), 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, nullptr);
    }
    impl_->context = true;
}
} // namespace dcc
