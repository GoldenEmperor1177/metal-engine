#pragma once

#include <atomic>
#include <cstdint>

namespace me {

// Reference count with the COM contract: starts at 1, Release returns the new count.
class RefCount {
public:
    uint32_t add() noexcept;
    uint32_t release() noexcept;
    uint32_t value() const noexcept;

private:
    std::atomic<uint32_t> count_{1};
};

} // namespace me
