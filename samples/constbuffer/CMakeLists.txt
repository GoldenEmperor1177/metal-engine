add_executable(constbuffer main.cpp)
target_link_libraries(constbuffer PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(constbuffer PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(constbuffer)
