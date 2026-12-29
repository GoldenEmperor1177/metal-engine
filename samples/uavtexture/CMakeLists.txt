add_executable(uavtexture main.cpp)
target_link_libraries(uavtexture PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(uavtexture PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(uavtexture)
