add_executable(textureformats main.cpp)
target_link_libraries(textureformats PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(textureformats PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(textureformats)
