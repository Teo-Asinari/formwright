// Single translation unit for the vendored single-header libraries. They are
// third-party sources and do not compile clean under this project's warning
// set, so the implementations live here alone with warnings relaxed rather
// than weakening the flags everywhere else.

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wcast-qual"
#pragma GCC diagnostic ignored "-Wold-style-cast"
#pragma GCC diagnostic ignored "-Wdouble-promotion"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#elif defined(_MSC_VER)
#pragma warning(push, 0)
#endif

#define CGLTF_IMPLEMENTATION
#include "cgltf.h"

// PNG and JPEG for textures, Radiance HDR for world environments, and PSD,
// TGA and BMP for brush alphas and stencils (ZBrush alpha packs ship as PSD;
// the image dialog has always offered TGA and BMP). No GIF or PIC: every
// decoder enabled is parser surface exposed to untrusted files.
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_HDR
#define STBI_ONLY_PSD
#define STBI_ONLY_TGA
#define STBI_ONLY_BMP
#define STBI_NO_STDIO
#define STBI_NO_FAILURE_STRINGS
#include "stb_image.h"

// PNG only, and to a callback rather than to a FILE*: the one thing that has
// to leave the application is a painted channel, and the caller owns where the
// bytes land so the atomic-write rules stay in one place.
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif
