#pragma once
// UI text, rasterized by FreeType at the exact physical pixel size it is
// drawn at, instead of one baked 20 px bitmap resampled to every size.
//
// The UI is laid out in logical units; `pixel_scale` physical pixels make
// one (the display's scaling: 2.5 on a 4K panel at 250%). A glyph is
// rendered at its size times that scale with light hinting, cached in one
// R8 atlas, and placed on whole physical pixels, so text is as sharp as the
// panel allows at any scale. Needs a GL context for the atlas texture.

#include <GL/glew.h>

#include <string_view>
#include <vector>

namespace formwright_viewport {

struct UiVertex;

// The atlas is square; texel (0, 0) to (3, 3) is solid, which untextured UI
// shapes sample.
inline constexpr int kUiAtlasSize = 2048;

// Base sizes, in logical pixels at scale 1: the proportional UI face and
// the monospaced one.
inline constexpr float kUiTextPx = 20.F;
inline constexpr float kMonoTextPx = 16.F;

void ui_fonts_init(float pixel_scale);
void ui_fonts_set_scale(float pixel_scale);
[[nodiscard]] float ui_pixel_scale();
// The atlas texture, with any glyphs rendered since the last call uploaded.
[[nodiscard]] GLuint ui_fonts_texture();
void ui_fonts_release();

// Logical advance of `ch` at `scale` times the face's base size.
[[nodiscard]] float ui_glyph_advance(unsigned char ch, float scale, bool mono);
// Quads for `text`, its line box's top at `line_top`; `ascent` is the
// face's logical ascent at scale 1 (the baseline's depth below the top).
void ui_text_quads(std::vector<UiVertex> &verts, float x, float line_top,
                   std::string_view text, float r, float g, float b, float a,
                   float scale, bool mono, float ascent);

} // namespace formwright_viewport
