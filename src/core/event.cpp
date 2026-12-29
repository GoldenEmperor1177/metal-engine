#include "core/event.h"

#include <chrono>

namespace me {

void Counter::add(int64_t n) {
    {
        std::lock_guard lock(mutex);
        const int64_t next = static_cast<int64_t>(count) + n;
        count = static_cast<uint32_t>(next < 0 ? 0 : (next > limit ? limit : next));
    }
    cv.notify_all();
}

void Event::State::signal() {
    {
        std::lock_guard lock(mutex);
        set = true;
    }
    cv.notify_all();
}

void Event::set() {
    if (counter_ != nullptr) {
        counter_->add(1);
        return;
    }
    state_->signal();
}

std::function<void()> Event::setter() const {
    if (counter_ != nullptr) {
        return [counter = counter_] { counter->add(1); };
    }
    return [state = state_] { state->signal(); };
}

void Event::reset() {
    if (counter_ != nullptr) {
        return;
    }
    std::lock_guard lock(state_->mutex);
    state_->set = false;
}

bool Event::wait(uint32_t timeout_ms) {
    if (counter_ != nullptr) {
        std::unique_lock lock(counter_->mutex);
        const auto ready = [this] { return counter_->count > 0; };
        if (timeout_ms == UINT32_MAX) {
            counter_->cv.wait(lock, ready);
        } else if (!counter_->cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), ready)) {
            return false;
        }
        --counter_->count;
        return true;
    }
    std::unique_lock lock(state_->mutex);
    const auto ready = [this] { return state_->set; };
    if (timeout_ms == UINT32_MAX) {
        state_->cv.wait(lock, ready);
    } else if (!state_->cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), ready)) {
        return false;
    }
    if (!state_->manual) {
        state_->set = false;
    }
    return true;
}

} // namespace me
