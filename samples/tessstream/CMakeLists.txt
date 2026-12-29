add_executable(tessstream main.cpp)
target_link_libraries(tessstream PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(tessstream PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
