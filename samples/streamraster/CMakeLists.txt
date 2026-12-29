add_executable(streamraster main.cpp)
target_link_libraries(streamraster PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(streamraster PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
