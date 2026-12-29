add_executable(dualsource main.cpp)
target_link_libraries(dualsource PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(dualsource PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
