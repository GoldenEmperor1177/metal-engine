add_library(me_metal STATIC device.mm accel.mm queue.mm pipeline.mm heap.mm window.mm swapchain.mm capture.mm)
target_include_directories(me_metal PUBLIC
  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src> $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>)
target_compile_options(me_metal PRIVATE -fobjc-arc)
target_link_libraries(me_metal
  PUBLIC me_core
  PRIVATE me_warnings "-framework Metal" "-framework Foundation" "-framework QuartzCore"
          "-framework AppKit" "-framework CoreGraphics" "-framework ImageIO")
