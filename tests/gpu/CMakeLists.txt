add_executable(me_gpu_tests device_test.cpp)
target_link_libraries(me_gpu_tests PRIVATE me_d3d12 me_metal me_warnings)
add_test(NAME gpu COMMAND me_gpu_tests)

add_executable(me_view_tests view_test.cpp view_helper.mm)
target_compile_options(me_view_tests PRIVATE -fobjc-arc)
target_link_libraries(me_view_tests PRIVATE me_d3d12 me_metal me_warnings
                      "-framework AppKit" "-framework QuartzCore")
add_test(NAME view COMMAND me_view_tests)
