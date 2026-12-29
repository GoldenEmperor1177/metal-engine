# Microsoft's D3D12 samples, built from patched copies of a DirectX-Graphics-Samples checkout.
# See README.md.

if(NOT ME_DIRECTXMATH_DIR OR NOT ME_DXSAMPLES_SHADERS)
  message(FATAL_ERROR "ME_DXSAMPLES_DIR also needs ME_DIRECTXMATH_DIR and ME_DXSAMPLES_SHADERS")
endif()

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  ${CMAKE_CURRENT_SOURCE_DIR}/prepare.sh)

foreach(sample D3D12ExecuteIndirect D3D12DynamicIndexing D3D12Multithreading D3D12PredicationQueries
                D3D12nBodyGravity D3D12Bundles D3D12SmallResources D3D12ReservedResources
                HelloWindow HelloTriangle HelloTexture HelloConstBuffers HelloFrameBuffering HelloBundles
                D3D12Fullscreen
                D3D12DepthBoundsTest)
  set(prepared ${PROJECT_BINARY_DIR}/dxsamples-source/${sample})
  execute_process(
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/prepare.sh ${ME_DXSAMPLES_DIR} ${sample} ${prepared}
    COMMAND_ERROR_IS_FATAL ANY)
  file(GLOB sources ${prepared}/*.cpp)
  add_executable(dx_${sample} ${sources} src/harness.cpp)
  # Each sample has a folder of its own: their shaders have the same names.
  set_target_properties(dx_${sample} PROPERTIES OUTPUT_NAME ${sample} CXX_STANDARD 17
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/${sample})
  target_include_directories(dx_${sample} PRIVATE
    ${prepared} src compat ${PROJECT_SOURCE_DIR}/include ../miniengine/compat)
  target_include_directories(dx_${sample} SYSTEM PRIVATE ${ME_DIRECTXMATH_DIR})
  target_compile_definitions(dx_${sample} PRIVATE UNICODE _UNICODE _M_ARM64=1)
  # Someone else's code: warnings are left off.
  target_compile_options(dx_${sample} PRIVATE -fms-extensions -fno-autolink -w
    -Wno-address-of-temporary -include ${CMAKE_CURRENT_SOURCE_DIR}/src/me_glue.h)
  target_link_libraries(dx_${sample} PRIVATE me_d3d12 me_metal)
  add_custom_command(TARGET dx_${sample} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${ME_DXSAMPLES_SHADERS}/${sample}
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${ME_DXSAMPLES_SHADERS}/${sample}
            $<TARGET_FILE_DIR:dx_${sample}>)
  # Data files the sample reads next to the program.
  file(GLOB assets ${prepared}/*.bin)
  foreach(asset ${assets})
    add_custom_command(TARGET dx_${sample} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy ${asset} $<TARGET_FILE_DIR:dx_${sample}>)
  endforeach()
endforeach()
