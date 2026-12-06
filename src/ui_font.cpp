#include "ui_font.hpp"

#include "viewport_common.hpp"

#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <unordered_map>

namespace formwright_viewport {
namespace {

// Inter Regular and JetBrains Mono NL Regular (SIL OFL 1.1), compiled in by
// cmake/embed_binary.cmake as kInterTtf and kMonoTtf.
#include "ui_font_inter.inc"
#include "ui_font_mono.inc"

// Coverage is raised to this power as glyphs are rasterized. Light text on a
// dark ground reads thinner than its coverage says; this puts the weight
// back, as the platform text renderers' contrast settings do.
constexpr float kTextGamma = 0.78F;

struct Glyph {
    std::uint16_t x{}, y{}, w{}, h{};
    std::int16_t left{}, top{}; // bitmap offset from the pen, physical px
    float advance{};            // physical px, unhinted
};

struct Fonts {
    FT_Library library{};
    FT_Face ui{}, mono{};
    float scale{1.F};
    std::vector<std::uint8_t> pixels;
    GLuint texture{};
    int dirty_y0{kUiAtlasSize}, dirty_y1{0};
    // Shelf packing: rows of glyphs, left to right.
    int shelf_x{4}, shelf_y{0}, shelf_h{4};
    std::unordered_map<std::uint32_t, Glyph> glyphs;
    std::array<std::uint8_t, 256> gamma{};
};

Fonts &fonts() {
    static Fonts f;
    return f;
}

void reset_atlas(Fonts &f) {
    f.pixels.assign(static_cast<std::size_t>(kUiAtlasSize) * kUiAtlasSize, 0);
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            f.pixels[static_cast<std::size_t>(y * kUiAtlasSize + x)] = 255;
    f.glyphs.clear();
    f.shelf_x = 4;
    f.shelf_y = 0;
    f.shelf_h = 4;
    f.dirty_y0 = 0;
    f.dirty_y1 = kUiAtlasSize;
}

FT_Face open_face(FT_Library library, const unsigned char *data,
                  std::size_t size) {
    FT_Face face{};
    if (FT_New_Memory_Face(library, data, static_cast<FT_Long>(size), 0,
                           &face) != 0)
        throw std::runtime_error("cannot load the UI font");
    return face;
}

std::uint32_t key(bool mono, int px, unsigned char ch) {
    return (mono ? 1U << 31U : 0U) | (static_cast<std::uint32_t>(px) << 8U) |
           ch;
}

int physical_px(float scale_, float base) {
    return std::max(
        4, static_cast<int>(std::lround(base * scale_ * fonts().scale)));
}

const Glyph &glyph(bool mono, int px, unsigned char ch) {
    auto &f = fonts();
    if (ch < 32 || ch > 126)
        ch = '?';
    const auto k = key(mono, px, ch);
    if (const auto found = f.glyphs.find(k); found != f.glyphs.end())
        return found->second;
    FT_Face face = mono ? f.mono : f.ui;
    FT_Set_Pixel_Sizes(face, 0, static_cast<FT_UInt>(px));
    Glyph g;
    // Light hinting: outlines snapped to the pixel grid vertically only,
    // widths left true, as Chrome and FreeType-based desktops render.
    if (FT_Load_Char(face, ch, FT_LOAD_RENDER | FT_LOAD_TARGET_LIGHT) == 0) {
        const FT_Bitmap &bitmap = face->glyph->bitmap;
        g.advance = static_cast<float>(face->glyph->advance.x) / 64.F;
        g.left = static_cast<std::int16_t>(face->glyph->bitmap_left);
        g.top = static_cast<std::int16_t>(face->glyph->bitmap_top);
        const int w = static_cast<int>(bitmap.width);
        const int h = static_cast<int>(bitmap.rows);
        if (w > 0 && h > 0) {
            if (f.shelf_x + w + 1 > kUiAtlasSize) {
                f.shelf_x = 0;
                f.shelf_y += f.shelf_h + 1;
                f.shelf_h = 0;
            }
            if (f.shelf_y + h + 1 > kUiAtlasSize) {
                // Full: start over. Text already queued this frame keeps
                // its old coordinates for one frame at most.
                reset_atlas(f);
                return glyph(mono, px, ch);
            }
            g.x = static_cast<std::uint16_t>(f.shelf_x);
            g.y = static_cast<std::uint16_t>(f.shelf_y);
            g.w = static_cast<std::uint16_t>(w);
            g.h = static_cast<std::uint16_t>(h);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    f.pixels[static_cast<std::size_t>(f.shelf_y + y) *
                                 kUiAtlasSize +
                             static_cast<std::size_t>(f.shelf_x + x)] =
                        f.gamma[bitmap.buffer[y * bitmap.pitch + x]];
            f.dirty_y0 = std::min(f.dirty_y0, f.shelf_y);
            f.dirty_y1 = std::max(f.dirty_y1, f.shelf_y + h);
            f.shelf_x += w + 1;
            f.shelf_h = std::max(f.shelf_h, h);
        }
    }
    return f.glyphs.emplace(k, g).first->second;
}

} // namespace

void ui_fonts_init(float pixel_scale) {
    auto &f = fonts();
    if (f.library == nullptr) {
        if (FT_Init_FreeType(&f.library) != 0)
            throw std::runtime_error("cannot start FreeType");
        f.ui = open_face(f.library, kInterTtf, sizeof(kInterTtf));
        f.mono = open_face(f.library, kMonoTtf, sizeof(kMonoTtf));
        for (int i = 0; i < 256; ++i)
            f.gamma[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(
                std::lround(255.0 * std::pow(i / 255.0, kTextGamma)));
    }
    f.scale = pixel_scale;
    reset_atlas(f);
    if (f.texture == 0) {
        glGenTextures(1, &f.texture);
        glBindTexture(GL_TEXTURE_2D, f.texture);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, kUiAtlasSize, kUiAtlasSize, 0,
                     GL_RED, GL_UNSIGNED_BYTE, nullptr);
        // Glyphs land on whole pixels at their own size: nothing to filter.
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
}

void ui_fonts_set_scale(float pixel_scale) {
    if (pixel_scale != fonts().scale)
        ui_fonts_init(pixel_scale);
}

float ui_pixel_scale() { return fonts().scale; }

GLuint ui_fonts_texture() {
    auto &f = fonts();
    if (f.dirty_y1 > f.dirty_y0 && f.texture != 0) {
        glBindTexture(GL_TEXTURE_2D, f.texture);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, f.dirty_y0, kUiAtlasSize,
                        f.dirty_y1 - f.dirty_y0, GL_RED, GL_UNSIGNED_BYTE,
                        f.pixels.data() +
                            static_cast<std::size_t>(f.dirty_y0) *
                                kUiAtlasSize);
        glBindTexture(GL_TEXTURE_2D, 0);
        f.dirty_y0 = kUiAtlasSize;
        f.dirty_y1 = 0;
    }
    return f.texture;
}

void ui_fonts_release() {
    auto &f = fonts();
    if (f.texture != 0)
        glDeleteTextures(1, &f.texture);
    f.texture = 0;
}

float ui_glyph_advance(unsigned char ch, float scale, bool mono) {
    const int px = physical_px(scale, mono ? kMonoTextPx : kUiTextPx);
    return glyph(mono, px, ch).advance / fonts().scale;
}

void ui_text_quads(std::vector<UiVertex> &verts, float x, float line_top,
                   std::string_view text, float r, float g, float b, float a,
                   float scale, bool mono, float ascent) {
    const float s = fonts().scale;
    const int px = physical_px(scale, mono ? kMonoTextPx : kUiTextPx);
    const float texel = 1.F / static_cast<float>(kUiAtlasSize);
    // The pen runs in physical pixels; each glyph starts on a whole one, and
    // so does the baseline.
    float pen = x * s;
    const float baseline = std::round((line_top + ascent * scale) * s);
    for (const char raw : text) {
        const auto &gl = glyph(mono, px, static_cast<unsigned char>(raw));
        if (gl.w > 0 && gl.h > 0) {
            const float x0 =
                (std::round(pen) + static_cast<float>(gl.left)) / s;
            const float y0 = (baseline - static_cast<float>(gl.top)) / s;
            const float x1 = x0 + static_cast<float>(gl.w) / s;
            const float y1 = y0 + static_cast<float>(gl.h) / s;
            const float u0 = static_cast<float>(gl.x) * texel;
            const float v0 = static_cast<float>(gl.y) * texel;
            const float u1 = static_cast<float>(gl.x + gl.w) * texel;
            const float v1 = static_cast<float>(gl.y + gl.h) * texel;
            const UiVertex q[6] = {
                {x0, y0, u0, v0, r, g, b, a, 0},
                {x1, y0, u1, v0, r, g, b, a, 0},
                {x1, y1, u1, v1, r, g, b, a, 0},
                {x0, y0, u0, v0, r, g, b, a, 0},
                {x1, y1, u1, v1, r, g, b, a, 0},
                {x0, y1, u0, v1, r, g, b, a, 0},
            };
            verts.insert(verts.end(), q, q + 6);
        }
        pen += gl.advance;
    }
}

} // namespace formwright_viewport
