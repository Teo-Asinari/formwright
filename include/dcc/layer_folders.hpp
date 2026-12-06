#pragma once

// Layer folders, shared by the viewport's paint stack and saved projects.
//
// A folder is a layer with no texels that holds the layers directly below it
// in the stack: each member names it by id in `parent` (0 is the top level),
// and members sit contiguously under their folder, nested folders included.
// Folders pass through, as Impasto's groups do: a member composites into the
// stack as it would outside, with its opacity scaled by every folder holding
// it and hidden when any of them is.
//
// `Layer` needs `id`, `parent`, `folder`, `visible` and `opacity`.

#include <cstddef>
#include <cstdint>
#include <span>

namespace dcc {

// Folders nest at most this deep; deeper chains read as hidden, which also
// stops a corrupt cycle.
inline constexpr int kMaxFolderDepth = 16;

// The opacity layer `i` composites with: its own times its folders', or 0
// when it or one of them is hidden. A folder itself answers its own product
// too, though nothing composites it.
template <typename Layer>
[[nodiscard]] float folder_opacity(std::span<const Layer> layers,
                                   std::size_t i) noexcept {
    if (i >= layers.size() || !layers[i].visible)
        return 0.F;
    float opacity = layers[i].opacity;
    std::uint32_t parent = layers[i].parent;
    for (int depth = 0; parent != 0; ++depth) {
        if (depth >= kMaxFolderDepth)
            return 0.F;
        const Layer *found = nullptr;
        for (const auto &l : layers)
            if (l.id == parent && l.folder)
                found = &l;
        if (found == nullptr)
            break; // a dangling parent is top level
        if (!found->visible)
            return 0.F;
        opacity *= found->opacity;
        parent = found->parent;
    }
    return opacity;
}

// Whether layer `i` is `folder` or held by it, at any depth.
template <typename Layer>
[[nodiscard]] bool in_folder(std::span<const Layer> layers, std::size_t i,
                             std::uint32_t folder) noexcept {
    if (i >= layers.size())
        return false;
    std::uint32_t at = layers[i].id;
    for (int depth = 0; depth <= kMaxFolderDepth && at != 0; ++depth) {
        if (at == folder)
            return true;
        std::uint32_t next = 0;
        for (const auto &l : layers)
            if (l.id == at)
                next = l.parent;
        at = next;
    }
    return false;
}

// The lowest index of layer `i`'s block: `i` itself for a plain layer, its
// deepest last member for a folder. The block is [result, i].
template <typename Layer>
[[nodiscard]] std::size_t folder_block_start(std::span<const Layer> layers,
                                             std::size_t i) noexcept {
    if (i >= layers.size() || !layers[i].folder)
        return i;
    std::size_t start = i;
    while (start > 0 && in_folder(layers, start - 1, layers[i].id))
        --start;
    return start;
}

} // namespace dcc
