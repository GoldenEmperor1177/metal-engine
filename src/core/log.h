#pragma once

#include <string>

namespace me {

using LogFn = void (*)(const char* message);

// Messages go to the callback if one is set and are dropped otherwise.
void set_log_callback(LogFn fn);
void log(const std::string& message);

} // namespace me
