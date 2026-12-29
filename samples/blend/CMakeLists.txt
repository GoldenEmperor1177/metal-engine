add_executable(blend main.cpp)
target_link_libraries(blend PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(blend PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/samples/triangle)
