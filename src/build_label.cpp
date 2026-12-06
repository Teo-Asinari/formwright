// The release channel label, alone in this file: it is the one thing an
// install changes, so stamping it recompiles this and relinks, rather than
// every file that includes viewport_common.hpp.
#ifndef FORMWRIGHT_BUILD_LABEL
#define FORMWRIGHT_BUILD_LABEL ""
#endif

namespace formwright_viewport {
extern const char *const kBuildLabel;
const char *const kBuildLabel = FORMWRIGHT_BUILD_LABEL;
} // namespace formwright_viewport
