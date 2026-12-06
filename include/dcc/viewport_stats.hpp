#pragma once
#include <cstdint>
#include <string>

namespace dcc::viewport_stats {
std::string format_count(std::uint64_t value);
std::string format_bytes(std::uint64_t value);
std::string format_pct(std::uint64_t used, std::uint64_t total);
std::uint64_t system_ram_bytes();
std::uint64_t process_ram_bytes();

// What the GPU is running at, from NVIDIA's management library when the
// driver ships it; valid is false on any other GPU. A laptop GPU that is hot
// or on battery clocks down, and the same frame then takes several times as
// long, so a timing means little without this beside it.
struct GpuHealth {
    bool valid = false;
    unsigned clock_mhz = 0, max_clock_mhz = 0, temperature_c = 0;
    double power_w = 0.0;
    // NVML's clock event reasons: why the clock is below its maximum.
    std::uint64_t reasons = 0;
};
GpuHealth gpu_health();
// The reasons as words, e.g. "idle, sw thermal"; "none" for none.
std::string describe_clock_reasons(std::uint64_t reasons);
// "AC", "battery 85%", or "unknown".
std::string power_source();
} // namespace dcc::viewport_stats
