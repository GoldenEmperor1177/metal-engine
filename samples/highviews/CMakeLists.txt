add_executable(highviews main.cpp)
target_link_libraries(highviews PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(highviews PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(highviews)
