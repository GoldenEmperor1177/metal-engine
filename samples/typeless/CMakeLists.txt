add_executable(typeless main.cpp)
target_link_libraries(typeless PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(typeless PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(typeless)
