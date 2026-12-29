#include "d3d12/checks.h"

#include <cstdio>

#include "core/format.h"
#include "core/raw.h"

namespace me::d3d12 {

namespace {

std::string number(uint64_t value) {
    return std::to_string(value);
}

std::string hex(uint32_t value) {
    char text[16];
    std::snprintf(text, sizeof text, "0x%X", value);
    return text;
}

} // namespace

std::vector<Finding> check_resource(const D3D12_HEAP_PROPERTIES* heap,
                                    const D3D12_RESOURCE_DESC& desc,
                                    D3D12_RESOURCE_STATES initial_state) {
    std::vector<Finding> found;
    auto add = [&found](D3D12_MESSAGE_ID id, std::string text) {
        found.push_back({id, std::move(text)});
    };
    const uint32_t dimension = raw(desc.Dimension);
    const uint32_t flags = raw(desc.Flags);
    constexpr uint32_t kRenderTarget = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    constexpr uint32_t kDepthStencil = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    constexpr uint32_t kUnordered = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    if (dimension < D3D12_RESOURCE_DIMENSION_BUFFER ||
        dimension > D3D12_RESOURCE_DIMENSION_TEXTURE3D) {
        add(D3D12_MESSAGE_ID_CREATERESOURCE_UNRECOGNIZEDDIMENSIONALITY,
            "the resource dimension " + number(dimension) + " is not one D3D12 has");
        return found;
    }
    if (dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
        if (desc.Width == 0) {
            add(D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDDIMENSIONS, "a buffer has a width of 0");
        }
        if (desc.Height != 1 || desc.DepthOrArraySize != 1 || desc.MipLevels != 1) {
            add(D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDDIMENSIONS,
                "a buffer has a height, depth and mip level count of 1");
        }
        if (raw(desc.Format) != DXGI_FORMAT_UNKNOWN) {
            add(D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDFORMAT,
                "a buffer's format has to be DXGI_FORMAT_UNKNOWN");
        }
        if (desc.SampleDesc.Count != 1 || desc.SampleDesc.Quality != 0) {
            add(D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDSAMPLEDESC,
                "a buffer has a sample count of 1 and quality 0");
        }
        if (raw(desc.Layout) != D3D12_TEXTURE_LAYOUT_ROW_MAJOR) {
            add(D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDLAYOUT,
                "a buffer's layout has to be D3D12_TEXTURE_LAYOUT_ROW_MAJOR");
        }
        if ((flags & (kRenderTarget | kDepthStencil)) != 0) {
            add(D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDMISCFLAGS,
                "a buffer cannot be a render target or a depth stencil");
        }
    } else {
        if (desc.Width == 0 || desc.Height == 0 || desc.DepthOrArraySize == 0) {
            add(D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDDIMENSIONS,
                "a texture has no size: " + number(desc.Width) + " x " + number(desc.Height) +
                    " x " + number(desc.DepthOrArraySize));
        }
        if (raw(desc.Format) == DXGI_FORMAT_UNKNOWN) {
            add(D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDFORMAT,
                "a texture needs a format, not DXGI_FORMAT_UNKNOWN");
        }
        if (desc.Width != 0 && desc.Height != 0 && desc.Width <= 0xFFFFFFFFu) {
            const uint32_t chain = mip_chain_length(
                static_cast<uint32_t>(desc.Width), desc.Height,
                dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? desc.DepthOrArraySize : 1);
            if (desc.MipLevels > chain) {
                add(D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDMIPLEVELS,
                    "the texture has " + number(desc.MipLevels) + " mip levels; a " +
                        number(desc.Width) + " x " + number(desc.Height) + " one has at most " +
                        number(chain));
            }
        }
        const uint32_t samples = desc.SampleDesc.Count;
        if (samples == 0 || samples > 32 || (samples & (samples - 1)) != 0) {
            add(D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDSAMPLEDESC,
                "the sample count " + number(samples) + " is not a power of two up to 32");
        } else if (samples > 1 &&
                   (desc.MipLevels != 1 || (flags & (kRenderTarget | kDepthStencil)) == 0)) {
            add(D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDSAMPLEDESC,
                "a multisampled texture has one mip level and is a render target or depth stencil");
        }
        if ((flags & kRenderTarget) != 0 && (flags & kDepthStencil) != 0) {
            add(D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDMISCFLAGS,
                "a texture cannot be both a render target and a depth stencil");
        }
        if ((flags & kDepthStencil) != 0 && (flags & kUnordered) != 0) {
            add(D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDMISCFLAGS,
                "a depth stencil texture cannot allow unordered access");
        }
        if (dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D && (flags & kDepthStencil) != 0) {
            add(D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDMISCFLAGS,
                "a 3D texture cannot be a depth stencil");
        }
        if (raw(desc.Layout) == D3D12_TEXTURE_LAYOUT_ROW_MAJOR &&
            dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) {
            add(D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDLAYOUT,
                "only a 2D texture can have a row-major layout");
        }
    }
    if (heap != nullptr) {
        const uint32_t type = raw(heap->Type);
        const uint32_t state = raw(initial_state);
        if (type == D3D12_HEAP_TYPE_UPLOAD || type == D3D12_HEAP_TYPE_READBACK) {
            if ((flags & (kRenderTarget | kDepthStencil | kUnordered)) != 0) {
                add(D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDMISCFLAGS,
                    "a resource on an upload or readback heap cannot be a render target, depth "
                    "stencil or allow unordered access");
            }
            if (type == D3D12_HEAP_TYPE_UPLOAD && state != D3D12_RESOURCE_STATE_GENERIC_READ) {
                add(D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDDESC,
                    "a resource on an upload heap starts in D3D12_RESOURCE_STATE_GENERIC_READ, "
                    "not " +
                        hex(state));
            }
            if (type == D3D12_HEAP_TYPE_READBACK && state != D3D12_RESOURCE_STATE_COPY_DEST) {
                add(D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDDESC,
                    "a resource on a readback heap starts in D3D12_RESOURCE_STATE_COPY_DEST, not " +
                        hex(state));
            }
        }
    }
    return found;
}

std::vector<Finding> check_heap(const D3D12_HEAP_DESC& desc) {
    std::vector<Finding> found;
    const uint32_t type = raw(desc.Properties.Type);
    if (type < D3D12_HEAP_TYPE_DEFAULT || type > D3D12_HEAP_TYPE_CUSTOM) {
        found.push_back({D3D12_MESSAGE_ID_CREATEHEAP_UNRECOGNIZEDHEAPTYPE,
                         "the heap type " + number(type) + " is not one D3D12 has"});
    }
    if (desc.SizeInBytes == 0) {
        found.push_back({D3D12_MESSAGE_ID_CREATEHEAP_INVALIDSIZE, "a heap has a size of 0"});
    } else if (desc.SizeInBytes % D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT != 0) {
        found.push_back(
            {D3D12_MESSAGE_ID_CREATEHEAP_INVALIDSIZE,
             "a heap's size is a multiple of 64 KiB; " + number(desc.SizeInBytes) + " is not"});
    }
    if (desc.Alignment != 0 && desc.Alignment != D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT &&
        desc.Alignment != D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT) {
        found.push_back(
            {D3D12_MESSAGE_ID_CREATEHEAP_INVALIDALIGNMENT,
             "a heap's alignment is 0, 64 KiB or 4 MiB, not " + number(desc.Alignment)});
    }
    return found;
}

std::vector<Finding> check_descriptor_heap(const D3D12_DESCRIPTOR_HEAP_DESC& desc) {
    std::vector<Finding> found;
    const uint32_t type = raw(desc.Type);
    if (type >= D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES) {
        found.push_back({D3D12_MESSAGE_ID_CREATE_DESCRIPTOR_HEAP_INVALID_DESC,
                         "the descriptor heap type " + number(type) + " is not one D3D12 has"});
    }
    if (desc.NumDescriptors == 0) {
        found.push_back({D3D12_MESSAGE_ID_CREATE_DESCRIPTOR_HEAP_INVALID_DESC,
                         "a descriptor heap holds at least one descriptor"});
    }
    if ((raw(desc.Flags) & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) != 0 &&
        (type == D3D12_DESCRIPTOR_HEAP_TYPE_RTV || type == D3D12_DESCRIPTOR_HEAP_TYPE_DSV)) {
        found.push_back({D3D12_MESSAGE_ID_CREATE_DESCRIPTOR_HEAP_INVALID_DESC,
                         "a render target or depth stencil heap cannot be shader visible"});
    }
    if ((raw(desc.Flags) & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) != 0) {
        const uint32_t limit = type == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER ? 2048 : 1000000;
        if (desc.NumDescriptors > limit) {
            found.push_back({D3D12_MESSAGE_ID_CREATE_DESCRIPTOR_HEAP_INVALID_DESC,
                             "a shader visible heap of this type holds at most " + number(limit) +
                                 " descriptors, not " + number(desc.NumDescriptors)});
        }
    }
    return found;
}

std::vector<Finding> check_graphics_pipeline(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc) {
    std::vector<Finding> found;
    if (desc.VS.pShaderBytecode == nullptr || desc.VS.BytecodeLength == 0) {
        found.push_back({D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_VERTEX_SHADER_NOT_SET,
                         "the pipeline has no vertex shader"});
    }
    if (desc.NumRenderTargets > 8) {
        found.push_back(
            {D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_INVALID_RENDER_TARGET_COUNT,
             "NumRenderTargets is " + number(desc.NumRenderTargets) + "; the most is 8"});
    }
    for (UINT i = 0; i < desc.NumRenderTargets && i < 8; ++i) {
        if (raw(desc.RTVFormats[i]) == DXGI_FORMAT_UNKNOWN) {
            found.push_back({D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_RENDERTARGETVIEW_NOT_SET,
                             "render target " + number(i) + " has no format"});
        }
    }
    if (desc.DepthStencilState.DepthEnable != 0 && raw(desc.DSVFormat) == DXGI_FORMAT_UNKNOWN) {
        found.push_back({D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_DEPTHSTENCILVIEW_NOT_SET,
                         "depth testing is on but DSVFormat is DXGI_FORMAT_UNKNOWN"});
    }
    const uint32_t topology = raw(desc.PrimitiveTopologyType);
    if (topology < D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT ||
        topology > D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH) {
        found.push_back({D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_INVALID_PRIMITIVETOPOLOGY,
                         "PrimitiveTopologyType " + number(topology) + " is not a valid type"});
    }
    if (desc.InputLayout.NumElements != 0 && desc.InputLayout.pInputElementDescs == nullptr) {
        found.push_back({D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_INPUTLAYOUT_NOT_SET,
                         "the input layout lists elements but has no element array"});
    }
    return found;
}

std::vector<Finding> check_compute_pipeline(const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc) {
    std::vector<Finding> found;
    if (desc.CS.pShaderBytecode == nullptr || desc.CS.BytecodeLength == 0) {
        found.push_back({D3D12_MESSAGE_ID_CREATECOMPUTEPIPELINESTATE_INVALID_SHADER,
                         "the pipeline has no compute shader"});
    }
    return found;
}

std::vector<Finding> check_view(ViewKind kind, const D3D12_RESOURCE_DESC& desc) {
    std::vector<Finding> found;
    const uint32_t flags = raw(desc.Flags);
    switch (kind) {
    case ViewKind::RenderTarget:
        if ((flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == 0) {
            found.push_back({D3D12_MESSAGE_ID_CREATERENDERTARGETVIEW_INVALIDDESC,
                             "the resource was not created with ALLOW_RENDER_TARGET"});
        }
        break;
    case ViewKind::DepthStencil:
        if ((flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) == 0) {
            found.push_back({D3D12_MESSAGE_ID_CREATEDEPTHSTENCILVIEW_INVALIDDESC,
                             "the resource was not created with ALLOW_DEPTH_STENCIL"});
        }
        break;
    case ViewKind::UnorderedAccess:
        if ((flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0) {
            found.push_back({D3D12_MESSAGE_ID_CREATEUNORDEREDACCESSVIEW_INVALIDDESC,
                             "the resource was not created with ALLOW_UNORDERED_ACCESS"});
        }
        break;
    case ViewKind::ShaderResource:
        if ((flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0) {
            found.push_back({D3D12_MESSAGE_ID_CREATESHADERRESOURCEVIEW_INVALIDDESC,
                             "the resource was created with DENY_SHADER_RESOURCE"});
        }
        break;
    }
    return found;
}

} // namespace me::d3d12
