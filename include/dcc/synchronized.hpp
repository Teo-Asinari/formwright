#pragma once

#include <functional>
#include <mutex>
#include <type_traits>
#include <utility>

namespace dcc {

// Serializes access to an otherwise thread-confined value. Callbacks execute
// while the lock is held and must not leak references or pointers to the
// value.
template <class T> class Synchronized {
  public:
    Synchronized() = default;
    explicit Synchronized(T value) : value_(std::move(value)) {}
    Synchronized(const Synchronized &) = delete;
    Synchronized &operator=(const Synchronized &) = delete;

    template <class Function> decltype(auto) with_lock(Function &&function) {
        using CallbackResult = std::invoke_result_t<Function, T &>;
        static_assert(
            !std::is_reference_v<CallbackResult>,
            "Synchronized callbacks must return values, not references");
        std::scoped_lock lock{mutex_};
        return std::invoke(std::forward<Function>(function), value_);
    }

    template <class Function>
    decltype(auto) with_lock(Function &&function) const {
        using CallbackResult = std::invoke_result_t<Function, const T &>;
        static_assert(
            !std::is_reference_v<CallbackResult>,
            "Synchronized callbacks must return values, not references");
        std::scoped_lock lock{mutex_};
        return std::invoke(std::forward<Function>(function),
                           std::as_const(value_));
    }

  private:
    mutable std::mutex mutex_;
    T value_{};
};

} // namespace dcc
