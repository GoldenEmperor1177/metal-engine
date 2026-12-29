add_executable(depth main.cpp)
target_link_libraries(depth PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(depth PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/samples/triangle)
