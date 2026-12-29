add_executable(typedbuffer main.cpp)
target_link_libraries(typedbuffer PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(typedbuffer PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(typedbuffer)
