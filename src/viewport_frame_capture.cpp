#include "viewport_frame_capture.hpp"

#include "dcc/project.hpp"
#include "viewport_common.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>

namespace formwright_viewport {
namespace {

std::uint64_t now_ms() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

// Frames waiting to be encoded before capture() blocks: about a second of
// 1080p, so a burst of slow encodes stalls the session instead of the
// memory growing without bound.
constexpr std::size_t kMaxQueued = 48;

} // namespace

FrameCapture::FrameCapture(std::filesystem::path folder)
    : dir(std::move(folder)), start_ms(now_ms()) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    index.open(dir / "frames.txt");
    const unsigned threads =
        std::clamp(std::thread::hardware_concurrency() / 4, 1U, 4U);
    for (unsigned i = 0; i < threads; ++i)
        workers.emplace_back([this] { work(); });
}

FrameCapture::~FrameCapture() {
    {
        std::lock_guard guard(lock);
        stopping = true;
    }
    ready.notify_all();
    for (auto &t : workers)
        t.join();
}

void FrameCapture::capture(int fb_w, int fb_h) {
    if (fb_w <= 0 || fb_h <= 0)
        return;
    Job job{count,
            static_cast<std::uint32_t>(fb_w),
            static_cast<std::uint32_t>(fb_h),
            {}};
    job.rgba.resize(static_cast<std::size_t>(fb_w) *
                    static_cast<std::size_t>(fb_h) * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, fb_w, fb_h, GL_RGBA, GL_UNSIGNED_BYTE, job.rgba.data());
    index << count << ' ' << now_ms() - start_ms << '\n';
    ++count;
    std::unique_lock guard(lock);
    room.wait(guard, [this] { return queue.size() < kMaxQueued; });
    queue.push_back(std::move(job));
    guard.unlock();
    ready.notify_one();
}

void FrameCapture::work() {
    for (;;) {
        Job job;
        {
            std::unique_lock guard(lock);
            ready.wait(guard, [this] { return stopping || !queue.empty(); });
            if (queue.empty())
                return; // stopping, and everything written
            job = std::move(queue.front());
            queue.pop_front();
        }
        room.notify_one();
        const std::size_t row = static_cast<std::size_t>(job.w) * 4;
        std::vector<std::uint8_t> flipped(job.rgba.size());
        for (std::size_t y = 0; y < job.h; ++y)
            std::copy_n(&job.rgba[(job.h - 1 - y) * row], row,
                        &flipped[y * row]);
        for (std::size_t i = 3; i < flipped.size(); i += 4)
            flipped[i] = 255;
        const auto png = dcc::encode_png_rgba8(job.w, job.h, flipped);
        char name[32];
        std::snprintf(name, sizeof name, "frame_%06d.png", job.index);
        std::ofstream(dir / name, std::ios::binary)
            .write(reinterpret_cast<const char *>(png.data()),
                   static_cast<std::streamsize>(png.size()));
    }
}

} // namespace formwright_viewport
