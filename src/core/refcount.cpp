#include "core/refcount.h"

namespace me {

uint32_t RefCount::add() noexcept {
    return count_.fetch_add(1, std::memory_order_relaxed) + 1;
}

uint32_t RefCount::release() noexcept {
    return count_.fetch_sub(1, std::memory_order_acq_rel) - 1;
}

uint32_t RefCount::value() const noexcept {
    return count_.load(std::memory_order_relaxed);
}

} // namespace me
