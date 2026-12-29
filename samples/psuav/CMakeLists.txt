add_executable(psuav main.cpp)
target_link_libraries(psuav PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(psuav PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
