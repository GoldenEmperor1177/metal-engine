add_executable(msaaread main.cpp)
target_link_libraries(msaaread PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(msaaread PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(msaaread)
