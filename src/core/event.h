#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

namespace me {

// A count that waiters take from one at a time: the semaphore behind a swap chain's frame latency
// wait handle. Several Event handles can share one.
struct Counter {
    std::mutex mutex;
    std::condition_variable cv;
    uint32_t count;
    uint32_t limit;
    Counter(uint32_t initial, uint32_t maximum) : count(initial), limit(maximum) {}
    // Adds n (or takes away, for a negative n) and keeps the count between 0 and the limit.
    void add(int64_t n);
};

// The CPU-side wait object that stands in for a Windows event handle.
class Event {
public:
    Event(bool manual_reset, bool initially_set)
        : state_(std::make_shared<State>(manual_reset, initially_set)) {}
    // A handle on a counting semaphore: a wait takes one from the count, set puts one back.
    explicit Event(std::shared_ptr<Counter> counter)
        : state_(std::make_shared<State>(false, false)), counter_(std::move(counter)) {}

    void set();
    void reset();
    // Waits up to timeout_ms (UINT32_MAX waits forever). Returns true if the event was set.
    bool wait(uint32_t timeout_ms);
    // Does what set does, for work that may finish after the handle has been closed.
    std::function<void()> setter() const;
    // A handle that stands for an object, as a shared handle does: the handle keeps it alive until
    // it is closed.
    void set_payload(std::shared_ptr<void> payload) {
        payload_ = std::move(payload);
    }
    void* payload() const {
        return payload_.get();
    }

private:
    struct State {
        std::mutex mutex;
        std::condition_variable cv;
        const bool manual;
        bool set;
        State(bool manual_reset, bool initially_set) : manual(manual_reset), set(initially_set) {}
        void signal();
    };

    std::shared_ptr<State> state_;
    std::shared_ptr<Counter> counter_;
    std::shared_ptr<void> payload_;
};

} // namespace me
