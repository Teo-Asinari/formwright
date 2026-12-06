#pragma once

#include "dcc/preview_io.hpp"
#include <cstdint>
#include <span>
#include <vector>

namespace dcc {

// Parametric primitive meshes. Every generator emits positions, normals and
// UVs, because a mesh with no UVs cannot be texture painted at all -- an
// unwrapped primitive would arrive in the viewport already useless for half of
// what the viewport is for.
//
// These are display meshes (PreviewVertex), not transactional `Mesh` values.
// The viewport keeps geometry display-side on purpose; only object identity
// goes through the core.
enum class PrimitiveKind : std::uint8_t {
    plane,
    cube,
    circle,
    uv_sphere,
    ico_sphere,
    cylinder,
    cone,
    torus,
    grid,
    count
};

// Every parameter any primitive takes, in one struct. A per-kind union would
// save a few bytes and cost the adjust-last panel the ability to keep a value
// while you switch kinds, which is the more useful property.
struct PrimitiveParams {
    float size{1.F};    // plane, cube, grid: full edge length
    float radius{0.5F}; // circle, spheres, cylinder, cone, torus: major radius
    float depth{1.F};   // cylinder, cone: full height
    float minor_radius{0.15F};  // torus: tube radius
    std::uint32_t segments{32}; // radial divisions
    std::uint32_t rings{16};    // vertical divisions (uv_sphere, torus tube)
    std::uint32_t subdivisions{2}; // ico_sphere only
    std::uint32_t divisions{10};   // grid: cells per side
};

// One editable parameter of one primitive, for the adjust-last panel. The
// panel is generic over this rather than switching on the kind, so a new
// primitive needs no UI code at all.
struct PrimitiveField {
    const char *name;
    // Pointer-to-member into PrimitiveParams. Exactly one is non-null.
    float PrimitiveParams::*real;
    std::uint32_t PrimitiveParams::*integer;
    float low, high;
};

// Which parameters this kind actually reads, in display order. A kind never
// exposes a field it ignores: a torus with an editable `depth` that changes
// nothing is worse than no field at all.
[[nodiscard]] std::span<const PrimitiveField>
primitive_fields(PrimitiveKind kind);

// Display name, and the name a new object gets.
[[nodiscard]] const char *primitive_name(PrimitiveKind kind);

// Defaults for a kind. Not one shared default: a torus whose minor radius is
// the cube's edge length is inside out.
[[nodiscard]] PrimitiveParams primitive_defaults(PrimitiveKind kind);

// Clamp every field this kind reads into its own range, so a generator never
// sees a zero radius or a one-segment ring. Applied by build_primitive too;
// exposed because the panel wants to show the clamped value it will get.
void clamp_primitive_params(PrimitiveKind kind, PrimitiveParams &params);

struct PrimitiveMesh {
    std::vector<PreviewVertex> vertices;
    std::vector<std::uint32_t> indices;
};

// Build the mesh. Parameters are clamped first, so this cannot fail and never
// returns a degenerate mesh for in-range-ish input. Winding is
// counter-clockwise seen from outside, matching the rest of the preview path.
[[nodiscard]] PrimitiveMesh build_primitive(PrimitiveKind kind,
                                            const PrimitiveParams &params);

} // namespace dcc
