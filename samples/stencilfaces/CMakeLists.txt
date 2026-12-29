add_executable(stencilfaces main.cpp)
target_link_libraries(stencilfaces PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(stencilfaces PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
