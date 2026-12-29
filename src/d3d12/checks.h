#pragma once

#include "d3d12/api.h"

#include <string>
#include <vector>

namespace me::d3d12 {

// One thing wrong with the arguments of a call, found by the debug layer's checks.
struct Finding {
    D3D12_MESSAGE_ID id;
    std::string text;
};

// The checks of what a program asks to be created. Each returns every problem it sees, none for a
// description D3D12 accepts. They look only at the description: whether this library can make the
// object is a separate matter.
std::vector<Finding> check_resource(const D3D12_HEAP_PROPERTIES* heap,
                                    const D3D12_RESOURCE_DESC& desc,
                                    D3D12_RESOURCE_STATES initial_state);
std::vector<Finding> check_heap(const D3D12_HEAP_DESC& desc);
std::vector<Finding> check_descriptor_heap(const D3D12_DESCRIPTOR_HEAP_DESC& desc);
std::vector<Finding> check_graphics_pipeline(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc);
std::vector<Finding> check_compute_pipeline(const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc);

// The kind of view a call makes, for the checks of what a view is made from.
enum class ViewKind { ShaderResource, UnorderedAccess, RenderTarget, DepthStencil };
// `desc` is the description of the resource the view is made of.
std::vector<Finding> check_view(ViewKind kind, const D3D12_RESOURCE_DESC& desc);

} // namespace me::d3d12
