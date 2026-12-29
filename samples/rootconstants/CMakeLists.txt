add_executable(rootconstants main.cpp)
target_link_libraries(rootconstants PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(rootconstants PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../constbuffer)
