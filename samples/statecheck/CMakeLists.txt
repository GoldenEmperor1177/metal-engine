add_executable(statecheck main.cpp)
target_link_libraries(statecheck PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(statecheck PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(statecheck)
