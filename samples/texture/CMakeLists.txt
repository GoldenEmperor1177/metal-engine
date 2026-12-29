add_executable(texture main.cpp)
target_link_libraries(texture PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(texture PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(texture)
