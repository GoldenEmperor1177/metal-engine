add_executable(bundles main.cpp)
target_link_libraries(bundles PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(bundles PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../triangle)
