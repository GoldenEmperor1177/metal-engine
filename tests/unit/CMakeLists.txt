add_executable(me_unit_tests refcount_test.cpp d3d12_device_test.cpp dxgi_test.cpp commands_test.cpp shader_test.cpp pipeline_test.cpp headers_test.cpp hostile_test.cpp corrupt_shader_test.cpp rootsig_fuzz_test.cpp constant_buffer_test.cpp format_test.cpp texture_test.cpp depth_test.cpp compute_test.cpp multisample_test.cpp bundle_test.cpp root_params_test.cpp sampler_test.cpp uav_texture_test.cpp array_test.cpp residency_test.cpp slice_view_test.cpp typed_buffer_test.cpp texarray_test.cpp geometry_test.cpp tiling_test.cpp volume_test.cpp tessellation_test.cpp tessellator_test.cpp root_blob_test.cpp output_test.cpp pipeline_library_test.cpp copy_test.cpp clear_uav_test.cpp resize_test.cpp query_test.cpp counter_test.cpp typeless_test.cpp indirect_test.cpp placed_test.cpp table_test.cpp feature_test.cpp private_data_test.cpp validation_test.cpp validation_draw_test.cpp compile_cache_test.cpp removed_test.cpp device_interfaces_test.cpp dxgi_p1_test.cpp render_pass_test.cpp swizzle_test.cpp threads_test.cpp feature_queries_test.cpp bindless_test.cpp root_spaces_test.cpp dxbc_test.cpp raytracing_test.cpp signature_test.cpp debug_interfaces_test.cpp spirv_link_test.cpp fake_gpu.cpp main.cpp)
target_link_libraries(me_unit_tests PRIVATE me_d3d12 me_shader me_core me_warnings)
add_test(NAME unit COMMAND me_unit_tests)
target_include_directories(me_unit_tests PRIVATE ${PROJECT_SOURCE_DIR}/samples/triangle
                                                  ${PROJECT_SOURCE_DIR}/samples/constbuffer
                                                  ${PROJECT_SOURCE_DIR}/samples/highviews
                                                  ${PROJECT_SOURCE_DIR}/samples/groupshared
                                                  ${PROJECT_SOURCE_DIR}/samples/texture
                                                  ${PROJECT_SOURCE_DIR}/samples/compute
                                                  ${PROJECT_SOURCE_DIR}/samples/uavtexture
                                                  ${PROJECT_SOURCE_DIR}/samples/typedload
                                                  ${PROJECT_SOURCE_DIR}/samples/uavcounter
                                                  ${PROJECT_SOURCE_DIR}/samples/cubemap
                                                  ${PROJECT_SOURCE_DIR}/samples/typedbuffer
                                                  ${PROJECT_SOURCE_DIR}/samples/bindless
                                                  ${PROJECT_SOURCE_DIR}/samples/geometry
                                                  ${PROJECT_SOURCE_DIR}/samples/tessellation
                                                  ${PROJECT_SOURCE_DIR}/samples/atomics
                                                  ${PROJECT_SOURCE_DIR}/samples/streamout
                                                  ${PROJECT_SOURCE_DIR}/samples/raytracing)
