# The transplanted modules. No network access: every file is in the repository and checked by
# tools/verify-vendor.sh. Warnings here are fixed in the sources by patches in third_party/patches.

set(vendor_warnings -Wall -Wextra -Wpedantic -Werror)

# DirectX-Headers
add_library(me_directx_headers STATIC directx-headers/src/d3dx12_property_format_table.cpp)
target_include_directories(me_directx_headers SYSTEM PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/directx-headers/include>
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/directx-headers/include/wsl/stubs>)
target_include_directories(me_directx_headers PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/directx-headers/include/directx)
add_library(Microsoft::DirectX-Headers ALIAS me_directx_headers)

add_library(me_directx_guids STATIC directx-headers/src/dxguids.cpp)
target_link_libraries(me_directx_guids PRIVATE me_directx_headers)
add_library(Microsoft::DirectX-Guids ALIAS me_directx_guids)

# SPIRV-Cross: SPIR-V to Metal Shading Language through the C API.
add_library(me_spirv_cross STATIC
  spirv-cross/spirv_cfg.cpp
  spirv-cross/spirv_cross.cpp
  spirv-cross/spirv_cross_c.cpp
  spirv-cross/spirv_cross_parsed_ir.cpp
  spirv-cross/spirv_glsl.cpp
  spirv-cross/spirv_msl.cpp
  spirv-cross/spirv_parser.cpp)
target_include_directories(me_spirv_cross SYSTEM PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/spirv-cross>)
target_compile_definitions(me_spirv_cross PRIVATE SPIRV_CROSS_C_API_GLSL=1 SPIRV_CROSS_C_API_MSL=1)
set_target_properties(me_spirv_cross PROPERTIES CXX_STANDARD 17)
target_compile_options(me_spirv_cross PRIVATE ${vendor_warnings} -fvisibility=hidden)
# Its C API hands out its own types through opaque handles, which the undefined behavior sanitizer's
# check of casts between polymorphic types (vptr) takes for an error. The check stays on for our code.
if(CMAKE_CXX_FLAGS MATCHES "fsanitize=[a-z,]*undefined")
  target_compile_options(me_spirv_cross PRIVATE -fno-sanitize=vptr)
endif()

# dxil-spirv: DXIL to SPIR-V.
file(GLOB_RECURSE dxil_spirv_sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/dxil-spirv/*.cpp)
add_library(me_dxil_spirv STATIC ${dxil_spirv_sources})
target_include_directories(me_dxil_spirv SYSTEM PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/dxil-spirv>)
target_include_directories(me_dxil_spirv PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/dxil-spirv/bc
  ${CMAKE_CURRENT_SOURCE_DIR}/dxil-spirv/debug
  ${CMAKE_CURRENT_SOURCE_DIR}/dxil-spirv/util
  ${CMAKE_CURRENT_SOURCE_DIR}/dxil-spirv/third_party/bc-decoder
  ${CMAKE_CURRENT_SOURCE_DIR}/dxil-spirv/third_party/glslang-spirv
  ${CMAKE_CURRENT_SOURCE_DIR}/spirv-headers/include/spirv/unified1)
set_target_properties(me_dxil_spirv PROPERTIES CXX_STANDARD 17)
target_compile_definitions(me_dxil_spirv PRIVATE HAVE_LLVMBC AMD_EXTENSIONS)
target_compile_options(me_dxil_spirv PRIVATE ${vendor_warnings}
  -fno-exceptions -fno-rtti -fvisibility=hidden)

# dxbc-spirv: Shader Model 5.1 and older (DXBC) to SPIR-V. The Direct3D 9 part is left out.
file(GLOB_RECURSE dxbc_spirv_sources CONFIGURE_DEPENDS
  ${CMAKE_CURRENT_SOURCE_DIR}/dxbc-spirv/dxbc/*.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/dxbc-spirv/ir/*.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/dxbc-spirv/spirv/*.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/dxbc-spirv/util/*.cpp)
add_library(me_dxbc_spirv STATIC ${dxbc_spirv_sources})
target_include_directories(me_dxbc_spirv SYSTEM PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/dxbc-spirv>)
target_include_directories(me_dxbc_spirv PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/spirv-headers/include/spirv/unified1)
set_target_properties(me_dxbc_spirv PROPERTIES CXX_STANDARD 20)
target_compile_definitions(me_dxbc_spirv PRIVATE DXBC_SPV_ENABLE_SM5 DXBC_SPV_ENABLE_SPIRV)
target_compile_options(me_dxbc_spirv PRIVATE ${vendor_warnings} -fno-exceptions -fvisibility=hidden)
# Clang warns about a reserved bit field and lambda captures that nothing reads. The upstream build
# does not use -Werror and is checked with GCC and MSVC as well.
target_compile_options(me_dxbc_spirv PRIVATE
  $<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wno-unused-private-field -Wno-unused-lambda-capture>)

# Shaders are untrusted input. In every build, an index past the end of a standard container stops
# the process instead of reading whatever lies there. The first name is for libstdc++, the second
# for libc++.
foreach(converter me_spirv_cross me_dxil_spirv me_dxbc_spirv)
  target_compile_definitions(${converter} PRIVATE
    _GLIBCXX_ASSERTIONS _LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST)
endforeach()
