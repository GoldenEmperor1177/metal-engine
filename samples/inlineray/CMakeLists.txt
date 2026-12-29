add_executable(inlineray main.cpp)
target_link_libraries(inlineray PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(inlineray PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
