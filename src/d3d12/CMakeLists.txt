add_library(me_d3d12 STATIC device.cpp features.cpp raytracing.cpp state_object.cpp dred.cpp create_device.cpp objects.cpp blob.cpp root_signature.cpp pipeline.cpp pipeline_stream.cpp tiling.cpp pipeline_library.cpp info_queue.cpp checks.cpp)
target_include_directories(me_d3d12 PUBLIC
  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src> $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>)
target_link_libraries(me_d3d12
  PUBLIC me_core me_shader Microsoft::DirectX-Headers Microsoft::DirectX-Guids
  PRIVATE me_warnings)
