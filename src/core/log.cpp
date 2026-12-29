#include "core/log.h"

#include <atomic>

namespace me {
namespace {

std::atomic<LogFn> g_log{nullptr};

} // namespace

void set_log_callback(LogFn fn) {
    g_log.store(fn);
}

void log(const std::string& message) {
    if (LogFn fn = g_log.load()) {
        fn(message.c_str());
    }
}

} // namespace me
