add_executable(uavcounter main.cpp)
target_link_libraries(uavcounter PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(uavcounter PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(uavcounter)
