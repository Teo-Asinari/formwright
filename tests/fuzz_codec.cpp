#include "dcc/core.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data,
                                      std::size_t size) {
    const std::string input(reinterpret_cast<const char *>(data), size);
    try {
        const auto decoded = dcc::deserialize(input);
        const auto canonical = dcc::serialize(decoded);
        (void)dcc::deserialize(canonical);
    } catch (const std::exception &) {
        // Malformed arbitrary input is expected to be rejected with an
        // exception.
    }
    return 0;
}
