#pragma once
// Retopology: a new quad mesh traced over a dense one (the reference). Every
// vertex lives on the reference's surface; the mesh is quads and triangles.
// Positions are in the reference's local space, so the mirror plane is its
// own x = 0 and the finished mesh takes the reference's transform.

#include "dcc/core.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace dcc::retopo {

inline constexpr std::uint32_t npos = 0xFFFFFFFFU;

// The dense surface being traced, queried for the nearest surface point and
// for ray hits. Immutable once built.
class Reference {
  public:
    Reference() = default;
    Reference(std::span<const Vec3> positions,
              std::span<const std::uint32_t> indices);
    struct Hit {
        Vec3 point{}, normal{};
        float distance{};
    };
    [[nodiscard]] std::optional<Hit> raycast(Vec3 origin,
                                             Vec3 direction) const;
    // The nearest point on the surface, and the face normal there.
    [[nodiscard]] Hit closest(Vec3 point) const;
    [[nodiscard]] bool empty() const noexcept { return tris_.empty(); }
    // The bounding-box diagonal: the scale tolerances are measured against.
    [[nodiscard]] float size() const noexcept { return size_; }
    [[nodiscard]] double area() const noexcept { return area_; }
    [[nodiscard]] bool closed() const noexcept { return closed_; }
    [[nodiscard]] std::span<const Vec3> positions() const noexcept {
        return positions_;
    }
    [[nodiscard]] std::span<const std::uint32_t> indices() const noexcept {
        return indices_;
    }

  private:
    struct Node {
        Vec3 lo{}, hi{};
        std::uint32_t first{}, count{}; // leaf: tris_[first, first + count)
        std::uint32_t left{npos}, right{npos};
    };
    std::vector<Vec3> positions_;
    std::vector<std::uint32_t> indices_;
    std::vector<std::uint32_t> tris_;
    std::vector<Node> nodes_;
    float size_{};
    double area_{};
    bool closed_{};
    std::uint32_t build(std::uint32_t first, std::uint32_t count, int depth);
};

// A face: three or four vertices, counter-clockwise seen from outside.
struct Face {
    std::array<std::uint32_t, 4> v{npos, npos, npos, npos};
    std::uint8_t n{4};
    auto operator<=>(const Face &) const = default;
};

// The mirror plane, x = 0 in reference space, when `on`.
struct Mirror {
    bool on{};
    // Vertices this close to the plane (a fraction of the reference size)
    // are put on it and shared by both halves.
    float weld{0.004F};
};

struct Stats {
    std::size_t vertices{}, quads{}, triangles{};
    // Interior vertices with other than four faces around them.
    std::size_t poles{};
    std::size_t boundary_edges{}, nonmanifold_edges{};
    auto operator<=>(const Stats &) const = default;
};

class Mesh {
  public:
    std::vector<Vec3> positions;
    std::vector<Face> faces;

    // A vertex at `p`, put on the reference.
    std::uint32_t add_vertex(const Reference &ref, Vec3 p);
    // A face on existing vertices, in the order given; it is turned to agree
    // with its neighbours across shared edges (or, alone, to face out of the
    // reference). Refused (npos) for repeated vertices, an existing face on
    // the same vertices, or an edge that already has two faces.
    std::uint32_t add_face(const Reference &ref,
                           std::span<const std::uint32_t> verts);
    // A quad grown off boundary edge (a, b): new vertices at `to_a` and
    // `to_b` (or existing ones, when given), returns the face or npos.
    std::uint32_t extend_edge(const Reference &ref, std::uint32_t a,
                              std::uint32_t b, Vec3 to_a, Vec3 to_b);
    // Moves a vertex, keeping it on the reference.
    void move_vertex(const Reference &ref, std::uint32_t v, Vec3 to);
    // Relaxes vertices within `radius` of `center` (all of them for a
    // negative radius) toward the average of their neighbours, along the
    // surface, `iterations` times. Boundary vertices slide along the
    // boundary. Mirror-plane vertices stay on the plane.
    void relax(const Reference &ref, Vec3 center, float radius, float strength,
               int iterations, const Mirror &mirror = {},
               const std::vector<char> *only = nullptr);
    // Vertices within `rings` edges of a pole (an inner vertex without four
    // faces): where an automatic mesh is least regular.
    [[nodiscard]] std::vector<char> near_poles(int rings) const;
    void remove_face(std::uint32_t f);
    // Removes a vertex and every face on it.
    void remove_vertex(std::uint32_t v);
    // `drop` becomes `keep` everywhere; faces left degenerate are removed.
    void merge_vertices(std::uint32_t keep, std::uint32_t drop);
    // Drops vertices no face uses, renumbering the rest.
    void compact();

    // Mirror: the vertex on the other side for `v` (an existing one within
    // the weld distance, else a new one), and the mirrored copy of a face.
    std::uint32_t mirror_vertex(const Reference &ref, std::uint32_t v,
                                const Mirror &mirror);
    std::uint32_t mirror_face(const Reference &ref, std::uint32_t f,
                              const Mirror &mirror);
    // The existing vertex across the plane from `v` (v itself when on the
    // plane), or npos: unlike mirror_vertex, never adds one.
    [[nodiscard]] std::uint32_t mirror_partner(const Reference &ref,
                                               std::uint32_t v,
                                               const Mirror &mirror) const;
    // Puts vertices near the plane onto it.
    void weld_to_plane(const Reference &ref, const Mirror &mirror);

    [[nodiscard]] Stats stats() const;
    // Edges with one face, as vertex pairs in the face's winding.
    [[nodiscard]] std::vector<std::array<std::uint32_t, 2>>
    boundary_edges() const;
    [[nodiscard]] std::vector<std::uint32_t>
    vertex_faces(std::uint32_t v) const;
    // Triangles for drawing and for the scene: each quad split along its
    // shorter diagonal; `quad_second[t]` is 1 when triangle t is the second
    // half of the quad begun by triangle t - 1.
    void triangulate(std::vector<std::uint32_t> &indices,
                     std::vector<std::uint8_t> &quad_second) const;
    // The inverse: triangles back to faces, rejoining marked pairs.
    static Mesh from_triangles(std::span<const Vec3> positions,
                               std::span<const std::uint32_t> indices,
                               std::span<const std::uint8_t> quad_second);
    // Triangles back to faces without markings: pairs that make good quads
    // (near right angles, near flat) are joined, best first. A mesh that
    // was all quads comes back as it was.
    static Mesh from_triangles_paired(std::span<const Vec3> positions,
                                      std::span<const std::uint32_t> indices);
};

struct AutoOptions {
    // Faces wanted in the result (all quads); met to within about a third.
    std::uint32_t target_faces{2000};
    Mirror mirror{};
    // Edge flow. Off: an even mesh whose loops go wherever the remesh put
    // them. On: loops follow the surface's forms -- its principal curvature
    // directions -- through a smooth cross field and a lattice locked to it
    // (after Jakob et al., Instant Field-Aligned Meshes, 2015).
    bool follow_forms{false};
    // How strongly the cross field holds to curvature where the surface is
    // clearly curved more one way than the other, against staying smooth.
    float feature_weight{1.F};
    // For running on a worker: set to 0..1 as the work goes, and checked
    // between steps -- once raised, auto_retopo throws Cancelled.
    std::atomic<float> *progress{};
    const std::atomic<bool> *cancel{};
};
struct Cancelled : std::runtime_error {
    Cancelled() : std::runtime_error("retopo cancelled") {}
};
// An all-quad mesh over the reference at roughly `target_faces`: an even
// triangle remesh at twice the edge length, paired into quads and divided
// once (so every face is a quad), relaxed and kept on the surface. Edge flow
// follows the surface evenly, not its features: a start to refine by hand.
// With the mirror on, only the +X half is remeshed (cut cleanly at x = 0)
// and mirrored, so the result is exactly symmetric with a centre loop.
[[nodiscard]] Mesh auto_retopo(const Reference &ref,
                               const AutoOptions &options);

} // namespace dcc::retopo
