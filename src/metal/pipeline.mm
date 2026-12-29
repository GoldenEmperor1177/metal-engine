#include <directx/dxgiformat.h>

#include <deque>
#include <map>
#include <mutex>
#include <system_error>
#include <thread>

#include "core/binding.h"
#include "core/log.h"
#include "metal/metal_types.h"
#include "shader/geometry.h"

namespace me::metal {

MTLPixelFormat pixel_format(uint32_t dxgi) {
    switch (dxgi) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
        return MTLPixelFormatRGBA8Unorm;
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return MTLPixelFormatRGBA8Unorm_sRGB;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
        return MTLPixelFormatBGRA8Unorm;
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return MTLPixelFormatBGRA8Unorm_sRGB;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
        return MTLPixelFormatRGB10A2Unorm;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return MTLPixelFormatRGBA16Float;
    case DXGI_FORMAT_D32_FLOAT:
        return MTLPixelFormatDepth32Float;
    case DXGI_FORMAT_D16_UNORM:
        return MTLPixelFormatDepth16Unorm;
    // Apple GPUs have no 24-bit depth, so D24 with stencil is stored as D32 with stencil.
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
        return MTLPixelFormatDepth32Float_Stencil8;
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
        return MTLPixelFormatRGBA32Float;
    case DXGI_FORMAT_R16G16B16A16_UNORM:
        return MTLPixelFormatRGBA16Unorm;
    case DXGI_FORMAT_R32G32_FLOAT:
        return MTLPixelFormatRG32Float;
    case DXGI_FORMAT_R16G16_FLOAT:
        return MTLPixelFormatRG16Float;
    case DXGI_FORMAT_R32_FLOAT:
        return MTLPixelFormatR32Float;
    case DXGI_FORMAT_R16_FLOAT:
        return MTLPixelFormatR16Float;
    case DXGI_FORMAT_R8G8_UNORM:
        return MTLPixelFormatRG8Unorm;
    case DXGI_FORMAT_R8_UNORM:
        return MTLPixelFormatR8Unorm;
    case DXGI_FORMAT_R8G8B8A8_SNORM:
        return MTLPixelFormatRGBA8Snorm;
    case DXGI_FORMAT_R8G8B8A8_UINT:
        return MTLPixelFormatRGBA8Uint;
    case DXGI_FORMAT_R8G8B8A8_SINT:
        return MTLPixelFormatRGBA8Sint;
    case DXGI_FORMAT_R32G32B32A32_UINT:
        return MTLPixelFormatRGBA32Uint;
    case DXGI_FORMAT_R32G32B32A32_SINT:
        return MTLPixelFormatRGBA32Sint;
    case DXGI_FORMAT_R32G32_UINT:
        return MTLPixelFormatRG32Uint;
    case DXGI_FORMAT_R32G32_SINT:
        return MTLPixelFormatRG32Sint;
    case DXGI_FORMAT_R32_UINT:
        return MTLPixelFormatR32Uint;
    case DXGI_FORMAT_R32_SINT:
        return MTLPixelFormatR32Sint;
    case DXGI_FORMAT_R16G16B16A16_UINT:
        return MTLPixelFormatRGBA16Uint;
    case DXGI_FORMAT_R16G16B16A16_SINT:
        return MTLPixelFormatRGBA16Sint;
    case DXGI_FORMAT_R16G16B16A16_SNORM:
        return MTLPixelFormatRGBA16Snorm;
    case DXGI_FORMAT_R16G16_UNORM:
        return MTLPixelFormatRG16Unorm;
    case DXGI_FORMAT_R16G16_UINT:
        return MTLPixelFormatRG16Uint;
    case DXGI_FORMAT_R16G16_SINT:
        return MTLPixelFormatRG16Sint;
    case DXGI_FORMAT_R16_UNORM:
        return MTLPixelFormatR16Unorm;
    case DXGI_FORMAT_R16_UINT:
        return MTLPixelFormatR16Uint;
    case DXGI_FORMAT_R16_SINT:
        return MTLPixelFormatR16Sint;
    case DXGI_FORMAT_R8G8_UINT:
        return MTLPixelFormatRG8Uint;
    case DXGI_FORMAT_R8G8_SINT:
        return MTLPixelFormatRG8Sint;
    case DXGI_FORMAT_R8_UINT:
        return MTLPixelFormatR8Uint;
    case DXGI_FORMAT_R8_SINT:
        return MTLPixelFormatR8Sint;
    case DXGI_FORMAT_R11G11B10_FLOAT:
        return MTLPixelFormatRG11B10Float;
    case DXGI_FORMAT_BC1_UNORM:
        return MTLPixelFormatBC1_RGBA;
    case DXGI_FORMAT_BC1_UNORM_SRGB:
        return MTLPixelFormatBC1_RGBA_sRGB;
    case DXGI_FORMAT_BC2_UNORM:
        return MTLPixelFormatBC2_RGBA;
    case DXGI_FORMAT_BC2_UNORM_SRGB:
        return MTLPixelFormatBC2_RGBA_sRGB;
    case DXGI_FORMAT_BC3_UNORM:
        return MTLPixelFormatBC3_RGBA;
    case DXGI_FORMAT_BC3_UNORM_SRGB:
        return MTLPixelFormatBC3_RGBA_sRGB;
    case DXGI_FORMAT_BC4_UNORM:
        return MTLPixelFormatBC4_RUnorm;
    case DXGI_FORMAT_BC5_UNORM:
        return MTLPixelFormatBC5_RGUnorm;
    case DXGI_FORMAT_R8_SNORM:
        return MTLPixelFormatR8Snorm;
    case DXGI_FORMAT_R8G8_SNORM:
        return MTLPixelFormatRG8Snorm;
    case DXGI_FORMAT_R16_SNORM:
        return MTLPixelFormatR16Snorm;
    case DXGI_FORMAT_R16G16_SNORM:
        return MTLPixelFormatRG16Snorm;
    case DXGI_FORMAT_A8_UNORM:
        return MTLPixelFormatA8Unorm;
    case DXGI_FORMAT_R10G10B10A2_UINT:
        return MTLPixelFormatRGB10A2Uint;
    case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
        return MTLPixelFormatRGB9E5Float;
    case DXGI_FORMAT_BC4_SNORM:
        return MTLPixelFormatBC4_RSnorm;
    case DXGI_FORMAT_BC5_SNORM:
        return MTLPixelFormatBC5_RGSnorm;
    case DXGI_FORMAT_BC6H_UF16:
        return MTLPixelFormatBC6H_RGBUfloat;
    case DXGI_FORMAT_BC6H_SF16:
        return MTLPixelFormatBC6H_RGBFloat;
    case DXGI_FORMAT_BC7_UNORM:
        return MTLPixelFormatBC7_RGBAUnorm;
    case DXGI_FORMAT_BC7_UNORM_SRGB:
        return MTLPixelFormatBC7_RGBAUnorm_sRGB;
    default:
        return MTLPixelFormatInvalid;
    }
}

MTLVertexFormat vertex_format(uint32_t dxgi) {
    switch (dxgi) {
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
        return MTLVertexFormatFloat4;
    case DXGI_FORMAT_R32G32B32A32_UINT:
        return MTLVertexFormatUInt4;
    case DXGI_FORMAT_R32G32B32A32_SINT:
        return MTLVertexFormatInt4;
    case DXGI_FORMAT_R32G32B32_FLOAT:
        return MTLVertexFormatFloat3;
    case DXGI_FORMAT_R32G32B32_UINT:
        return MTLVertexFormatUInt3;
    case DXGI_FORMAT_R32G32B32_SINT:
        return MTLVertexFormatInt3;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return MTLVertexFormatHalf4;
    case DXGI_FORMAT_R16G16B16A16_UNORM:
        return MTLVertexFormatUShort4Normalized;
    case DXGI_FORMAT_R16G16B16A16_UINT:
        return MTLVertexFormatUShort4;
    case DXGI_FORMAT_R16G16B16A16_SNORM:
        return MTLVertexFormatShort4Normalized;
    case DXGI_FORMAT_R16G16B16A16_SINT:
        return MTLVertexFormatShort4;
    case DXGI_FORMAT_R32G32_FLOAT:
        return MTLVertexFormatFloat2;
    case DXGI_FORMAT_R32G32_UINT:
        return MTLVertexFormatUInt2;
    case DXGI_FORMAT_R32G32_SINT:
        return MTLVertexFormatInt2;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
        return MTLVertexFormatUInt1010102Normalized;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
        return MTLVertexFormatUChar4Normalized;
    case DXGI_FORMAT_R8G8B8A8_UINT:
        return MTLVertexFormatUChar4;
    case DXGI_FORMAT_R8G8B8A8_SNORM:
        return MTLVertexFormatChar4Normalized;
    case DXGI_FORMAT_R8G8B8A8_SINT:
        return MTLVertexFormatChar4;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
        return MTLVertexFormatUChar4Normalized_BGRA;
    case DXGI_FORMAT_R16G16_FLOAT:
        return MTLVertexFormatHalf2;
    case DXGI_FORMAT_R16G16_UNORM:
        return MTLVertexFormatUShort2Normalized;
    case DXGI_FORMAT_R16G16_UINT:
        return MTLVertexFormatUShort2;
    case DXGI_FORMAT_R16G16_SNORM:
        return MTLVertexFormatShort2Normalized;
    case DXGI_FORMAT_R16G16_SINT:
        return MTLVertexFormatShort2;
    case DXGI_FORMAT_R32_FLOAT:
        return MTLVertexFormatFloat;
    case DXGI_FORMAT_R32_UINT:
        return MTLVertexFormatUInt;
    case DXGI_FORMAT_R32_SINT:
        return MTLVertexFormatInt;
    case DXGI_FORMAT_R8G8_UNORM:
        return MTLVertexFormatUChar2Normalized;
    case DXGI_FORMAT_R8G8_UINT:
        return MTLVertexFormatUChar2;
    case DXGI_FORMAT_R8G8_SNORM:
        return MTLVertexFormatChar2Normalized;
    case DXGI_FORMAT_R8G8_SINT:
        return MTLVertexFormatChar2;
    case DXGI_FORMAT_R16_FLOAT:
        return MTLVertexFormatHalf;
    case DXGI_FORMAT_R16_UNORM:
        return MTLVertexFormatUShortNormalized;
    case DXGI_FORMAT_R16_UINT:
        return MTLVertexFormatUShort;
    case DXGI_FORMAT_R16_SNORM:
        return MTLVertexFormatShortNormalized;
    case DXGI_FORMAT_R16_SINT:
        return MTLVertexFormatShort;
    case DXGI_FORMAT_R8_UNORM:
        return MTLVertexFormatUCharNormalized;
    case DXGI_FORMAT_R8_UINT:
        return MTLVertexFormatUChar;
    case DXGI_FORMAT_R8_SNORM:
        return MTLVertexFormatCharNormalized;
    case DXGI_FORMAT_R8_SINT:
        return MTLVertexFormatChar;
    default:
        return MTLVertexFormatInvalid;
    }
}

namespace {

// The Metal format of a value one tessellation stage hands to the next.
MTLVertexFormat tess_format(const backend::TessValue& value) {
    static constexpr MTLVertexFormat kFormats[3][4] = {
        {MTLVertexFormatFloat, MTLVertexFormatFloat2, MTLVertexFormatFloat3, MTLVertexFormatFloat4},
        {MTLVertexFormatUInt, MTLVertexFormatUInt2, MTLVertexFormatUInt3, MTLVertexFormatUInt4},
        {MTLVertexFormatInt, MTLVertexFormatInt2, MTLVertexFormatInt3, MTLVertexFormatInt4}};
    if (value.kind > 2 || value.components < 1 || value.components > 4) {
        return MTLVertexFormatInvalid;
    }
    return kFormats[value.kind][value.components - 1];
}

// D3D12_BLEND values. The alpha channel treats the color variants as their alpha counterparts.
MTLBlendFactor blend_factor(uint32_t factor, bool alpha) {
    switch (factor) {
    case 1:
        return MTLBlendFactorZero;
    case 2:
        return MTLBlendFactorOne;
    case 3:
        return alpha ? MTLBlendFactorSourceAlpha : MTLBlendFactorSourceColor;
    case 4:
        return alpha ? MTLBlendFactorOneMinusSourceAlpha : MTLBlendFactorOneMinusSourceColor;
    case 5:
        return MTLBlendFactorSourceAlpha;
    case 6:
        return MTLBlendFactorOneMinusSourceAlpha;
    case 7:
        return MTLBlendFactorDestinationAlpha;
    case 8:
        return MTLBlendFactorOneMinusDestinationAlpha;
    case 9:
        return alpha ? MTLBlendFactorDestinationAlpha : MTLBlendFactorDestinationColor;
    case 10:
        return alpha ? MTLBlendFactorOneMinusDestinationAlpha
                     : MTLBlendFactorOneMinusDestinationColor;
    case 11:
        return MTLBlendFactorSourceAlphaSaturated;
    case 16:
        return alpha ? MTLBlendFactorSource1Alpha : MTLBlendFactorSource1Color;
    case 17:
        return alpha ? MTLBlendFactorOneMinusSource1Alpha : MTLBlendFactorOneMinusSource1Color;
    case 18:
        return MTLBlendFactorSource1Alpha;
    case 19:
        return MTLBlendFactorOneMinusSource1Alpha;
    case 14:
        return alpha ? MTLBlendFactorBlendAlpha : MTLBlendFactorBlendColor;
    case 15:
        return alpha ? MTLBlendFactorOneMinusBlendAlpha : MTLBlendFactorOneMinusBlendColor;
    default:
        return MTLBlendFactorOne;
    }
}

MTLStencilOperation stencil_operation(uint32_t operation) {
    switch (operation) {
    case 2:
        return MTLStencilOperationZero;
    case 3:
        return MTLStencilOperationReplace;
    case 4:
        return MTLStencilOperationIncrementClamp;
    case 5:
        return MTLStencilOperationDecrementClamp;
    case 6:
        return MTLStencilOperationInvert;
    case 7:
        return MTLStencilOperationIncrementWrap;
    case 8:
        return MTLStencilOperationDecrementWrap;
    default:
        return MTLStencilOperationKeep;
    }
}

// D3D12 comparison functions start at 1 (never); Metal's start at 0.
MTLCompareFunction compare_function(uint32_t function) {
    static constexpr MTLCompareFunction kCompare[] = {
        MTLCompareFunctionNever,        MTLCompareFunctionLess,    MTLCompareFunctionEqual,
        MTLCompareFunctionLessEqual,    MTLCompareFunctionGreater, MTLCompareFunctionNotEqual,
        MTLCompareFunctionGreaterEqual, MTLCompareFunctionAlways};
    return function >= 1 && function <= 8 ? kCompare[function - 1] : MTLCompareFunctionAlways;
}

MTLStencilDescriptor* stencil_descriptor(const backend::StencilFace& face, uint8_t read_mask,
                                         uint8_t write_mask) {
    MTLStencilDescriptor* stencil = [[MTLStencilDescriptor alloc] init];
    stencil.stencilFailureOperation = stencil_operation(face.fail_op);
    stencil.depthFailureOperation = stencil_operation(face.depth_fail_op);
    stencil.depthStencilPassOperation = stencil_operation(face.pass_op);
    stencil.stencilCompareFunction = compare_function(face.function);
    stencil.readMask = read_mask;
    stencil.writeMask = write_mask;
    return stencil;
}

MTLBlendOperation blend_operation(uint32_t operation) {
    switch (operation) {
    case 2:
        return MTLBlendOperationSubtract;
    case 3:
        return MTLBlendOperationReverseSubtract;
    case 4:
        return MTLBlendOperationMin;
    case 5:
        return MTLBlendOperationMax;
    default:
        return MTLBlendOperationAdd;
    }
}

// Compiled libraries are kept by source text, so pipelines that share a shader compile it once.
// A library holds on to its device, so a device address in a key cannot be reused while it lives.
constexpr size_t kLibraryCacheBytes = size_t(128) << 20;

struct LibraryCache {
    std::mutex mutex;
    std::map<std::pair<void*, std::string>, id<MTLLibrary>> libraries;
    std::deque<std::pair<void*, std::string>> order;
    size_t bytes = 0;
};

LibraryCache& library_cache() {
    static LibraryCache* instance = new LibraryCache; // lives to the end of the process
    return *instance;
}

id<MTLLibrary> library_for(id<MTLDevice> device, const std::string& source, const char* what,
                           std::string* error) {
    LibraryCache& shared = library_cache();
    const std::pair<void*, std::string> key{(__bridge void*)device, source};
    {
        const std::lock_guard<std::mutex> lock(shared.mutex);
        const auto found = shared.libraries.find(key);
        if (found != shared.libraries.end()) {
            return found->second;
        }
    }
    NSError* failure = nil;
    id<MTLLibrary> library =
        [device newLibraryWithSource:[NSString stringWithUTF8String:source.c_str()]
                             options:nil
                               error:&failure];
    if (library == nil) {
        *error =
            std::string(what) + " did not compile: " + [failure.localizedDescription UTF8String];
        return nil;
    }
    if (source.size() <= kLibraryCacheBytes / 4) {
        const std::lock_guard<std::mutex> lock(shared.mutex);
        if (shared.libraries.find(key) == shared.libraries.end()) {
            shared.bytes += source.size();
            shared.order.push_back(key);
            shared.libraries[key] = library;
            while (shared.bytes > kLibraryCacheBytes && !shared.order.empty()) {
                const auto oldest = shared.libraries.find(shared.order.front());
                if (oldest != shared.libraries.end()) {
                    shared.bytes -= oldest->first.second.size();
                    shared.libraries.erase(oldest);
                }
                shared.order.pop_front();
            }
        }
    }
    return library;
}

id<MTLFunction> compile(id<MTLDevice> device, const std::string& source, const std::string& entry,
                        const char* what, std::string* error) {
    id<MTLLibrary> library = library_for(device, source, what, error);
    if (library == nil) {
        return nil;
    }
    id<MTLFunction> function =
        [library newFunctionWithName:[NSString stringWithUTF8String:entry.c_str()]];
    if (function == nil) {
        *error = std::string(what) + " has no entry point " + entry;
    }
    return function;
}

} // namespace

std::shared_ptr<backend::GpuPipeline>
make_pipeline(id<MTLDevice> device, const backend::RenderPipelineDesc& desc, std::string* error) {
    @autoreleasepool {
        // A depth-only pipeline has no pixel shader. The two shaders compile side by side.
        const bool shaded = !desc.fragment_msl.empty();
        id<MTLFunction> fragment = nil;
        std::string fragment_error;
        std::thread fragment_thread;
        const auto compile_fragment = [&] {
            @autoreleasepool {
                fragment = compile(device, desc.fragment_msl, desc.fragment_entry,
                                   "fragment shader", &fragment_error);
            }
        };
        if (shaded) {
            try {
                fragment_thread = std::thread(compile_fragment);
            } catch (const std::system_error&) {
                me::log("no thread for the fragment shader, compiling it after the vertex shader");
            }
        }
        // With a geometry shader the pixel shader is fed by the passthrough vertex shader, and the
        // pipeline's own vertex shader runs in a state of its own that only captures.
        const bool geometry = desc.geometry.has_value();
        // Stream output without a geometry shader has no passthrough: nothing is drawn from what
        // the vertex shader captures.
        const bool passthrough = geometry && !desc.geometry->passthrough_msl.empty();
        // Isolines are drawn the same way, from the vertices the domain shader's kernel made.
        const bool isolines =
            desc.tessellation.has_value() && !desc.tessellation->passthrough_msl.empty();
        id<MTLFunction> vertex =
            passthrough
                ? compile(device, desc.geometry->passthrough_msl, desc.geometry->passthrough_entry,
                          "passthrough vertex shader", error)
            : isolines
                ? compile(device, desc.tessellation->passthrough_msl,
                          desc.tessellation->passthrough_entry, "passthrough vertex shader", error)
                : compile(device, desc.vertex_msl, desc.vertex_entry, "vertex shader", error);
        if (fragment_thread.joinable()) {
            fragment_thread.join();
        } else if (shaded) {
            compile_fragment();
        }
        if (vertex != nil && shaded && fragment == nil) {
            *error = fragment_error;
        }
        if (vertex == nil || (shaded && fragment == nil)) {
            return nullptr;
        }

        MTLVertexDescriptor* layout = [MTLVertexDescriptor vertexDescriptor];
        for (const auto& attribute : desc.attributes) {
            const MTLVertexFormat format = vertex_format(attribute.format);
            if (format == MTLVertexFormatInvalid) {
                *error = "vertex format is not supported";
                return nullptr;
            }
            layout.attributes[attribute.location].format = format;
            layout.attributes[attribute.location].offset = attribute.offset;
            layout.attributes[attribute.location].bufferIndex = attribute.slot;
        }
        for (const auto& binding : desc.bindings) {
            layout.layouts[binding.slot].stride = MTLBufferLayoutStrideDynamic;
            layout.layouts[binding.slot].stepFunction = binding.per_instance
                                                            ? MTLVertexStepFunctionPerInstance
                                                            : MTLVertexStepFunctionPerVertex;
            layout.layouts[binding.slot].stepRate =
                binding.per_instance && binding.step_rate > 0 ? binding.step_rate : 1;
        }

        MTLRenderPipelineDescriptor* descriptor = [[MTLRenderPipelineDescriptor alloc] init];
        descriptor.vertexFunction = desc.mesh ? nil : vertex; // a mesh function is set below
        descriptor.fragmentFunction = fragment;
        descriptor.vertexDescriptor = passthrough || isolines || desc.mesh ? nil : layout;
        // Stream output that draws nothing: the vertex shader only captures.
        if (geometry && !passthrough && desc.geometry->stream_output.has_value() &&
            !desc.geometry->stream_output->rasterize) {
            descriptor.rasterizationEnabled = NO;
        }
        if (desc.tessellation.has_value() && !isolines) {
            // The domain shader reads what the hull kernel wrote: its control points once for each
            // control point of a patch, its patch values once for each patch.
            const backend::TessellationDesc& t = *desc.tessellation;
            MTLVertexDescriptor* tess_layout = [MTLVertexDescriptor vertexDescriptor];
            for (const backend::TessValue& value : t.point_values) {
                tess_layout.attributes[value.location].format = tess_format(value);
                tess_layout.attributes[value.location].offset = value.offset;
                tess_layout.attributes[value.location].bufferIndex = kTessOutputBuffer;
            }
            for (const backend::TessValue& value : t.patch_values) {
                tess_layout.attributes[value.location].format = tess_format(value);
                tess_layout.attributes[value.location].offset = value.offset;
                tess_layout.attributes[value.location].bufferIndex = kTessPatchBuffer;
            }
            // A buffer no attribute reads has no layout: Metal refuses one.
            if (!t.point_values.empty()) {
                tess_layout.layouts[kTessOutputBuffer].stride = t.point_bytes;
                tess_layout.layouts[kTessOutputBuffer].stepFunction =
                    MTLVertexStepFunctionPerPatchControlPoint;
            }
            if (!t.patch_values.empty()) {
                tess_layout.layouts[kTessPatchBuffer].stride = t.patch_bytes;
                tess_layout.layouts[kTessPatchBuffer].stepFunction = MTLVertexStepFunctionPerPatch;
            }
            descriptor.vertexDescriptor = tess_layout;
            descriptor.maxTessellationFactor = 64;
            descriptor.tessellationFactorFormat = MTLTessellationFactorFormatHalf;
            descriptor.tessellationControlPointIndexType = MTLTessellationControlPointIndexTypeNone;
            descriptor.tessellationFactorStepFunction = MTLTessellationFactorStepFunctionPerPatch;
            descriptor.tessellationOutputWindingOrder =
                t.clockwise ? MTLWindingClockwise : MTLWindingCounterClockwise;
            descriptor.tessellationPartitionMode =
                t.spacing == 2   ? MTLTessellationPartitionModeFractionalOdd
                : t.spacing == 3 ? MTLTessellationPartitionModeFractionalEven
                                 : MTLTessellationPartitionModeInteger;
        }
        descriptor.rasterSampleCount = desc.sample_count;
        descriptor.alphaToCoverageEnabled = desc.alpha_to_coverage;
        // A vertex shader that picks the render target layer or the viewport writes it per
        // primitive, and Metal then has to know which kind of primitive the pipeline draws.
        const std::string& passthrough_text =
            desc.geometry.has_value() ? desc.geometry->passthrough_msl : desc.vertex_msl;
        if (desc.vertex_msl.find("[[render_target_array_index]]") != std::string::npos ||
            desc.vertex_msl.find("[[viewport_array_index]]") != std::string::npos ||
            passthrough_text.find("[[render_target_array_index]]") != std::string::npos ||
            passthrough_text.find("[[viewport_array_index]]") != std::string::npos) {
            // What a geometry shader draws is what it emits, not what the pipeline takes in.
            const uint32_t drawn_kind =
                desc.geometry.has_value() && passthrough
                    ? (desc.geometry->raster_stream != 0 ? 0 : desc.geometry->output_kind) + 1
                    : desc.topology_type;
            switch (drawn_kind) {
            case 1:
                descriptor.inputPrimitiveTopology = MTLPrimitiveTopologyClassPoint;
                break;
            case 2:
                descriptor.inputPrimitiveTopology = MTLPrimitiveTopologyClassLine;
                break;
            default:
                descriptor.inputPrimitiveTopology = MTLPrimitiveTopologyClassTriangle;
                break;
            }
        }
        for (size_t i = 0; i < desc.color_formats.size(); ++i) {
            const MTLPixelFormat format = pixel_format(desc.color_formats[i]);
            if (format == MTLPixelFormatInvalid) {
                *error = "render target format is not supported";
                return nullptr;
            }
            descriptor.colorAttachments[i].pixelFormat = format;
            if (i < desc.blend.size()) {
                const backend::BlendTarget& blend = desc.blend[i];
                MTLRenderPipelineColorAttachmentDescriptor* attachment =
                    descriptor.colorAttachments[i];
                // D3D12 write mask bits are red, green, blue, alpha; Metal's run the other way.
                MTLColorWriteMask mask = MTLColorWriteMaskNone;
                mask |= (blend.write_mask & 1) != 0 ? MTLColorWriteMaskRed : 0;
                mask |= (blend.write_mask & 2) != 0 ? MTLColorWriteMaskGreen : 0;
                mask |= (blend.write_mask & 4) != 0 ? MTLColorWriteMaskBlue : 0;
                mask |= (blend.write_mask & 8) != 0 ? MTLColorWriteMaskAlpha : 0;
                attachment.writeMask = shaded ? mask : MTLColorWriteMaskNone;
                attachment.blendingEnabled = blend.enable;
                if (blend.enable) {
                    attachment.sourceRGBBlendFactor = blend_factor(blend.source_color, false);
                    attachment.destinationRGBBlendFactor =
                        blend_factor(blend.destination_color, false);
                    attachment.rgbBlendOperation = blend_operation(blend.color_op);
                    attachment.sourceAlphaBlendFactor = blend_factor(blend.source_alpha, true);
                    attachment.destinationAlphaBlendFactor =
                        blend_factor(blend.destination_alpha, true);
                    attachment.alphaBlendOperation = blend_operation(blend.alpha_op);
                }
            }
        }

        id<MTLDepthStencilState> depth_state = nil;
        if (desc.depth_format != 0) {
            const MTLPixelFormat depth_pixels = pixel_format(desc.depth_format);
            if (depth_pixels != MTLPixelFormatDepth32Float &&
                depth_pixels != MTLPixelFormatDepth16Unorm &&
                depth_pixels != MTLPixelFormatDepth32Float_Stencil8) {
                *error = "depth format is not supported";
                return nullptr;
            }
            descriptor.depthAttachmentPixelFormat = depth_pixels;
            if (depth_pixels == MTLPixelFormatDepth32Float_Stencil8) {
                descriptor.stencilAttachmentPixelFormat = depth_pixels;
            }
            MTLDepthStencilDescriptor* depth = [[MTLDepthStencilDescriptor alloc] init];
            depth.depthCompareFunction =
                desc.depth_test ? compare_function(desc.depth_function) : MTLCompareFunctionAlways;
            depth.depthWriteEnabled = desc.depth_test && desc.depth_write;
            if (desc.stencil_test) {
                depth.frontFaceStencil = stencil_descriptor(
                    desc.stencil_front, desc.stencil_read_mask, desc.stencil_write_mask);
                depth.backFaceStencil = stencil_descriptor(
                    desc.stencil_back, desc.stencil_back_read_mask, desc.stencil_back_write_mask);
            }
            depth_state = [device newDepthStencilStateWithDescriptor:depth];
        }

        NSError* failure = nil;
        id<MTLRenderPipelineState> state = nil;
        if (!desc.mesh) {
            state = [device newRenderPipelineStateWithDescriptor:descriptor error:&failure];
        } else if (@available(macOS 13.0, *)) {
            MTLMeshRenderPipelineDescriptor* meshed =
                [[MTLMeshRenderPipelineDescriptor alloc] init];
            meshed.meshFunction = vertex;
            if (!desc.object_msl.empty()) {
                id<MTLFunction> object = compile(device, desc.object_msl, desc.object_entry,
                                                 "amplification shader", error);
                if (object == nil) {
                    return nullptr;
                }
                meshed.objectFunction = object;
                meshed.payloadMemoryLength = 16384; // the most Direct3D 12 lets a payload be
                meshed.maxTotalThreadgroupsPerMeshGrid = 1024;
            }
            meshed.fragmentFunction = fragment;
            meshed.rasterSampleCount = descriptor.rasterSampleCount;
            meshed.alphaToCoverageEnabled = descriptor.alphaToCoverageEnabled;
            for (size_t i = 0; i < desc.color_formats.size(); ++i) {
                meshed.colorAttachments[i] = descriptor.colorAttachments[i];
            }
            meshed.depthAttachmentPixelFormat = descriptor.depthAttachmentPixelFormat;
            meshed.stencilAttachmentPixelFormat = descriptor.stencilAttachmentPixelFormat;
            state = [device newRenderPipelineStateWithMeshDescriptor:meshed
                                                             options:MTLPipelineOptionNone
                                                          reflection:nil
                                                               error:&failure];
        }
        if (state == nil) {
            *error =
                std::string("pipeline did not build: ") + [failure.localizedDescription UTF8String];
            return nullptr;
        }

        auto pipeline = std::make_shared<MetalPipeline>();
        pipeline->mesh = desc.mesh;
        pipeline->view_layers = desc.view_layers;
        pipeline->view_masking = desc.view_masking;
        pipeline->object = !desc.object_msl.empty();
        pipeline->object_threads =
            MTLSizeMake(desc.object_threads[0], desc.object_threads[1], desc.object_threads[2]);
        pipeline->object_heap = desc.object_heap;
        pipeline->object_views = desc.object_views;
        pipeline->mesh_threads =
            MTLSizeMake(desc.mesh_threads[0], desc.mesh_threads[1], desc.mesh_threads[2]);
        if (geometry) {
            const backend::GeometryStageDesc& g = *desc.geometry;
            // The vertex shader that captures: the pipeline's own, unless a separate one is given
            // because the pipeline's draws.
            id<MTLFunction> capture =
                g.capture_msl.empty()
                    ? compile(device, desc.vertex_msl, desc.vertex_entry, "vertex shader", error)
                    : compile(device, g.capture_msl, g.capture_entry, "vertex shader", error);
            if (capture == nil) {
                return nullptr;
            }
            MTLRenderPipelineDescriptor* capturing = [descriptor copy];
            capturing.vertexFunction = capture;
            // The capture draws points, whatever the pipeline draws in the end.
            capturing.inputPrimitiveTopology = MTLPrimitiveTopologyClassUnspecified;
            capturing.fragmentFunction = nil;
            capturing.vertexDescriptor = layout;
            capturing.rasterizationEnabled = NO;
            failure = nil;
            auto made = std::make_shared<MetalGeometry>();
            made->capture = [device newRenderPipelineStateWithDescriptor:capturing error:&failure];
            if (made->capture == nil) {
                *error = std::string("the vertex shader's capture pipeline did not build: ") +
                         [failure.localizedDescription UTF8String];
                return nullptr;
            }
            // The geometry shader, as a kernel; a pipeline that only streams out has none.
            if (!g.kernel_msl.empty()) {
                id<MTLFunction> kernel =
                    compile(device, g.kernel_msl, g.kernel_entry, "geometry shader", error);
                failure = nil;
                made->kernel = kernel == nil
                                   ? nil
                                   : [device newComputePipelineStateWithFunction:kernel
                                                                           error:&failure];
                if (made->kernel == nil) {
                    if (kernel != nil) {
                        *error = std::string("the geometry shader's pipeline did not build: ") +
                                 [failure.localizedDescription UTF8String];
                    }
                    return nullptr;
                }
            }
            // The kernels that write the stream output buffers.
            if (g.stream_output.has_value()) {
                const std::string source = shader::stream_output_source();
                const auto kernel_for = [&](const char* entry) -> id<MTLComputePipelineState> {
                    id<MTLFunction> function =
                        compile(device, source, entry, "stream output shader", error);
                    NSError* problem = nil;
                    return function == nil ? nil
                                           : [device newComputePipelineStateWithFunction:function
                                                                                   error:&problem];
                };
                made->so_main = kernel_for(shader::kStreamOutputEntry);
                made->so_finish = kernel_for(shader::kStreamOutputFinishEntry);
                made->so_gs = kernel_for(shader::kStreamOutputGeometryEntry);
                made->so_points = kernel_for(shader::kStreamOutputPointsEntry);
                if (made->so_main == nil || made->so_finish == nil || made->so_gs == nil ||
                    made->so_points == nil) {
                    if (error->empty()) {
                        *error = "the stream output kernels did not build";
                    }
                    return nullptr;
                }
            }
            made->stream_output = g.stream_output;
            made->views = g.views;
            made->heap = g.heap;
            made->capture_words = g.capture_words;
            made->input_vertices = g.input_vertices;
            made->output_kind = g.output_kind;
            made->raster_stream = g.raster_stream;
            made->conservative = g.conservative;
            made->max_vertices = g.max_vertices;
            made->max_primitives = g.max_primitives;
            made->record_words = g.record_words;
            made->invocations = g.invocations;
            std::copy(std::begin(g.stream_words), std::end(g.stream_words), made->stream_words);
            made->capture_descriptor = capturing;
            pipeline->geometry = std::move(made);
        }
        if (desc.tessellation.has_value()) {
            const backend::TessellationDesc& t = *desc.tessellation;
            id<MTLFunction> vertex_kernel =
                compile(device, t.vertex_msl, t.vertex_entry, "vertex shader", error);
            id<MTLFunction> hull_kernel =
                vertex_kernel == nil
                    ? nil
                    : compile(device, t.hull_msl, t.hull_entry, "hull shader", error);
            if (hull_kernel == nil) {
                return nullptr;
            }
            failure = nil;
            auto made = std::make_shared<MetalTessellation>();
            made->hull = [device newComputePipelineStateWithFunction:hull_kernel error:&failure];
            if (made->hull == nil) {
                *error = std::string("the hull shader's pipeline did not build: ") +
                         [failure.localizedDescription UTF8String];
                return nullptr;
            }
            made->vertex_function = vertex_kernel;
            made->attributes = desc.attributes;
            made->bindings = desc.bindings;
            made->vertex_bytes = t.vertex_bytes;
            made->point_bytes = t.point_bytes;
            made->patch_bytes = t.patch_bytes;
            made->output_points = t.output_points;
            made->domain = t.domain;
            made->spacing = t.spacing;
            made->clockwise = t.clockwise;
            made->point_mode = t.point_mode;
            made->emulated = !t.passthrough_msl.empty();
            if (!t.capture_msl.empty()) {
                id<MTLFunction> capture =
                    compile(device, t.capture_msl, t.capture_entry, "domain shader", error);
                failure = nil;
                made->capture = capture == nil
                                    ? nil
                                    : [device newComputePipelineStateWithFunction:capture
                                                                            error:&failure];
                if (made->capture == nil) {
                    if (capture != nil) {
                        *error = std::string("the domain shader's kernel did not build: ") +
                                 [failure.localizedDescription UTF8String];
                    }
                    return nullptr;
                }
                made->capture_words = t.capture_words;
                if (t.stream_output.has_value()) {
                    const std::string source = shader::stream_output_source();
                    const auto kernel_for = [&](const char* entry) -> id<MTLComputePipelineState> {
                        id<MTLFunction> function =
                            compile(device, source, entry, "stream output shader", error);
                        NSError* problem = nil;
                        return function == nil
                                   ? nil
                                   : [device newComputePipelineStateWithFunction:function
                                                                           error:&problem];
                    };
                    made->so_main = kernel_for(shader::kStreamOutputEntry);
                    made->so_finish = kernel_for(shader::kStreamOutputFinishEntry);
                    if (made->so_main == nil || made->so_finish == nil) {
                        if (error->empty()) {
                            *error = "the stream output kernels did not build";
                        }
                        return nullptr;
                    }
                    made->stream_output = t.stream_output;
                }
                made->table.assign(shader::kDomainTableWords, 0);
                for (const backend::TessValue& value : t.point_values) {
                    made->table[value.location] = value.offset / 4;
                }
                for (const backend::TessValue& value : t.patch_values) {
                    made->table[shader::kDomainTableLocations + value.location] = value.offset / 4;
                }
            }
            // A patch is made by as many threads as it has control points, and they have to share
            // a group, so the group is a whole number of patches.
            const NSUInteger fit = made->hull.maxTotalThreadsPerThreadgroup / t.output_points;
            made->hull_group =
                std::max<NSUInteger>(1, std::min<NSUInteger>(fit, 64 / t.output_points)) *
                t.output_points;
            pipeline->tessellation = std::move(made);
        }
        pipeline->descriptor = desc.mesh ? nil : descriptor;
        pipeline->device = device;
        pipeline->state = state;
        pipeline->depth_state = depth_state;
        pipeline->constant_bytes = desc.constant_bytes;
        pipeline->vertex_views = desc.vertex_views;
        pipeline->fragment_views = desc.fragment_views;
        pipeline->samplers = desc.samplers;
        pipeline->vertex_heap = desc.vertex_heap;
        pipeline->fragment_heap = desc.fragment_heap;
        pipeline->cull = desc.cull_mode == 2   ? MTLCullModeFront
                         : desc.cull_mode == 3 ? MTLCullModeBack
                                               : MTLCullModeNone;
        pipeline->winding =
            desc.front_counter_clockwise ? MTLWindingCounterClockwise : MTLWindingClockwise;
        pipeline->fill = desc.wireframe ? MTLTriangleFillModeLines : MTLTriangleFillModeFill;
        pipeline->depth_bias = desc.depth_bias;
        pipeline->depth_bias_slope = desc.depth_bias_slope;
        pipeline->depth_bias_clamp = desc.depth_bias_clamp;
        pipeline->depth_clip = desc.depth_clip ? MTLDepthClipModeClip : MTLDepthClipModeClamp;
        return pipeline;
    }
}

std::shared_ptr<backend::GpuPipeline>
make_compute_pipeline(id<MTLDevice> device, const backend::ComputePipelineDesc& desc,
                      std::string* error) {
    @autoreleasepool {
        id<MTLFunction> function = compile(device, desc.msl, desc.entry, "compute shader", error);
        if (function == nil) {
            return nullptr;
        }
        NSError* failure = nil;
        id<MTLComputePipelineState> state = [device newComputePipelineStateWithFunction:function
                                                                                  error:&failure];
        if (state == nil) {
            *error = std::string("compute pipeline did not build: ") +
                     [failure.localizedDescription UTF8String];
            return nullptr;
        }
        const NSUInteger total = NSUInteger{desc.threads[0]} * desc.threads[1] * desc.threads[2];
        if (total > state.maxTotalThreadsPerThreadgroup) {
            *error = "the thread group is larger than this GPU allows";
            return nullptr;
        }
        auto pipeline = std::make_shared<MetalComputePipeline>();
        pipeline->state = state;
        pipeline->threads = MTLSizeMake(desc.threads[0], desc.threads[1], desc.threads[2]);
        pipeline->counters = desc.counters;
        pipeline->views = desc.views;
        pipeline->constant_bytes = desc.constant_bytes;
        pipeline->samplers = desc.samplers;
        pipeline->heap = desc.heap;
        pipeline->uav_loads = desc.uav_loads;
        pipeline->device = device;
        pipeline->entry = desc.entry;
        pipeline->repack = desc.repack;
        return pipeline;
    }
}

id<MTLRenderPipelineState> MetalPipeline::state_for(bool capture, bool has_depth) {
    id<MTLRenderPipelineState> normal = capture ? geometry->capture : state;
    if (has_depth || (descriptor.depthAttachmentPixelFormat == MTLPixelFormatInvalid &&
                      descriptor.stencilAttachmentPixelFormat == MTLPixelFormatInvalid)) {
        return normal;
    }
    @autoreleasepool {
        const std::lock_guard<std::mutex> lock(mutex_);
        __strong id<MTLRenderPipelineState>& made =
            capture ? capture_without_depth_ : final_without_depth_;
        if (made == nil) {
            MTLRenderPipelineDescriptor* plain =
                [(capture ? geometry->capture_descriptor : descriptor) copy];
            plain.depthAttachmentPixelFormat = MTLPixelFormatInvalid;
            plain.stencilAttachmentPixelFormat = MTLPixelFormatInvalid;
            NSError* failure = nil;
            made = [device newRenderPipelineStateWithDescriptor:plain error:&failure];
            if (made == nil) {
                me::log(std::string("a pipeline without a depth target did not build: ") +
                        [failure.localizedDescription UTF8String]);
                made = normal; // fails at the draw, as before
            }
        }
        return made;
    }
}

id<MTLComputePipelineState> MetalPipeline::tess_vertex_state(uint32_t index_type,
                                                             const std::vector<uint32_t>& strides) {
    @autoreleasepool {
        const std::lock_guard<std::mutex> lock(mutex_);
        std::vector<uint32_t> key =
            strides; // the strides, in the order of the bindings, then the index type
        key.push_back(index_type);
        const auto found = tessellation->vertex_states.find(key);
        if (found != tessellation->vertex_states.end() && found->second != nil) {
            return found->second;
        }
        id<MTLComputePipelineState> made = nil;
        MTLStageInputOutputDescriptor* stage_in =
            [MTLStageInputOutputDescriptor stageInputOutputDescriptor];
        for (const auto& attribute : tessellation->attributes) {
            const MTLVertexFormat format = vertex_format(attribute.format);
            stage_in.attributes[attribute.location].format =
                static_cast<MTLAttributeFormat>(format);
            stage_in.attributes[attribute.location].offset = attribute.offset;
            stage_in.attributes[attribute.location].bufferIndex = attribute.slot;
        }
        for (size_t i = 0; i < tessellation->bindings.size(); ++i) {
            const auto& binding = tessellation->bindings[i];
            // Vertices step along the grid's x axis, instances along its y axis.
            stage_in.layouts[binding.slot].stride = std::max<uint32_t>(strides[i], 1);
            stage_in.layouts[binding.slot].stepFunction =
                binding.per_instance ? MTLStepFunctionThreadPositionInGridY
                : index_type != 0    ? MTLStepFunctionThreadPositionInGridXIndexed
                                     : MTLStepFunctionThreadPositionInGridX;
            stage_in.layouts[binding.slot].stepRate =
                binding.per_instance && binding.step_rate > 0 ? binding.step_rate : 1;
        }
        stage_in.indexType = index_type == 1   ? MTLIndexTypeUInt16
                             : index_type == 2 ? MTLIndexTypeUInt32
                                               : MTLIndexTypeUInt16;
        stage_in.indexBufferIndex = kTessIndexBuffer;
        MTLComputePipelineDescriptor* compute = [[MTLComputePipelineDescriptor alloc] init];
        compute.computeFunction = tessellation->vertex_function;
        compute.stageInputDescriptor = stage_in;
        NSError* failure = nil;
        made = [device newComputePipelineStateWithDescriptor:compute
                                                     options:MTLPipelineOptionNone
                                                  reflection:nil
                                                       error:&failure];
        if (made == nil) {
            me::log(std::string("the vertex shader of a tessellated draw did not build: ") +
                    [failure.localizedDescription UTF8String]);
        } else {
            tessellation->vertex_states[key] = made;
        }
        return made;
    }
}

id<MTLComputePipelineState> MetalComputePipeline::packed_state(uint32_t packed) {
    @autoreleasepool {
        const std::lock_guard<std::mutex> lock(mutex_);
        const auto found = packed_.find(packed);
        if (found != packed_.end()) {
            return found->second;
        }
        std::string msl;
        std::string error;
        id<MTLComputePipelineState> built = nil;
        if (repack && repack(packed, &msl, &error)) {
            id<MTLFunction> function = compile(device, msl, entry, "compute shader", &error);
            if (function != nil) {
                NSError* failure = nil;
                built = [device newComputePipelineStateWithFunction:function error:&failure];
                if (built == nil) {
                    error = [failure.localizedDescription UTF8String];
                }
            }
        }
        if (built == nil) {
            me::log("a shader that loads from an R11G11B10 view did not build: " + error);
        }
        // A failure is remembered too, so it is reported once.
        packed_[packed] = built;
        return built;
    }
}

} // namespace me::metal
