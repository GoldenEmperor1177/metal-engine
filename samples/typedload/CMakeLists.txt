add_executable(typedload main.cpp)
target_link_libraries(typedload PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(typedload PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(typedload)
