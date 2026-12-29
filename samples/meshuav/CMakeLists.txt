add_executable(meshuav main.cpp)
target_link_libraries(meshuav PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(meshuav PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
