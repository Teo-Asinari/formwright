#pragma once
// Frame capture for demo videos: while it runs, every drawn frame is read
// back and written to a folder as frame_NNNNNN.png, with frames.txt giving
// each frame's time in milliseconds since the capture began, so a video can
// be cut at the pace the session actually ran. The agent's `record` method
// starts and stops it (src/viewport_agent.cpp). The read-back happens on the
// GL thread; the PNG encoding and writing on worker threads, so the session
// keeps most of its frame rate.
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

namespace formwright_viewport {

class FrameCapture {
  public:
    explicit FrameCapture(std::filesystem::path folder);
    // Waits for every queued frame to be written.
    ~FrameCapture();
    FrameCapture(const FrameCapture &) = delete;
    FrameCapture &operator=(const FrameCapture &) = delete;

    // Reads the current framebuffer (fb_w x fb_h) and queues it.
    void capture(int fb_w, int fb_h);
    [[nodiscard]] int frames() const { return count; }
    [[nodiscard]] const std::filesystem::path &folder() const { return dir; }

  private:
    struct Job {
        int index;
        std::uint32_t w, h;
        std::vector<std::uint8_t> rgba; // bottom-up, as GL reads it
    };
    void work();

    std::filesystem::path dir;
    std::ofstream index;
    std::uint64_t start_ms;
    int count = 0;
    std::mutex lock;
    std::condition_variable ready, room;
    std::deque<Job> queue;
    bool stopping = false;
    std::vector<std::thread> workers;
};

} // namespace formwright_viewport
