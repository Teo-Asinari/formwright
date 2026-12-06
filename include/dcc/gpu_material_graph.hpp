#pragma once

// The GPU twin of render_material_graph: every node is one fragment-shader
// pass (a blur is six) into a float texture, so a 2K fill renders in
// milliseconds instead of seconds. It reproduces the CPU evaluator's
// sampling, wrapping and hashing texel for texel; what differs is float
// rounding, which the parity test bounds.
//
// Needs a current OpenGL 3.3 context with GLEW initialised, on the thread
// that owns it, for the whole life of the object.

#include "dcc/material_graph.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>

namespace dcc {

// An RGBA32F texture holding one node's image. A grayscale image is stored
// as (v, v, v, 1), so every node can read any input as colour.
struct GpuGraphTexture {
    std::uint32_t texture{};
    std::uint32_t size{};
    std::uint32_t channels{1};
};

class GpuMaterialGraph {
  public:
    GpuMaterialGraph();
    ~GpuMaterialGraph();
    GpuMaterialGraph(const GpuMaterialGraph &) = delete;
    GpuMaterialGraph &operator=(const GpuMaterialGraph &) = delete;

    // Renders every output. The textures belong to the caller until handed
    // back through release(); their sampling state is the caller's to set.
    // Throws what validate_material_graph throws, and std::runtime_error when
    // a shader will not build.
    [[nodiscard]] std::map<std::string, GpuGraphTexture>
    render(const MaterialGraph &, std::uint32_t size,
           const GraphInputs &inputs = {});
    [[nodiscard]] GpuGraphTexture render_node(const MaterialGraph &,
                                              std::string_view node,
                                              std::uint32_t size,
                                              const GraphInputs &inputs = {});
    void release(GpuGraphTexture &);
    void release(std::map<std::string, GpuGraphTexture> &);
    // Reads a result back, with the channel count it was made with.
    [[nodiscard]] static GraphImage read(const GpuGraphTexture &);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace dcc
