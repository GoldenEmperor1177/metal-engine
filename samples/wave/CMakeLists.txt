add_executable(wave main.cpp)
target_link_libraries(wave PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(wave PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
