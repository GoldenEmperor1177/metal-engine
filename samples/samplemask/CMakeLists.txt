add_executable(samplemask main.cpp)
target_link_libraries(samplemask PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(samplemask PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
