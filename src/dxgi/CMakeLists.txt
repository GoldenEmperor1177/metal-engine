target_sources(me_d3d12 PRIVATE guids.cpp adapter.cpp factory.cpp swapchain.cpp create_factory.cpp
                                helpers.cpp output.cpp debug.cpp)
add_library(me_dxgi ALIAS me_d3d12)
