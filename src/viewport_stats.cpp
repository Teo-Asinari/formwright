#include "dcc/viewport_stats.hpp"
#include <cstdio>
#include <fstream>
#include <type_traits>
#include <utility>
#if defined(_WIN32)
#include <windows.h>
// The Win32 headers below need <windows.h> first; this line keeps
// include sorting from moving them above it.
#include <psapi.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace dcc::viewport_stats {
std::string format_count(std::uint64_t n) {
    char buf[32];
    if (n >= 1000000) {
        std::snprintf(buf, sizeof(buf), "%.2fM",
                      static_cast<double>(n) / 1000000.0);
        return buf;
    }
    if (n >= 10000) {
        std::snprintf(buf, sizeof(buf), "%.1fk",
                      static_cast<double>(n) / 1000.0);
        return buf;
    }
    return std::to_string(n);
}
std::string format_bytes(std::uint64_t n) {
    char buf[32];
    if (n >= 1024ull * 1024 * 1024) {
        std::snprintf(buf, sizeof(buf), "%.1f GB",
                      static_cast<double>(n) / (1024.0 * 1024.0 * 1024.0));
        return buf;
    }
    if (n >= 1024ull * 1024) {
        std::snprintf(buf, sizeof(buf), "%.0f MB",
                      static_cast<double>(n) / (1024.0 * 1024.0));
        return buf;
    }
    if (n >= 1024ull) {
        std::snprintf(buf, sizeof(buf), "%.0f KB",
                      static_cast<double>(n) / 1024.0);
        return buf;
    }
    if (n != 0) {
        std::snprintf(buf, sizeof(buf), "%llu B",
                      static_cast<unsigned long long>(n));
        return buf;
    }
    return "0 B";
}
std::string format_pct(std::uint64_t used, std::uint64_t total) {
    if (total == 0)
        return {};
    char buf[16];
    const double p =
        100.0 * static_cast<double>(used) / static_cast<double>(total);
    std::snprintf(buf, sizeof(buf), p < 9.95 ? "%.1f%%" : "%.0f%%", p);
    return buf;
}
std::uint64_t system_ram_bytes() {
#if defined(_WIN32)
    MEMORYSTATUSEX st{};
    st.dwLength = sizeof(st);
    return GlobalMemoryStatusEx(&st) ? st.ullTotalPhys : 0;
#else
    const long pages = sysconf(_SC_PHYS_PAGES), page = sysconf(_SC_PAGESIZE);
    return pages > 0 && page > 0 ? static_cast<std::uint64_t>(pages) *
                                       static_cast<std::uint64_t>(page)
                                 : 0;
#endif
}
std::uint64_t process_ram_bytes() {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS pmc{};
    return GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))
               ? pmc.WorkingSetSize
               : 0;
#else
    std::ifstream in("/proc/self/statm");
    std::uint64_t pages{}, resident{};
    if (!(in >> pages >> resident))
        return 0;
    const long page = sysconf(_SC_PAGESIZE);
    return resident * static_cast<std::uint64_t>(page > 0 ? page : 4096);
#endif
}

namespace {
// NVML's handful of entry points used here, loaded at first use so nothing
// links against the driver. Every call returns 0 on success.
struct Nvml {
    using Device = void *;
    int (*init)(){};
    int (*device_by_index)(unsigned, Device *){};
    int (*clock)(Device, int, unsigned *){};
    int (*max_clock)(Device, int, unsigned *){};
    int (*temperature)(Device, int, unsigned *){};
    int (*power_mw)(Device, unsigned *){};
    int (*reasons)(Device, unsigned long long *){};
    Device device{};
    bool ready = false;
};

void *nvml_symbol(void *library, const char *name) {
#if defined(_WIN32)
    return reinterpret_cast<void *>(
        GetProcAddress(static_cast<HMODULE>(library), name));
#else
    return dlsym(library, name);
#endif
}

const Nvml &nvml() {
    static const Nvml loaded = [] {
        Nvml n;
#if defined(_WIN32)
        void *library = reinterpret_cast<void *>(LoadLibraryA("nvml.dll"));
#else
        void *library = dlopen("libnvidia-ml.so.1", RTLD_NOW | RTLD_LOCAL);
#endif
        if (library == nullptr)
            return n;
        const auto bind = [&](auto &fn, const char *name) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(
                nvml_symbol(library, name));
            return fn != nullptr;
        };
        if (!bind(n.init, "nvmlInit_v2") ||
            !bind(n.device_by_index, "nvmlDeviceGetHandleByIndex_v2") ||
            !bind(n.clock, "nvmlDeviceGetClockInfo") ||
            !bind(n.max_clock, "nvmlDeviceGetMaxClockInfo") ||
            !bind(n.temperature, "nvmlDeviceGetTemperature") ||
            !bind(n.power_mw, "nvmlDeviceGetPowerUsage") ||
            !bind(n.reasons, "nvmlDeviceGetCurrentClocksThrottleReasons"))
            return n;
        n.ready = n.init() == 0 && n.device_by_index(0, &n.device) == 0;
        return n;
    }();
    return loaded;
}
} // namespace

GpuHealth gpu_health() {
    GpuHealth out;
    const auto &n = nvml();
    if (!n.ready)
        return out;
    constexpr int kGraphicsClock = 0, kGpuTemperature = 0;
    unsigned power_mw = 0;
    unsigned long long reasons = 0;
    out.valid = n.clock(n.device, kGraphicsClock, &out.clock_mhz) == 0;
    n.max_clock(n.device, kGraphicsClock, &out.max_clock_mhz);
    n.temperature(n.device, kGpuTemperature, &out.temperature_c);
    if (n.power_mw(n.device, &power_mw) == 0)
        out.power_w = power_mw / 1000.0;
    if (n.reasons(n.device, &reasons) == 0)
        out.reasons = reasons;
    return out;
}

std::string describe_clock_reasons(std::uint64_t reasons) {
    static constexpr std::pair<std::uint64_t, const char *> kNames[] = {
        {0x1, "idle"},        {0x2, "app clocks"},   {0x4, "power cap"},
        {0x8, "hw slowdown"}, {0x10, "sync boost"},  {0x20, "sw thermal"},
        {0x40, "hw thermal"}, {0x80, "power brake"}, {0x100, "display clock"}};
    std::string out;
    for (const auto &[bit, name] : kNames)
        if ((reasons & bit) != 0)
            out += (out.empty() ? "" : ", ") + std::string(name);
    return out.empty() ? "none" : out;
}

std::string power_source() {
#if defined(_WIN32)
    SYSTEM_POWER_STATUS status{};
    if (!GetSystemPowerStatus(&status) || status.ACLineStatus == 255)
        return "unknown";
    if (status.ACLineStatus == 1)
        return "AC";
    return status.BatteryLifePercent <= 100
               ? "battery " + std::to_string(status.BatteryLifePercent) + "%"
               : "battery";
#else
    std::ifstream ac("/sys/class/power_supply/AC/online");
    int online = -1;
    if (!(ac >> online))
        return "unknown";
    return online == 1 ? "AC" : "battery";
#endif
}
} // namespace dcc::viewport_stats
