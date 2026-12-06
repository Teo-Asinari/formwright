#pragma once

// Per-process scratch files for tests that write journals.
//
// A fixed path under the system temp directory is shared with every other copy
// of the test running on the machine, and two of them racing to create and
// remove one journal hang rather than fail. The process id in the name keeps
// concurrent runs (a sanitizer build beside a normal one, say) apart.

#include <filesystem>
#include <string>

#if defined(_WIN32)
#include <process.h>
#define FORMWRIGHT_TEST_PID _getpid()
#else
#include <unistd.h>
#define FORMWRIGHT_TEST_PID getpid()
#endif

namespace dcc::test {

// A fresh path in the temp directory: `<stem>.<pid><extension>`, with anything
// a previous run of this process id left there removed.
inline std::filesystem::path
scratch_path(const std::string &stem,
             const std::string &extension = ".journal") {
    const auto path =
        std::filesystem::temp_directory_path() /
        (stem + '.' + std::to_string(FORMWRIGHT_TEST_PID) + extension);
    std::filesystem::remove(path);
    return path;
}

// Removes a scratch journal and the lock file Journal creates beside it, so
// per-process names do not pile up in the temp directory.
inline void remove_scratch(const std::filesystem::path &path) {
    std::filesystem::remove(path);
    std::filesystem::remove(std::filesystem::path{path.string() + ".lock"});
}

} // namespace dcc::test
