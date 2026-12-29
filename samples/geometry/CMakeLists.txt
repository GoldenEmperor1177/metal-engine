add_executable(geometry main.cpp)
target_link_libraries(geometry PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(geometry PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(geometry)
