#pragma once
#include <vector>
namespace dcc::detail {
// Experimental benchmark oracle, available only in the separately compiled
// FORMWRIGHT_SCULPT_PROBE translation unit. Never used by the viewport.
std::vector<float> sculpt_distance_probe(const std::vector<float> &field,
                                         int reach, float limit);
} // namespace dcc::detail
