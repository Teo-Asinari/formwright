#pragma once
// Deliberately isolated from the application: these experiments establish
// cache correctness and worker ownership before any viewport integration.
#include "dcc/sculpt_session.hpp"
#include "sculpt_distance_probe.hpp"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <future>
#include <mutex>
#include <thread>
#include <type_traits>

namespace sculpt_prototype {
class DistanceTiles {
  public:
    std::size_t hits{}, misses{};
    std::vector<float> evaluate(const std::vector<float> &field, int reach,
                                float limit) {
        if (reach_ == reach && limit_ == limit && dependencies_ == field) {
            ++hits;
            return unpack();
        }
        ++misses;
        auto distances =
            dcc::detail::sculpt_distance_probe(field, reach, limit);
        reach_ = reach;
        limit_ = limit;
        dependencies_ = field;
        span_ = static_cast<std::size_t>(2 * reach + 3);
        across_ = (span_ + 7) / 8;
        tiles_.resize(across_ * across_ * across_);
        visit([&](std::size_t linear, std::size_t tile, std::size_t offset) {
            tiles_[tile][offset] = distances[linear];
        });
        return distances;
    }

  private:
    // The current reconstruction can propagate through its whole cube. Every
    // tile conservatively depends on the entire input field, not just a local
    // halo. This is exact but may eliminate useful reuse during real strokes.
    std::vector<float> dependencies_;
    int reach_{};
    float limit_{};
    std::size_t span_{}, across_{};
    std::vector<std::array<float, 512>> tiles_;
    template <class F> void visit(F operation) const {
        for (std::size_t z = 0; z < span_; ++z)
            for (std::size_t y = 0; y < span_; ++y)
                for (std::size_t x = 0; x < span_; ++x)
                    operation(x + span_ * (y + span_ * z),
                              x / 8 + across_ * (y / 8 + across_ * (z / 8)),
                              x % 8 + 8 * (y % 8 + 8 * (z % 8)));
    }
    std::vector<float> unpack() const {
        std::vector<float> values(span_ * span_ * span_);
        visit([&](std::size_t linear, std::size_t tile, std::size_t offset) {
            values[linear] = tiles_[tile][offset];
        });
        return values;
    }
};
struct Frame {
    std::uint64_t revision{};
    std::map<dcc::VoxelCoord, std::shared_ptr<const dcc::SurfaceChunk>> chunks;
};
class Worker {
  public:
    explicit Worker(dcc::SparseVoxelVolume volume)
        : session_(std::move(volume)), thread_([this] { run(); }) {}
    Worker(const Worker &) = delete;
    Worker &operator=(const Worker &) = delete;
    ~Worker() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        ready_.notify_one();
        thread_.join();
    }
    template <class F> auto submit(F operation) {
        using Result = std::invoke_result_t<F, dcc::SculptSession &>;
        auto task =
            std::make_shared<std::packaged_task<Result(dcc::SculptSession &)>>(
                std::move(operation));
        auto result = task->get_future();
        {
            std::lock_guard lock(mutex_);
            if (stopping_)
                throw std::runtime_error("sculpt worker stopped");
            jobs_.push_back(
                [task](dcc::SculptSession &session) { (*task)(session); });
        }
        ready_.notify_one();
        return result;
    }
    // Called only by a queued command. A complete immutable frame prevents
    // skipped UI frames from losing intermediate chunk removals or updates.
    void publish(dcc::SculptSession &session) {
        const auto previous = frame();
        auto next = previous ? std::make_shared<Frame>(*previous)
                             : std::make_shared<Frame>();
        const auto changes = session.take_chunk_changes();
        if (changes.rebuilt)
            next->chunks.clear();
        for (const auto key : changes.keys) {
            if (const auto *chunk = session.chunk(key))
                next->chunks[key] =
                    std::make_shared<const dcc::SurfaceChunk>(*chunk);
            else
                next->chunks.erase(key);
        }
        next->revision = session.revision();
        {
            std::lock_guard lock(frame_mutex_);
            frame_ = std::move(next);
        }
    }
    [[nodiscard]] std::shared_ptr<const Frame> frame() const {
        std::lock_guard lock(frame_mutex_);
        return frame_;
    }

  private:
    dcc::SculptSession session_;
    std::shared_ptr<const Frame> frame_;
    mutable std::mutex frame_mutex_;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<std::function<void(dcc::SculptSession &)>> jobs_;
    bool stopping_{};
    std::thread thread_;
    void run() {
        for (;;) {
            std::function<void(dcc::SculptSession &)> operation;
            {
                std::unique_lock lock(mutex_);
                ready_.wait(lock, [&] { return stopping_ || !jobs_.empty(); });
                if (jobs_.empty())
                    return;
                operation = std::move(jobs_.front());
                jobs_.pop_front();
            }
            operation(session_);
        }
    }
};
} // namespace sculpt_prototype
