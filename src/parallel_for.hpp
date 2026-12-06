#pragma once
// Internal: a small persistent thread pool for the sculpt hot paths. Not part
// of the public headers -- callers see only dcc::set_sculpt_threads.
#include <cstddef>
#include <functional>

namespace dcc::detail {

// Runs body(begin, end) over [0, count) in contiguous blocks of at least
// `grain` items, on the pool's workers and the calling thread, and returns
// when every block is done. Runs on the caller alone for small ranges, with
// one thread configured, or while another caller holds the pool. Blocks are
// handed out in order but finish in any order, so a body must write only its
// own range.
void parallel_for(std::size_t count, std::size_t grain,
                  const std::function<void(std::size_t, std::size_t)> &body);

} // namespace dcc::detail
