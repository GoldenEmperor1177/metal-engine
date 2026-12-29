add_executable(indirectroot main.cpp)
target_link_libraries(indirectroot PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(indirectroot PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(indirectroot)
