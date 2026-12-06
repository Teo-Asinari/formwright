#include <nanobind/nanobind.h>
#include <nanobind/ndarray.h>

#include <atomic>
#include <cstddef>
#include <memory>
#include <numeric>
#include <utility>
#include <vector>

namespace nb = nanobind;

namespace andcc {

namespace {
std::atomic_size_t live_storage_count{0};

struct NumericStorage final {
    explicit NumericStorage(std::size_t size) : values(size) {
        ++live_storage_count;
    }
    ~NumericStorage() { --live_storage_count; }

    std::vector<float> values;
};
} // namespace

class OwnedNumericBuffer final {
  public:
    explicit OwnedNumericBuffer(std::size_t size)
        : storage_(std::make_shared<NumericStorage>(size)) {}

    [[nodiscard]] std::size_t size() const noexcept {
        return storage_->values.size();
    }

    [[nodiscard]] float sum() const noexcept {
        return std::accumulate(storage_->values.begin(),
                               storage_->values.end(), 0.0F);
    }

    [[nodiscard]] nb::ndarray<nb::numpy, float, nb::ndim<1>, nb::c_contig>
    view() {
        // The capsule owns a shared reference to the allocation. NumPy may
        // therefore outlive both this C++ wrapper and its Python peer safely.
        auto *keep_alive = new std::shared_ptr<NumericStorage>(storage_);
        nb::capsule owner(keep_alive, [](void *pointer) noexcept {
            delete static_cast<std::shared_ptr<NumericStorage> *>(pointer);
        });
        return {storage_->values.data(), {storage_->values.size()}, owner};
    }

  private:
    std::shared_ptr<NumericStorage> storage_;
};

[[nodiscard]] std::size_t live_allocations() noexcept {
    return live_storage_count.load();
}

} // namespace andcc

NB_MODULE(_andcc_buffers, module) {
    module.doc() = "Lifetime-safe zero-copy numeric buffer proof";
    module.def("live_allocations", &andcc::live_allocations,
               "Return live backing allocations (for lifetime verification)");
    nb::class_<andcc::OwnedNumericBuffer>(module, "OwnedNumericBuffer")
        .def(nb::init<std::size_t>(), nb::arg("size"))
        .def_prop_ro("size", &andcc::OwnedNumericBuffer::size)
        .def("sum", &andcc::OwnedNumericBuffer::sum)
        .def("view", &andcc::OwnedNumericBuffer::view,
             "Return a writable zero-copy NumPy view with independent "
             "lifetime");
}
