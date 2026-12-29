#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <directx/dxgiformat.h>
#include <mutex>
#include <tuple>

#include "core/backend.h"
#include "core/log.h"
#include "metal/accel.h"
#include "metal/metal_types.h"

namespace me::backend {
namespace {

class MetalDevice final : public GpuDevice {
public:
    explicit MetalDevice(id<MTLDevice> device) : device_(device) {}

    std::string name() const override {
        @autoreleasepool {
            return std::string([device_.name UTF8String]);
        }
    }
    bool supports_sample_count(uint32_t format, uint32_t sample_count) override {
        @autoreleasepool {
            const MTLPixelFormat pixels = metal::pixel_format(format);
            return pixels != MTLPixelFormatInvalid &&
                   [device_ supportsTextureSampleCount:sample_count];
        }
    }
    uint32_t read_write_tier() const override {
        return static_cast<uint32_t>(device_.readWriteTextureSupport);
    }
    bool supports_raytracing() const override {
        return metal::accel_supported(device_);
    }
    bool accel_sizes(const backend::AccelBuildDesc& desc, backend::AccelSizes* out) override {
        std::string error;
        if (!metal::accel_sizes(device_, desc, out, &error)) {
            me::log("acceleration structure sizes: " + error);
            return false;
        }
        return true;
    }
    bool supports_raster_order() const override {
        return device_.rasterOrderGroupsSupported;
    }
    uint64_t registry_id() const override {
        return device_.registryID;
    }
    uint64_t recommended_max_working_set() const override {
        return device_.recommendedMaxWorkingSetSize;
    }
    uint64_t current_allocated_size() const override {
        return device_.currentAllocatedSize;
    }
    bool low_power() const override {
        return device_.isLowPower;
    }
    uint32_t removed_reason() const override {
        return removed_->load();
    }

    std::unique_ptr<GpuQueue> create_queue() override {
        @autoreleasepool {
            return std::make_unique<metal::MetalQueue>(device_, removed_);
        }
    }
    std::shared_ptr<GpuFence> create_fence(uint64_t initial_value) override {
        @autoreleasepool {
            return std::make_shared<metal::MetalFence>(device_, initial_value);
        }
    }
    std::shared_ptr<GpuBuffer> create_buffer(uint64_t size) override {
        @autoreleasepool {
            id<MTLBuffer> buffer = [device_ newBufferWithLength:size
                                                        options:MTLResourceStorageModeShared];
            return buffer == nil ? nullptr : std::make_shared<metal::MetalBuffer>(buffer);
        }
    }
    std::shared_ptr<GpuDescriptorSnapshot>
    create_descriptor_snapshot(std::vector<HeapEntry> entries) override {
        return std::make_shared<metal::MetalDescriptorSnapshot>(device_, std::move(entries));
    }
    std::shared_ptr<GpuSampler> create_sampler(const SamplerDesc& desc) override {
        @autoreleasepool {
            static const MTLSamplerAddressMode kAddress[] = {
                MTLSamplerAddressModeRepeat, MTLSamplerAddressModeMirrorRepeat,
                MTLSamplerAddressModeClampToEdge, MTLSamplerAddressModeClampToBorderColor,
                MTLSamplerAddressModeMirrorClampToEdge};
            for (const uint32_t mode : desc.address) {
                if (mode < 1 || mode > 5) {
                    return nullptr;
                }
            }
            if (desc.compare && (desc.compare_function < 1 || desc.compare_function > 8)) {
                return nullptr;
            }
            // Metal asserts on a sampler that asks for what the GPU lacks. Some GPUs other than
            // Apple silicon have no mirrored clamp to the edge and no transparent black border.
            if (![device_ supportsFamily:MTLGPUFamilyApple7]) {
                bool border = false;
                for (const uint32_t mode : desc.address) {
                    border = border || mode == 4;
                    if (mode == 5) {
                        me::log("a sampler mirrors and clamps to the edge, which this GPU does not "
                                "have: it is refused");
                        return nullptr;
                    }
                }
                if (border && desc.border == 0) {
                    me::log("a sampler clamps to a transparent black border, which this GPU does "
                            "not have: it is refused");
                    return nullptr;
                }
            }
            MTLSamplerDescriptor* descriptor = [[MTLSamplerDescriptor alloc] init];
            descriptor.minFilter =
                desc.min_linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
            descriptor.magFilter =
                desc.mag_linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
            descriptor.mipFilter =
                desc.mip_linear ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNearest;
            descriptor.sAddressMode = kAddress[desc.address[0] - 1];
            descriptor.tAddressMode = kAddress[desc.address[1] - 1];
            descriptor.rAddressMode = kAddress[desc.address[2] - 1];
            descriptor.lodMinClamp = desc.min_lod;
            descriptor.lodMaxClamp = desc.max_lod;
            if (desc.anisotropic) {
                descriptor.maxAnisotropy = MIN(MAX(desc.max_anisotropy, 1u), 16u);
            }
            if (desc.compare) {
                descriptor.compareFunction =
                    static_cast<MTLCompareFunction>(desc.compare_function - 1);
            }
            descriptor.supportArgumentBuffers = YES; // a shader may read it from a descriptor heap
            if (desc.lod_bias != 0.0f) {
                bool applied = false;
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 260000
                if (@available(macOS 26.0, *)) {
                    descriptor.lodBias = desc.lod_bias;
                    applied = true;
                }
#endif
                if (!applied) {
                    me::log("a sampler asks for a LOD bias, which takes macOS 26: it has none");
                }
            }
            if (desc.reduction != 0) {
                bool applied = false;
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 260000
                // Metal asserts on a sampler that asks for it on a GPU that has none: Apple 10, the
                // family of the M5 and the A19, and later.
                if (@available(macOS 26.0, *)) {
                    if ([device_ supportsFamily:MTLGPUFamilyApple10]) {
                        descriptor.reductionMode = desc.reduction == 1
                                                       ? MTLSamplerReductionModeMinimum
                                                       : MTLSamplerReductionModeMaximum;
                        applied = true;
                    }
                }
#endif
                if (!applied) {
                    me::log("a sampler takes the least or greatest of the texels, which takes "
                            "macOS 26 and a GPU of the Apple 10 family: it is refused");
                    return nullptr;
                }
            }
            descriptor.borderColor = desc.border == 2   ? MTLSamplerBorderColorOpaqueWhite
                                     : desc.border == 1 ? MTLSamplerBorderColorOpaqueBlack
                                                        : MTLSamplerBorderColorTransparentBlack;
            id<MTLSamplerState> state = [device_ newSamplerStateWithDescriptor:descriptor];
            return state == nil ? nullptr : std::make_shared<metal::MetalSampler>(state);
        }
    }
    static MTLTextureDescriptor* texture_descriptor(const TextureDesc& texture) {
        const MTLPixelFormat format = metal::pixel_format(texture.format);
        if (format == MTLPixelFormatInvalid) {
            return nil;
        }
        MTLTextureDescriptor* descriptor =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                               width:texture.width
                                                              height:texture.height
                                                           mipmapped:NO];
        descriptor.mipmapLevelCount = texture.mip_levels;
        if (texture.kind == 2) {
            descriptor.textureType = MTLTextureType3D;
            descriptor.depth = texture.depth;
        } else if (texture.kind == 1) {
            descriptor.textureType =
                texture.array_layers > 1 ? MTLTextureType1DArray : MTLTextureType1D;
            descriptor.height = 1;
            if (texture.array_layers > 1) {
                descriptor.arrayLength = texture.array_layers;
            }
        } else if (texture.array_layers > 1) {
            descriptor.textureType = MTLTextureType2DArray;
            descriptor.arrayLength = texture.array_layers;
        }
        descriptor.usage =
            MTLTextureUsageShaderRead | (texture.render_target ? MTLTextureUsageRenderTarget : 0) |
            (texture.shader_write ? MTLTextureUsageShaderWrite : 0) |
            // Shaders load from R11G11B10 through an R32_UINT view.
            (texture.reinterpret ||
                     (texture.shader_write && texture.format == DXGI_FORMAT_R11G11B10_FLOAT)
                 ? MTLTextureUsagePixelFormatView
                 : 0);
        if (texture.sample_count > 1) {
            descriptor.textureType = texture.array_layers > 1 ? MTLTextureType2DMultisampleArray
                                                              : MTLTextureType2DMultisample;
            descriptor.arrayLength = std::max<uint32_t>(texture.array_layers, 1);
            descriptor.sampleCount = texture.sample_count;
            descriptor.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        }
        descriptor.storageMode = MTLStorageModePrivate;
        return descriptor;
    }
    std::shared_ptr<GpuTexture> create_texture(const TextureDesc& texture) override {
        @autoreleasepool {
            MTLTextureDescriptor* descriptor = texture_descriptor(texture);
            if (descriptor == nil) {
                return nullptr;
            }
            id<MTLTexture> created = [device_ newTextureWithDescriptor:descriptor];
            return created == nil ? nullptr : std::make_shared<metal::MetalTexture>(created);
        }
    }
    std::vector<DisplayInfo> displays() const override {
        @autoreleasepool {
            std::vector<DisplayInfo> out;
            CGDirectDisplayID ids[16];
            uint32_t count = 0;
            if (CGGetActiveDisplayList(16, ids, &count) != kCGErrorSuccess) {
                return out;
            }
            for (uint32_t i = 0; i < count; ++i) {
                const CGRect bounds = CGDisplayBounds(ids[i]);
                DisplayInfo info;
                info.name = "\\\\.\\DISPLAY" + std::to_string(i + 1);
                info.x = static_cast<int>(bounds.origin.x);
                info.y = static_cast<int>(bounds.origin.y);
                info.width = static_cast<int>(bounds.size.width);
                info.height = static_cast<int>(bounds.size.height);
                CFArrayRef modes = CGDisplayCopyAllDisplayModes(ids[i], nullptr);
                for (CFIndex m = 0; modes != nullptr && m < CFArrayGetCount(modes); ++m) {
                    auto mode = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, m);
                    double refresh = CGDisplayModeGetRefreshRate(mode);
                    if (refresh <= 0) { // built-in panels report none
                        refresh = 60;
                    }
                    const DisplayMode found{
                        static_cast<uint32_t>(CGDisplayModeGetPixelWidth(mode)),
                        static_cast<uint32_t>(CGDisplayModeGetPixelHeight(mode)),
                        static_cast<uint32_t>(refresh * 1000)};
                    if (std::none_of(info.modes.begin(), info.modes.end(), [&](const auto& have) {
                            return have.width == found.width && have.height == found.height &&
                                   have.refresh_millihertz == found.refresh_millihertz;
                        })) {
                        info.modes.push_back(found);
                    }
                }
                if (modes != nullptr) {
                    CFRelease(modes);
                }
                std::sort(info.modes.begin(), info.modes.end(), [](const auto& a, const auto& b) {
                    return std::tie(a.width, a.height, a.refresh_millihertz) <
                           std::tie(b.width, b.height, b.refresh_millihertz);
                });
                out.push_back(std::move(info));
            }
            return out;
        }
    }
    bool supports_mesh_shaders() const override {
        if (@available(macOS 13.0, *)) {
            return [device_ supportsFamily:MTLGPUFamilyMetal3];
        }
        return false;
    }
    bool supports_sparse_textures() const override {
        if (@available(macOS 15.0, *)) {
#if TARGET_CPU_ARM64
            return [device_ supportsFamily:MTLGPUFamilyApple6];
#else
            return [device_ supportsFamily:MTLGPUFamilyApple6] ||
                   [device_ supportsFamily:MTLGPUFamilyMac2];
#endif
        }
        return false;
    }
    // Sparse textures live in a heap of their own whose pages are 64 KiB, the size of a Direct3D 12
    // tile. The heap is as big as the whole texture could need.
    std::shared_ptr<GpuTexture> create_sparse_texture(const TextureDesc& texture) override {
        @autoreleasepool {
            if (!supports_sparse_textures()) {
                return nullptr;
            }
            if (@available(macOS 15.0, *)) {
                MTLTextureDescriptor* descriptor = texture_descriptor(texture);
                if (descriptor == nil || texture.array_layers != 1 || texture.sample_count != 1 ||
                    texture.render_target ||
                    (descriptor.textureType != MTLTextureType2D &&
                     descriptor.textureType != MTLTextureType3D)) {
                    return nullptr;
                }
                descriptor.hazardTrackingMode = MTLHazardTrackingModeUntracked;
                const MTLSize tile = [device_ sparseTileSizeWithTextureType:descriptor.textureType
                                                                pixelFormat:descriptor.pixelFormat
                                                                sampleCount:1
                                                             sparsePageSize:MTLSparsePageSize64];
                if (tile.width == 0) {
                    return nullptr;
                }
                const MTLSizeAndAlign need =
                    [device_ heapTextureSizeAndAlignWithDescriptor:descriptor];
                MTLHeapDescriptor* heap_descriptor = [MTLHeapDescriptor new];
                heap_descriptor.type = MTLHeapTypeSparse;
                heap_descriptor.storageMode = MTLStorageModePrivate;
                heap_descriptor.hazardTrackingMode = MTLHazardTrackingModeUntracked;
                heap_descriptor.sparsePageSize = MTLSparsePageSize64;
                heap_descriptor.size = (need.size + 65535) / 65536 * 65536;
                id<MTLHeap> heap = [device_ newHeapWithDescriptor:heap_descriptor];
                if (heap == nil) {
                    return nullptr;
                }
                id<MTLTexture> created = [heap newTextureWithDescriptor:descriptor];
                if (created == nil) {
                    return nullptr;
                }
                backend::SparseLayout layout{
                    static_cast<uint32_t>(tile.width), static_cast<uint32_t>(tile.height),
                    static_cast<uint32_t>(tile.depth),
                    static_cast<uint32_t>(created.firstMipmapInTail), created.tailSizeInBytes};
                return std::make_shared<metal::MetalTexture>(created, heap, layout);
            }
            return nullptr;
        }
    }
    std::shared_ptr<GpuHeap> create_heap(uint64_t size) override {
        @autoreleasepool {
            return std::make_shared<metal::MetalHeap>(size);
        }
    }
    id<MTLHeap> make_heap(uint64_t size, MTLStorageMode storage) {
        MTLHeapDescriptor* descriptor = [MTLHeapDescriptor new];
        descriptor.type = MTLHeapTypePlacement;
        descriptor.storageMode = storage;
        descriptor.hazardTrackingMode = MTLHazardTrackingModeTracked;
        descriptor.size = size;
        return [device_ newHeapWithDescriptor:descriptor];
    }
    std::shared_ptr<GpuBuffer> create_placed_buffer(GpuHeap& heap, uint64_t offset,
                                                    uint64_t size) override {
        @autoreleasepool {
            auto& metal_heap = static_cast<metal::MetalHeap&>(heap);
            std::lock_guard lock(metal_heap.mutex);
            if (metal_heap.buffers == nil) {
                metal_heap.buffers = make_heap(metal_heap.bytes, MTLStorageModeShared);
            }
            id<MTLBuffer> buffer =
                [metal_heap.buffers newBufferWithLength:size
                                                options:MTLResourceStorageModeShared |
                                                        MTLResourceHazardTrackingModeTracked
                                                 offset:offset];
            return buffer == nil ? nullptr : std::make_shared<metal::MetalBuffer>(buffer);
        }
    }
    std::shared_ptr<GpuTexture> create_placed_texture(GpuHeap& heap, uint64_t offset,
                                                      const TextureDesc& texture) override {
        @autoreleasepool {
            MTLTextureDescriptor* descriptor = texture_descriptor(texture);
            if (descriptor == nil) {
                return nullptr;
            }
            descriptor.hazardTrackingMode = MTLHazardTrackingModeTracked;
            auto& metal_heap = static_cast<metal::MetalHeap&>(heap);
            std::lock_guard lock(metal_heap.mutex);
            if (metal_heap.textures == nil) {
                metal_heap.textures = make_heap(metal_heap.bytes, MTLStorageModePrivate);
            }
            id<MTLTexture> created = [metal_heap.textures newTextureWithDescriptor:descriptor
                                                                            offset:offset];
            return created == nil ? nullptr : std::make_shared<metal::MetalTexture>(created);
        }
    }
    uint64_t texture_size(const TextureDesc& texture) override {
        @autoreleasepool {
            MTLTextureDescriptor* descriptor = texture_descriptor(texture);
            return descriptor == nil
                       ? 0
                       : [device_ heapTextureSizeAndAlignWithDescriptor:descriptor].size;
        }
    }
    std::shared_ptr<GpuPipeline> create_render_pipeline(const RenderPipelineDesc& desc,
                                                        std::string* error) override {
        return metal::make_pipeline(device_, desc, error);
    }
    std::shared_ptr<GpuPipeline> create_compute_pipeline(const ComputePipelineDesc& desc,
                                                         std::string* error) override {
        return metal::make_compute_pipeline(device_, desc, error);
    }
    std::unique_ptr<GpuSwapChain> create_swapchain(const SwapChainDesc& desc) override {
        @autoreleasepool {
            return metal::make_swapchain(device_, desc);
        }
    }

private:
    id<MTLDevice> device_;
    std::shared_ptr<std::atomic<uint32_t>> removed_ = std::make_shared<std::atomic<uint32_t>>(0);
};

} // namespace

} // namespace me::backend

namespace me::metal {
namespace {
std::atomic<bool> g_metal_used{false};
} // namespace

void note_metal_used() {
    g_metal_used = true;
}
bool metal_used() {
    return g_metal_used.load();
}
} // namespace me::metal

namespace me::backend {

bool enable_validation() {
    // Metal reads MTL_DEBUG_LAYER when it makes its first device.
    if (me::metal::metal_used()) {
        return false;
    }
    return setenv("MTL_DEBUG_LAYER", "1", 1) == 0;
}

std::vector<std::shared_ptr<GpuDevice>> enumerate_devices() {
    me::metal::note_metal_used();
    @autoreleasepool {
        std::vector<std::shared_ptr<GpuDevice>> devices;
        id<MTLDevice> primary = MTLCreateSystemDefaultDevice();
        if (primary == nil) {
            return devices;
        }
        // This library is made for Apple silicon on macOS 14 or later. Other GPUs and older systems
        // are listed all the same, since some programs run on them, but a program is told once what
        // it is getting into.
        static std::once_flag warned;
        std::call_once(warned, [&] {
            NSOperatingSystemVersion floor_version;
            floor_version.majorVersion = 14;
            floor_version.minorVersion = 0;
            floor_version.patchVersion = 0;
            const bool supported_os =
                [[NSProcessInfo processInfo] isOperatingSystemAtLeastVersion:floor_version];
            if (!supported_os) {
                me::log("this macOS is older than 14, which this library needs; some features will "
                        "not work");
            }
            if (![primary supportsFamily:MTLGPUFamilyApple7]) {
                me::log("the GPU is not an Apple silicon GPU; this library is made for Apple "
                        "silicon and some features will not work");
            }
        });
        devices.push_back(std::make_shared<MetalDevice>(primary));
        for (id<MTLDevice> other in MTLCopyAllDevices()) {
            if (other.registryID != primary.registryID) {
                devices.push_back(std::make_shared<MetalDevice>(other));
            }
        }
        return devices;
    }
}

} // namespace me::backend
