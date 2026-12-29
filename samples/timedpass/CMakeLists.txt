add_executable(timedpass main.cpp)
target_link_libraries(timedpass PRIVATE me_d3d12 me_metal me_warnings)
# The shaders are the triangle sample's.
target_include_directories(timedpass PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../triangle)
