#pragma once
#include <cstddef>
#include <cstring>
#include <vector>

namespace formwright_gpu {
// Exact comparison, with bounded shadow storage for ordinary tables. Large
// shading/texture tables simply upload again; acceleration geometry opts in
// to an unbounded snapshot because skipping its rebuild requires certainty.
class UploadSnapshot {
  public:
    [[nodiscard]] bool matches(const void *data, std::size_t size) const {
        return valid_ && bytes_.size() == size &&
               (size == 0 || std::memcmp(bytes_.data(), data, size) == 0);
    }
    void remember(const void *data, std::size_t size,
                  std::size_t budget = 1U << 20U) {
        valid_ = size <= budget;
        if (!valid_) {
            bytes_.clear();
            return;
        }
        bytes_.resize(size);
        if (size != 0)
            std::memcpy(bytes_.data(), data, size);
    }
    void forget() {
        valid_ = false;
        bytes_.clear();
    }

  private:
    bool valid_{};
    std::vector<std::byte> bytes_;
};
} // namespace formwright_gpu
