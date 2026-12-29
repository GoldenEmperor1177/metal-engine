#pragma once

// MiniEngine declares one asynchronous file read with Microsoft's task library and never calls it.

#include <future>
#include <utility>

namespace concurrency {

template <typename T> using task = std::shared_future<T>;

template <typename Function> auto create_task(Function function) -> task<decltype(function())> {
    return std::async(std::launch::async, std::move(function)).share();
}

} // namespace concurrency
