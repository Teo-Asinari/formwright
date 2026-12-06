// OpenImageDenoise, loaded at run time.
//
// Formwright does not link OIDN: the library is several hundred megabytes of
// weights and device plugins that most builds will not carry. It is opened
// the first time a film asks for it, from FORMWRIGHT_OIDN_LIBRARY in the
// environment, then the path this build was configured with, then the
// platform's default name (beside the executable on Windows). If none opens,
// the denoiser reports itself unavailable and callers fall back.
//
// Only the handful of C API entry points used are declared here; their
// types and enum values are OIDN 2's stable C ABI (oidn.h).

#include "path_trace_internal.hpp"

#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <string>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#ifndef FORMWRIGHT_OIDN_LIBRARY
#define FORMWRIGHT_OIDN_LIBRARY ""
#endif

namespace dcc {
namespace {

using OidnDevice = void *;
using OidnFilter = void *;
constexpr int kDeviceTypeCpu = 1; // OIDN_DEVICE_TYPE_CPU
constexpr int kFormatFloat3 = 3;  // OIDN_FORMAT_FLOAT3
constexpr int kErrorNone = 0;     // OIDN_ERROR_NONE

struct OidnApi {
    OidnDevice (*new_device)(int){};
    void (*commit_device)(OidnDevice){};
    void (*release_device)(OidnDevice){};
    int (*device_error)(OidnDevice, const char **){};
    OidnFilter (*new_filter)(OidnDevice, const char *){};
    void (*release_filter)(OidnFilter){};
    void (*set_image)(OidnFilter, const char *, void *, int, std::size_t,
                      std::size_t, std::size_t, std::size_t, std::size_t){};
    void (*set_bool)(OidnFilter, const char *, bool){};
    void (*commit_filter)(OidnFilter){};
    void (*execute_filter)(OidnFilter){};
    bool loaded{};
};

void *open_library(const std::string &path) {
    if (path.empty())
        return nullptr;
#if defined(_WIN32)
    return reinterpret_cast<void *>(LoadLibraryA(path.c_str()));
#else
    return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}

void *symbol(void *library, const char *name) {
#if defined(_WIN32)
    return reinterpret_cast<void *>(
        GetProcAddress(static_cast<HMODULE>(library), name));
#else
    return dlsym(library, name);
#endif
}

// MSVC rejects std::getenv as unsafe, so Windows reads through _dupenv_s.
std::string environment_value(const char *name) {
#if defined(_WIN32)
    char *value = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&value, &size, name) != 0 || value == nullptr)
        return {};
    std::string out(value);
    std::free(value);
    return out;
#else
    const char *value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string();
#endif
}

void *find_library() {
    const auto override_path = environment_value("FORMWRIGHT_OIDN_LIBRARY");
    // "none" turns the denoiser off. Sanitizer runs need it: OIDN's TBB loads
    // libtbbbind with RTLD_DEEPBIND, which the ASan runtime refuses.
    if (override_path == "none")
        return nullptr;
    if (void *library = open_library(override_path))
        return library;
    if (void *library = open_library(FORMWRIGHT_OIDN_LIBRARY))
        return library;
#if defined(_WIN32)
    return open_library("OpenImageDenoise.dll");
#else
    return open_library("libOpenImageDenoise.so.2");
#endif
}

template <typename Fn> bool bind(void *library, Fn &fn, const char *name) {
    fn = reinterpret_cast<Fn>(symbol(library, name));
    return fn != nullptr;
}

OidnApi load_api() {
    OidnApi api;
    void *library = find_library();
    if (library == nullptr)
        return api;
    api.loaded = bind(library, api.new_device, "oidnNewDevice") &&
                 bind(library, api.commit_device, "oidnCommitDevice") &&
                 bind(library, api.release_device, "oidnReleaseDevice") &&
                 bind(library, api.device_error, "oidnGetDeviceError") &&
                 bind(library, api.new_filter, "oidnNewFilter") &&
                 bind(library, api.release_filter, "oidnReleaseFilter") &&
                 bind(library, api.set_image, "oidnSetSharedFilterImage") &&
                 bind(library, api.set_bool, "oidnSetFilterBool") &&
                 bind(library, api.commit_filter, "oidnCommitFilter") &&
                 bind(library, api.execute_filter, "oidnExecuteFilter");
    return api;
}

// One CPU device and one "RT" filter for the process, used under a lock:
// creating either costs far more than a denoise of a viewport-sized image.
class Oidn {
  public:
    static Oidn &instance() {
        static Oidn oidn;
        return oidn;
    }

    [[nodiscard]] bool available() {
        const std::lock_guard lock(mutex_);
        return ready_locked();
    }

    // Denoises `color` in place of `output`. Every buffer is tightly packed
    // RGB float, width * height pixels. False on any OIDN error.
    bool run(float *color, float *albedo, float *normal, float *output,
             std::uint32_t width, std::uint32_t height) {
        const std::lock_guard lock(mutex_);
        if (!ready_locked())
            return false;
        const auto set = [&](const char *name, float *data) {
            api_.set_image(filter_, name, data, kFormatFloat3, width, height,
                           0, 0, 0);
        };
        set("color", color);
        set("albedo", albedo);
        set("normal", normal);
        set("output", output);
        api_.set_bool(filter_, "hdr", true);
        api_.commit_filter(filter_);
        api_.execute_filter(filter_);
        const char *message = nullptr;
        return api_.device_error(device_, &message) == kErrorNone;
    }

  private:
    Oidn() = default;

    bool ready_locked() {
        if (tried_)
            return filter_ != nullptr;
        tried_ = true;
        api_ = load_api();
        if (!api_.loaded)
            return false;
        device_ = api_.new_device(kDeviceTypeCpu);
        if (device_ == nullptr)
            return false;
        api_.commit_device(device_);
        const char *message = nullptr;
        if (api_.device_error(device_, &message) != kErrorNone)
            return false;
        filter_ = api_.new_filter(device_, "RT");
        return filter_ != nullptr;
    }

    std::mutex mutex_;
    OidnApi api_;
    OidnDevice device_{};
    OidnFilter filter_{};
    bool tried_{};
};

} // namespace

bool trace_oidn_available() { return Oidn::instance().available(); }

std::optional<std::vector<float>>
denoise_trace_film_oidn(const TraceFilm &film) {
    const auto pixels = static_cast<std::size_t>(film.width) * film.height;
    if (film.samples == 0 ||
        film.features.size() != pixels * kTraceFeatureCount ||
        !trace_oidn_available())
        return std::nullopt;
    std::vector<float> color(pixels * 3), albedo(pixels * 3),
        normal(pixels * 3), output(pixels * 3);
    for (std::size_t i = 0; i < pixels; ++i) {
        const float inv =
            1.F /
            static_cast<float>(std::max(trace_pixel_samples(film, i), 1U));
        const float *f = &film.features[i * kTraceFeatureCount];
        for (std::size_t k = 0; k < 3; ++k) {
            color[i * 3 + k] = film.rgba[i * 4 + k] * inv;
            albedo[i * 3 + k] = std::clamp(f[k] * inv, 0.F, 1.F);
            normal[i * 3 + k] = std::clamp(f[3 + k] * inv, -1.F, 1.F);
        }
    }
    if (!Oidn::instance().run(color.data(), albedo.data(), normal.data(),
                              output.data(), film.width, film.height))
        return std::nullopt;
    std::vector<float> out(pixels * 4);
    for (std::size_t i = 0; i < pixels; ++i) {
        const float inv =
            1.F /
            static_cast<float>(std::max(trace_pixel_samples(film, i), 1U));
        // A camera miss has no surface or hit distance. Its resolved sky
        // is already filtered at camera resolution; OIDN can mistake sparse
        // stars for fireflies. Keep those pixels as the edge-aware filter
        // does.
        const float *features = &film.features[i * kTraceFeatureCount];
        const bool sky = features[3] == 0.F && features[4] == 0.F &&
                         features[5] == 0.F && features[6] == 0.F;
        for (std::size_t k = 0; k < 3; ++k)
            out[i * 4 + k] =
                sky ? color[i * 3 + k] : std::max(output[i * 3 + k], 0.F);
        out[i * 4 + 3] = film.rgba[i * 4 + 3] * inv;
    }
    return out;
}

} // namespace dcc
