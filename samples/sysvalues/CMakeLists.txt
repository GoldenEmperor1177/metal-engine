add_executable(sysvalues main.cpp)
target_link_libraries(sysvalues PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(sysvalues PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(sysvalues)
