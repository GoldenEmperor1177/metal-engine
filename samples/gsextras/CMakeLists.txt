add_executable(gsextras main.cpp)
target_link_libraries(gsextras PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(gsextras PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
