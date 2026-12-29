add_executable(groupshared main.cpp)
target_link_libraries(groupshared PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(groupshared PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(groupshared)
