add_executable(vertexformats main.cpp)
target_link_libraries(vertexformats PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(vertexformats PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(vertexformats)
