#include <cstdlib>
#include <cstring>

#include "tests.h"

int main() {
    // ME_UNIT_ONLY=threads runs the threads test alone, for the thread sanitizer, which cannot
    // take the heavy fuzz tests in its memory.
    const char* only = std::getenv("ME_UNIT_ONLY");
    if (only != nullptr && std::strcmp(only, "threads") == 0) {
        test_threads();
        test_heap_threads();
        return 0;
    }
    // ME_UNIT_ONLY=spirv runs the SPIR-V linker test alone.
    if (only != nullptr && std::strcmp(only, "spirv") == 0) {
        test_spirv_link();
        test_rt_kernel();
        test_state_object();
        test_raytracing_tier();
        return 0;
    }
    // ME_UNIT_ONLY=fuzz runs the two fuzz tests alone, for a long campaign
    // (ME_CORRUPT_ROUNDS, ME_CORRUPT_SEED, ME_ROOTSIG_ROUNDS, ME_ROOTSIG_SEED).
    if (only != nullptr && std::strcmp(only, "fuzz") == 0) {
        test_corrupt_shaders();
        test_root_signature_fuzz();
        return 0;
    }
    test_refcount();
    test_d3d12_device();
    test_dxgi();
    test_commands();
    test_shader();
    test_pipeline();
    test_headers();
    test_hostile();
    test_corrupt_shaders();
    test_root_signature_fuzz();
    test_constant_buffers();
    test_formats();
    test_textures();
    test_depth_and_indices();
    test_compute();
    test_multisampling();
    test_bundles();
    test_root_parameters();
    test_samplers();
    test_uav_textures();
    test_copies();
    test_clear_unordered();
    test_resize_buffers();
    test_queries();
    test_uav_counters();
    test_typeless();
    test_execute_indirect();
    test_placed_resources();
    test_table();
    test_feature_support();
    test_arrays_and_cubes();
    test_residency_and_barriers();
    test_slice_views();
    test_typed_buffers();
    test_texture_arrays();
    test_geometry_shaders();
    test_tiling();
    test_volumes();
    test_tessellation();
    test_tessellator();
    test_outputs();
    test_pipeline_library();
    test_private_data();
    test_markers();
    test_debug_layer();
    test_info_queue();
    test_validation_messages();
    test_validation_draws();
    test_validation_bindings();
    test_validation_states();
    test_validation_creation();
    test_validation_targets();
    test_compile_cache();
    test_device_removed();
    test_device_interfaces();
    test_dxgi_p1();
    test_render_passes();
    test_component_mapping();
    test_heap_flags();
    test_threads();
    test_feature_queries();
    test_bindless();
    test_root_spaces();
    test_root_blob();
    test_dxbc();
    test_spirv_link();
    test_rt_kernel();
    test_state_object();
    test_raytracing_tier();
    test_raytracing();
    test_signature();
    test_debug_interfaces();
    test_heap_threads();
    return 0;
}
