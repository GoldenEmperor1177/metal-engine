#include <algorithm>
#include <cstring>

#include "core/format.h"
#include "core/log.h"
#include "metal/metal_types.h"

namespace me::metal {

id<MTLTexture> make_texture_view(id<MTLTexture> texture, uint32_t format, uint32_t first_mip,
                                 uint32_t mip_count, uint32_t first_layer, uint32_t layer_count,
                                 uint32_t dimension, uint32_t swizzle) {
    static const MTLTextureType kTypes[] = {MTLTextureType2D,
                                            MTLTextureType2DArray,
                                            MTLTextureTypeCube,
                                            MTLTextureTypeCubeArray,
                                            MTLTextureType2DMultisample,
                                            MTLTextureType2D,
                                            MTLTextureType1D,
                                            MTLTextureType1DArray,
                                            MTLTextureType3D,
                                            MTLTextureType2DMultisampleArray};
    const MTLTextureType type = kTypes[dimension < 10 && dimension != 5 ? dimension : 0];
    const bool plain_channels = (swizzle & 0xFFF) == 0x688;
    const bool whole = plain_channels && format == 0 && first_mip == 0 &&
                       mip_count == texture.mipmapLevelCount && texture.textureType == type &&
                       first_layer == 0 &&
                       layer_count == std::max<NSUInteger>(texture.arrayLength, 1);
    if (whole) {
        return texture;
    }
    const MTLPixelFormat pixels = format == 0 ? texture.pixelFormat : pixel_format(format);
    // D3D12 sources 0 to 3 are red to alpha, 4 is zero and 5 is one.
    static const MTLTextureSwizzle kSources[] = {MTLTextureSwizzleRed,  MTLTextureSwizzleGreen,
                                                 MTLTextureSwizzleBlue, MTLTextureSwizzleAlpha,
                                                 MTLTextureSwizzleZero, MTLTextureSwizzleOne};
    const auto source = [&](int channel) {
        const uint32_t value = (swizzle >> (3 * channel)) & 7;
        return kSources[value < 6 ? value : channel];
    };
    return [texture newTextureViewWithPixelFormat:pixels
                                      textureType:type
                                           levels:NSMakeRange(first_mip, mip_count)
                                           slices:NSMakeRange(first_layer, layer_count)
                                          swizzle:MTLTextureSwizzleChannelsMake(
                                                      source(0), source(1), source(2), source(3))];
}

id<MTLTexture> make_typed_buffer_view(id<MTLBuffer> buffer, uint32_t dxgi_format, uint64_t offset,
                                      uint64_t size) {
    const MTLPixelFormat format = pixel_format(dxgi_format);
    me::FormatInfo info;
    if (format == MTLPixelFormatInvalid || !me::format_info(dxgi_format, &info)) {
        me::log("a typed buffer view was not bound: format " + std::to_string(dxgi_format) +
                " has no Metal texel format");
        return nil;
    }
    const NSUInteger stride = info.bytes_per_block;
    const NSUInteger alignment = [buffer.device minimumLinearTextureAlignmentForPixelFormat:format];
    const NSUInteger texels = size / stride;
    if (alignment == 0 || offset % alignment != 0 || texels == 0 ||
        texels > buffer.device.maxBufferLength / stride) {
        me::log("a typed buffer view was not bound: its offset is not a multiple of " +
                std::to_string(alignment) + " bytes, or it holds no texels");
        return nil;
    }
    MTLTextureDescriptor* descriptor =
        [MTLTextureDescriptor textureBufferDescriptorWithPixelFormat:format
                                                               width:texels
                                                     resourceOptions:MTLResourceStorageModeShared
                                                               usage:MTLTextureUsageShaderRead |
                                                                     MTLTextureUsageShaderWrite];
    return [buffer newTextureWithDescriptor:descriptor offset:offset bytesPerRow:size];
}

const MetalDescriptorSnapshot::Array&
MetalDescriptorSnapshot::array(const backend::HeapArraySpec& spec) {
    using Kind = backend::HeapEntry::Kind;
    const std::lock_guard<std::mutex> lock(mutex_);
    const bool textures = spec.kind == backend::HeapArraySpec::Kind::Texture ||
                          spec.kind == backend::HeapArraySpec::Kind::WritableTexture;
    const std::pair<uint32_t, uint32_t> key{static_cast<uint32_t>(spec.kind),
                                            textures ? spec.dimension : 0};
    const auto found = built_.find(key);
    if (found != built_.end()) {
        return found->second;
    }
    @autoreleasepool {
        Array array;
        // One more than the slots, so an empty heap still has a buffer to bind.
        const NSUInteger bytes = (entries_.size() + 1) * 8;
        array.buffer = [device_ newBufferWithLength:bytes options:MTLResourceStorageModeShared];
        auto* out = static_cast<uint8_t*>(array.buffer.contents);
        std::memset(out, 0, bytes);
        for (size_t i = 0; i < entries_.size(); ++i) {
            const backend::HeapEntry& entry = entries_[i];
            uint8_t* slot = out + i * 8;
            switch (spec.kind) {
            case backend::HeapArraySpec::Kind::Texture:
            case backend::HeapArraySpec::Kind::WritableTexture: {
                const bool writable = spec.kind == backend::HeapArraySpec::Kind::WritableTexture;
                const Kind wanted = writable ? Kind::WritableTexture : Kind::Texture;
                if (entry.kind != wanted || entry.dimension != spec.dimension) {
                    break;
                }
                id<MTLTexture> view = nil;
                if (entry.buffer != nullptr) {
                    view = make_typed_buffer_view(
                        static_cast<MetalBuffer*>(entry.buffer.get())->buffer, entry.format,
                        entry.offset, entry.size);
                } else if (entry.texture != nullptr) {
                    view = make_texture_view(
                        static_cast<MetalTexture*>(entry.texture.get())->texture, entry.format,
                        entry.first_mip, entry.mip_count, entry.first_layer, entry.layer_count,
                        entry.dimension, entry.swizzle);
                }
                if (view != nil) {
                    const MTLResourceID id = view.gpuResourceID;
                    std::memcpy(slot, &id, sizeof id);
                    array.resources.push_back(view);
                    array.written = array.written || writable;
                }
                break;
            }
            case backend::HeapArraySpec::Kind::Buffer:
            case backend::HeapArraySpec::Kind::WritableBuffer:
            case backend::HeapArraySpec::Kind::Constant: {
                const Kind wanted = spec.kind == backend::HeapArraySpec::Kind::Buffer ? Kind::Buffer
                                    : spec.kind == backend::HeapArraySpec::Kind::Constant
                                        ? Kind::Constant
                                        : Kind::WritableBuffer;
                if (entry.kind == wanted && entry.buffer != nullptr) {
                    id<MTLBuffer> buffer = static_cast<MetalBuffer*>(entry.buffer.get())->buffer;
                    const uint64_t address = buffer.gpuAddress + entry.offset;
                    std::memcpy(slot, &address, sizeof address);
                    array.resources.push_back(buffer);
                    array.written = array.written || wanted == Kind::WritableBuffer;
                }
                break;
            }
            case backend::HeapArraySpec::Kind::Sampler:
                if (entry.kind == Kind::Sampler && entry.sampler != nullptr) {
                    id<MTLSamplerState> sampler =
                        static_cast<MetalSampler*>(entry.sampler.get())->sampler;
                    const MTLResourceID id = sampler.gpuResourceID;
                    std::memcpy(slot, &id, sizeof id);
                }
                break;
            }
        }
        return built_.emplace(key, std::move(array)).first->second;
    }
}

} // namespace me::metal
