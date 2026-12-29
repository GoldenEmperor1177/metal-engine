add_executable(timestamps main.cpp)
target_link_libraries(timestamps PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(timestamps PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(timestamps)
