cmake_minimum_required(VERSION 3.25)
project(metal_engine LANGUAGES CXX VERSION 0.0.1)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Off when another project includes this one: their compiler may warn where ours does not.
option(ME_WARNINGS_AS_ERRORS "Treat warnings as errors" ${PROJECT_IS_TOP_LEVEL})

add_library(me_warnings INTERFACE)
target_compile_options(me_warnings INTERFACE -Wall -Wextra -Wpedantic)
if(ME_WARNINGS_AS_ERRORS)
  target_compile_options(me_warnings INTERFACE -Werror)
endif()

add_subdirectory(third_party)

add_subdirectory(src/core)
add_subdirectory(src/shader)
add_subdirectory(src/d3d12)
add_subdirectory(src/dxgi)
if(APPLE)
  enable_language(OBJCXX)
  add_subdirectory(src/metal)
  # What a program links: the D3D12 and DXGI entry points and the Metal backend under them.
  add_library(metal_engine INTERFACE)
  target_link_libraries(metal_engine INTERFACE me_d3d12 me_metal)
  add_library(MetalEngine::MetalEngine ALIAS metal_engine)
endif()

if(APPLE AND ME_MINIENGINE_DIR)
  add_subdirectory(ports/miniengine)
endif()

if(APPLE AND ME_DXSAMPLES_DIR)
  add_subdirectory(ports/dxsamples)
endif()

# `cmake --install` puts the libraries, the headers a program includes and a package file that
# find_package(MetalEngine) reads under the prefix.
if(APPLE AND PROJECT_IS_TOP_LEVEL)
  include(cmake/install.cmake)
endif()

# A project that includes this one gets the libraries only.
if(PROJECT_IS_TOP_LEVEL)
  add_subdirectory(samples)
  enable_testing()
  add_subdirectory(tests)
endif()
