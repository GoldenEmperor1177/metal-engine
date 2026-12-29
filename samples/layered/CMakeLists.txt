add_executable(layered main.cpp)
target_link_libraries(layered PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(layered PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
