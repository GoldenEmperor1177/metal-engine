add_executable(bindless main.cpp)
target_link_libraries(bindless PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(bindless PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
