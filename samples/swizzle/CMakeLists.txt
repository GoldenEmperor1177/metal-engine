add_executable(swizzle main.cpp)
target_link_libraries(swizzle PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(swizzle PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(swizzle)
