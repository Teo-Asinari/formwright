#include "dcc/opengl_paint_resources.hpp"

#include <GL/glew.h>

#include <map>
#include <stdexcept>

#include <vector>
namespace dcc {
struct OpenGlPaintResourceProvider::Impl {
    struct Texture {
        GLuint name{};
        std::uint32_t width{}, height{};
    };
    struct Framebuffer {
        GLuint name{};
    };
    std::map<PaintTextureId, Texture> textures;
    std::map<PaintFramebufferId, Framebuffer> framebuffers;
    PaintTextureId next_texture{1};
    PaintFramebufferId next_framebuffer{1};
};

OpenGlPaintResourceProvider::OpenGlPaintResourceProvider()
    : impl_(std::make_unique<Impl>()) {}
OpenGlPaintResourceProvider::~OpenGlPaintResourceProvider() {
    for (const auto &[id, framebuffer] : impl_->framebuffers) {
        static_cast<void>(id);
        glDeleteFramebuffers(1, &framebuffer.name);
    }
    for (const auto &[id, texture] : impl_->textures) {
        static_cast<void>(id);
        glDeleteTextures(1, &texture.name);
    }
}
PaintTextureId
OpenGlPaintResourceProvider::create_texture(PaintTextureDesc desc) {
    if (desc.width == 0 || desc.height == 0 ||
        desc.format != PaintTextureFormat::rgba8)
        throw std::invalid_argument("invalid OpenGL paint texture");
    GLuint name{};
    glGenTextures(1, &name);
    if (name == 0)
        throw std::runtime_error("cannot allocate paint texture");
    glBindTexture(GL_TEXTURE_2D, name);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(desc.width),
                 static_cast<GLsizei>(desc.height), 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    const auto id = impl_->next_texture++;
    impl_->textures.emplace(id, Impl::Texture{name, desc.width, desc.height});
    return id;
}
void OpenGlPaintResourceProvider::destroy_texture(PaintTextureId id) noexcept {
    const auto it = impl_->textures.find(id);
    if (it == impl_->textures.end())
        return;
    glDeleteTextures(1, &it->second.name);
    impl_->textures.erase(it);
}
PaintFramebufferId OpenGlPaintResourceProvider::create_framebuffer(
    std::span<const PaintTextureId> color, PaintTextureId depth_stencil) {
    if (color.empty() || depth_stencil != 0)
        throw std::invalid_argument("invalid paint framebuffer attachments");
    GLuint fbo{};
    glGenFramebuffers(1, &fbo);
    if (fbo == 0)
        throw std::runtime_error("cannot allocate paint framebuffer");
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    std::vector<GLenum> attachments;
    attachments.reserve(color.size());
    for (std::size_t i = 0; i < color.size(); ++i) {
        const auto it = impl_->textures.find(color[i]);
        if (it == impl_->textures.end()) {
            glDeleteFramebuffers(1, &fbo);
            throw std::invalid_argument("unknown paint texture");
        }
        glFramebufferTexture2D(GL_FRAMEBUFFER,
                               static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + i),
                               GL_TEXTURE_2D, it->second.name, 0);
        attachments.push_back(static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + i));
    }
    glDrawBuffers(static_cast<GLsizei>(attachments.size()),
                  attachments.data());
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteFramebuffers(1, &fbo);
        throw std::runtime_error("paint framebuffer incomplete");
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    const auto id = impl_->next_framebuffer++;
    impl_->framebuffers.emplace(id, Impl::Framebuffer{fbo});
    return id;
}
void OpenGlPaintResourceProvider::destroy_framebuffer(
    PaintFramebufferId id) noexcept {
    const auto it = impl_->framebuffers.find(id);
    if (it == impl_->framebuffers.end())
        return;
    glDeleteFramebuffers(1, &it->second.name);
    impl_->framebuffers.erase(it);
}
void OpenGlPaintResourceProvider::readback(PaintTextureId id,
                                           ImageRegion region,
                                           std::span<std::uint8_t> bytes) {
    const auto it = impl_->textures.find(id);
    if (it == impl_->textures.end())
        throw std::invalid_argument("unknown paint texture");
    const auto &texture = it->second;
    if (region.width == 0 || region.height == 0 || region.x > texture.width ||
        region.y > texture.height || region.width > texture.width - region.x ||
        region.height > texture.height - region.y ||
        bytes.size() !=
            static_cast<std::size_t>(region.width) * region.height * 4)
        throw std::invalid_argument("invalid paint readback region");
    GLuint fbo{};
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, texture.name, 0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(static_cast<GLint>(region.x), static_cast<GLint>(region.y),
                 static_cast<GLsizei>(region.width),
                 static_cast<GLsizei>(region.height), GL_RGBA,
                 GL_UNSIGNED_BYTE, bytes.data());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
}
void OpenGlPaintResourceProvider::upload(PaintTextureId id, ImageRegion region,
                                         std::span<const std::uint8_t> bytes) {
    const auto it = impl_->textures.find(id);
    if (it == impl_->textures.end())
        throw std::invalid_argument("unknown paint texture");
    const auto &texture = it->second;
    if (region.width == 0 || region.height == 0 || region.x > texture.width ||
        region.y > texture.height || region.width > texture.width - region.x ||
        region.height > texture.height - region.y ||
        bytes.size() !=
            static_cast<std::size_t>(region.width) * region.height * 4)
        throw std::invalid_argument("invalid paint upload region");
    glBindTexture(GL_TEXTURE_2D, texture.name);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(region.x),
                    static_cast<GLint>(region.y),
                    static_cast<GLsizei>(region.width),
                    static_cast<GLsizei>(region.height), GL_RGBA,
                    GL_UNSIGNED_BYTE, bytes.data());
}
} // namespace dcc
