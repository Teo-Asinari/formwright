#pragma once

#include <filesystem>
#include <functional>

namespace dcc::detail {
// The writer must close its stream before returning. Replacement is atomic;
// a failed encode/write/install preserves the destination and removes scratch.
void write_render_file(
    const std::filesystem::path &destination,
    const std::function<void(const std::filesystem::path &)> &writer);
} // namespace dcc::detail
