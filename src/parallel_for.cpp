#include "parallel_for.hpp"

#include "dcc/voxel_sculpt.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

namespace dcc {
namespace {
unsigned hardware_threads() {
    return std::clamp(std::thread::hardware_concurrency(), 1U, 16U);
}

class Pool {
  public:
    static Pool &instance() {
        static Pool pool;
        return pool;
    }
    [[nodiscard]] unsigned threads() const noexcept { return threads_.load(); }
    void set_threads(unsigned n) noexcept {
        threads_ = std::clamp(n, 1U, hardware_threads());
    }

    void run(std::size_t count, std::size_t grain,
             const std::function<void(std::size_t, std::size_t)> &body) {
        const unsigned wanted = threads_.load();
        const std::size_t by_grain =
            (count + std::max<std::size_t>(grain, 1) - 1) /
            std::max<std::size_t>(grain, 1);
        const std::size_t blocks = std::min<std::size_t>(
            by_grain, static_cast<std::size_t>(wanted) * 4);
        // One caller at a time; a second one -- or a nested call -- just runs
        // inline.
        std::unique_lock<std::mutex> own(caller_, std::try_to_lock);
        if (wanted <= 1 || blocks <= 1 || !own.owns_lock()) {
            body(0, count);
            return;
        }
        ensure_workers(wanted - 1);
        {
            // No run starts while a worker is still inside the last one. One
            // that took its last block and has not yet seen the list empty
            // would otherwise take a block of this run between the resets
            // below and have its completion wiped by them -- the count then
            // never reaches the total, and the caller waits forever with every
            // worker asleep.
            std::unique_lock<std::mutex> lock(mutex_);
            finished_.wait(lock, [&] { return active_ == 0; });
            body_ = &body;
            count_ = count;
            block_ = (count + blocks - 1) / blocks;
            blocks_ = blocks;
            next_.store(0);
            done_.store(0);
            error_ = nullptr;
            ++generation_;
        }
        wake_.notify_all();
        work();
        std::unique_lock<std::mutex> lock(mutex_);
        finished_.wait(
            lock, [&] { return done_.load() == blocks_ && active_ == 0; });
        body_ = nullptr;
        if (error_)
            std::rethrow_exception(error_);
    }

    ~Pool() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        for (auto &worker : workers_)
            worker.join();
    }

  private:
    Pool() : threads_(hardware_threads()) {}
    void ensure_workers(unsigned n) {
        while (workers_.size() < n)
            workers_.emplace_back([this] { loop(); });
    }
    void loop() {
        std::uint64_t seen = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait(lock, [&] { return stop_ || generation_ != seen; });
                if (stop_)
                    return;
                seen = generation_;
                ++active_;
            }
            work();
            std::lock_guard<std::mutex> lock(mutex_);
            if (--active_ == 0)
                finished_.notify_all();
        }
    }
    // Takes blocks until none are left; whoever finishes the last one wakes
    // the caller.
    void work() {
        for (;;) {
            const std::size_t b = next_.fetch_add(1);
            if (b >= blocks_)
                return;
            const std::size_t begin = b * block_,
                              end = std::min(count_, begin + block_);
            try {
                if (begin < end)
                    (*body_)(begin, end);
            } catch (...) {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!error_)
                    error_ = std::current_exception();
            }
            if (done_.fetch_add(1) + 1 == blocks_) {
                std::lock_guard<std::mutex> lock(mutex_);
                finished_.notify_all();
            }
        }
    }

    std::atomic<unsigned> threads_;
    std::mutex caller_, mutex_;
    std::condition_variable wake_, finished_;
    std::vector<std::thread> workers_;
    const std::function<void(std::size_t, std::size_t)> *body_{};
    std::size_t count_{}, block_{}, blocks_{};
    std::atomic<std::size_t> next_{}, done_{};
    std::uint64_t generation_{};
    // Workers inside work(), under mutex_.
    std::size_t active_{};
    bool stop_{};
    std::exception_ptr error_;
};
} // namespace

void set_sculpt_threads(unsigned threads) {
    Pool::instance().set_threads(threads);
}
unsigned sculpt_threads() { return Pool::instance().threads(); }

namespace detail {
void parallel_for(std::size_t count, std::size_t grain,
                  const std::function<void(std::size_t, std::size_t)> &body) {
    if (count == 0)
        return;
    Pool::instance().run(count, grain, body);
}
} // namespace detail
} // namespace dcc
