add_executable(stencil main.cpp)
target_link_libraries(stencil PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(stencil PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/samples/triangle)
