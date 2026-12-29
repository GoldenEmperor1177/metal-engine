add_executable(logicops main.cpp)
target_link_libraries(logicops PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(logicops PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
