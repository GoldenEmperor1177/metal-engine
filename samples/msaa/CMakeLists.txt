add_executable(msaa main.cpp)
target_link_libraries(msaa PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(msaa PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/samples/triangle)
