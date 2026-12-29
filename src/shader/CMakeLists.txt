find_package(Threads REQUIRED)
add_library(me_shader STATIC translate.cpp geometry.cpp dxbc.cpp signature.cpp spirv.cpp raytracing.cpp tessellator.cpp logicop.cpp)
target_include_directories(me_shader PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>)
target_link_libraries(me_shader
  PUBLIC me_dxil_spirv me_dxbc_spirv me_spirv_cross Threads::Threads
  PRIVATE me_warnings)
