#pragma once

#include <unistd.h>

inline char* _getcwd(char* buffer, int size) {
    return getcwd(buffer, static_cast<size_t>(size));
}
