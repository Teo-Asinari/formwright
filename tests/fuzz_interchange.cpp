#include "dcc/gltf_io.hpp"
#include "dcc/obj_io.hpp"

#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#if defined(_WIN32)
#include <process.h>
#define FORMWRIGHT_FUZZ_PID _getpid()
#else
#include <unistd.h>
#define FORMWRIGHT_FUZZ_PID getpid()
#endif

// These are intentionally small entry points: malformed input is expected to
// throw, while the sanitizer/libFuzzer runtime catches parser memory faults.
#if defined(FORMWRIGHT_FUZZ_GLTF)
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data,
                                      std::size_t size) {
    const auto path =
        std::filesystem::temp_directory_path() /
        ("formwright-fuzz-" + std::to_string(FORMWRIGHT_FUZZ_PID) + ".gltf");
    try {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char *>(data),
                  static_cast<std::streamsize>(size));
        out.close();
        (void)dcc::import_gltf(path);
    } catch (const std::exception &) {
    }
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return 0;
}
#else
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data,
                                      std::size_t size) {
    try {
        (void)dcc::import_obj_preview_source(
            std::string_view(reinterpret_cast<const char *>(data), size), {},
            "fuzz");
    } catch (const std::exception &) {
    }
    return 0;
}
#endif
