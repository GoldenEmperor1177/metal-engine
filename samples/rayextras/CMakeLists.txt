add_executable(rayextras main.cpp)
target_link_libraries(rayextras PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(rayextras PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
