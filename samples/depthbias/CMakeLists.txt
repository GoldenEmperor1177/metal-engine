add_executable(depthbias main.cpp)
target_link_libraries(depthbias PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(depthbias PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(depthbias)
