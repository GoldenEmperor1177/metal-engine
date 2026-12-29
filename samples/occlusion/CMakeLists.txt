add_executable(occlusion main.cpp)
target_link_libraries(occlusion PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(occlusion PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(occlusion)
