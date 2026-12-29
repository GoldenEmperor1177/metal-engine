#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <cstring>
#include <deque>

#include "metal/metal_types.h"

namespace me::metal {
namespace {

class MetalSwapChain final : public backend::GpuSwapChain {
public:
    MetalSwapChain(id<MTLDevice> device, CAMetalLayer* layer, MTLPixelFormat format, uint32_t width,
                   uint32_t height, uint32_t count)
        : device_(device), layer_(layer), format_(format), width_(width), height_(height) {
        offscreen_ = [layer.name isEqualToString:kOffscreenLayer];
        layer_.device = device_;
        layer_.framebufferOnly = NO;
        make_buffers(count);
    }

    bool resize(uint32_t width, uint32_t height, uint32_t count, uint32_t format) override {
        @autoreleasepool {
            const MTLPixelFormat new_format = format != 0 ? pixel_format(format) : format_;
            if (new_format == MTLPixelFormatInvalid) {
                return false;
            }
            const CGSize window = window_size(layer_);
            if (width == 0) {
                width = static_cast<uint32_t>(window.width);
            }
            if (height == 0) {
                height = static_cast<uint32_t>(window.height);
            }
            if (width == 0 || height == 0) {
                return false;
            }
            // Work already submitted may still read the old buffers; wait before dropping them.
            if (queue_ != nullptr) {
                queue_->work_done();
            }
            width_ = width;
            height_ = height;
            format_ = new_format;
            index_ = 0;
            make_buffers(count != 0 ? count : buffer_count());
            return true;
        }
    }

    void make_buffers(uint32_t count) {
        layer_.pixelFormat = format_;
        layer_.drawableSize = CGSizeMake(width_, height_);
        buffers_.clear();
        MTLTextureDescriptor* descriptor =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format_
                                                               width:width_
                                                              height:height_
                                                           mipmapped:NO];
        descriptor.usage =
            MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
#if TARGET_CPU_ARM64
        descriptor.storageMode = MTLStorageModeShared;
#else
        descriptor.storageMode =
            device_.hasUnifiedMemory ? MTLStorageModeShared : MTLStorageModeManaged;
#endif
        for (uint32_t i = 0; i < count; ++i) {
            buffers_.push_back(
                std::make_shared<MetalTexture>([device_ newTextureWithDescriptor:descriptor]));
        }
    }

    uint32_t width() const override {
        return width_;
    }
    uint32_t height() const override {
        return height_;
    }
    uint32_t buffer_count() const override {
        return static_cast<uint32_t>(buffers_.size());
    }
    std::shared_ptr<backend::GpuTexture> buffer(uint32_t index) override {
        return buffers_[index];
    }
    uint32_t current_index() const override {
        return index_;
    }

    void set_vsync(bool wait) override {
        if (!offscreen_ && layer_.displaySyncEnabled != wait) {
            layer_.displaySyncEnabled = wait;
        }
    }

    void present(backend::GpuQueue& queue) override {
        @autoreleasepool {
            auto& metal_queue = static_cast<MetalQueue&>(queue);
            if (offscreen_) {
                finish_offscreen_frame(metal_queue);
                return;
            }
            id<CAMetalDrawable> drawable = [layer_ nextDrawable];
            if (drawable != nil) {
                id<MTLCommandBuffer> buffer = [metal_queue.queue commandBuffer];
                id<MTLBlitCommandEncoder> blit = [buffer blitCommandEncoder];
                [blit copyFromTexture:buffers_[index_]->texture
                          sourceSlice:0
                          sourceLevel:0
                         sourceOrigin:MTLOriginMake(0, 0, 0)
                           sourceSize:MTLSizeMake(width_, height_, 1)
                            toTexture:drawable.texture
                     destinationSlice:0
                     destinationLevel:0
                    destinationOrigin:MTLOriginMake(0, 0, 0)];
                [blit endEncoding];
                [buffer presentDrawable:drawable];
                metal_queue.commit(buffer);
            }
            queue_ = &metal_queue;
            index_ = (index_ + 1) % buffer_count();
        }
    }

    bool save_png(uint32_t index, const std::string& path) override {
        @autoreleasepool {
            if (index >= buffers_.size()) {
                return false;
            }
            if (queue_ != nullptr) {
                queue_->work_done();
            }
            id<MTLTexture> texture = buffers_[index]->texture;
            CGBitmapInfo info;
            size_t bytes_per_pixel = 4;
            switch (format_) {
            case MTLPixelFormatRGBA8Unorm:
            case MTLPixelFormatRGBA8Unorm_sRGB:
                info = static_cast<CGBitmapInfo>(static_cast<uint32_t>(kCGImageAlphaLast) |
                                                 static_cast<uint32_t>(kCGBitmapByteOrderDefault));
                break;
            case MTLPixelFormatBGRA8Unorm:
            case MTLPixelFormatBGRA8Unorm_sRGB:
                info = static_cast<CGBitmapInfo>(static_cast<uint32_t>(kCGImageAlphaFirst) |
                                                 static_cast<uint32_t>(kCGBitmapByteOrder32Little));
                break;
            case MTLPixelFormatRGB10A2Unorm:
                // Narrowed to eight bits below. The image is written opaque.
                info = static_cast<CGBitmapInfo>(static_cast<uint32_t>(kCGImageAlphaNoneSkipLast) |
                                                 static_cast<uint32_t>(kCGBitmapByteOrderDefault));
                break;
            default:
                return false;
            }
            const size_t row = width_ * bytes_per_pixel;
            NSMutableData* pixels = [NSMutableData dataWithLength:row * height_];
            [texture getBytes:pixels.mutableBytes
                  bytesPerRow:row
                   fromRegion:MTLRegionMake2D(0, 0, width_, height_)
                  mipmapLevel:0];
            if (format_ == MTLPixelFormatRGB10A2Unorm) {
                auto* bytes = static_cast<uint8_t*>(pixels.mutableBytes);
                for (size_t at = 0; at < row * height_; at += bytes_per_pixel) {
                    uint32_t packed = 0;
                    std::memcpy(&packed, bytes + at, sizeof(packed));
                    for (uint32_t channel = 0; channel < 3; ++channel) {
                        const uint32_t value = (packed >> (10 * channel)) & 0x3FF;
                        bytes[at + channel] = static_cast<uint8_t>((value * 255 + 511) / 1023);
                    }
                    bytes[at + 3] = 255;
                }
            }
            CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
            // The colors are saved as the buffer holds them. A bitmap context would take them for
            // premultiplied and write them divided by alpha, which is not what a program drew.
            CGDataProviderRef provider = CGDataProviderCreateWithCFData((__bridge CFDataRef)pixels);
            CGImageRef image = CGImageCreate(width_, height_, 8, 32, row, space, info, provider,
                                             nullptr, false, kCGRenderingIntentDefault);
            CGDataProviderRelease(provider);
            NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
            CGImageDestinationRef destination = CGImageDestinationCreateWithURL(
                (__bridge CFURLRef)url, CFSTR("public.png"), 1, nullptr);
            bool ok = false;
            if (destination != nullptr) {
                CGImageDestinationAddImage(destination, image, nullptr);
                ok = CGImageDestinationFinalize(destination);
                CFRelease(destination);
            }
            CGImageRelease(image);
            CGColorSpaceRelease(space);
            return ok;
        }
    }

private:
    // With no screen there is nothing to copy to or to pace against. Presenting still waits, as
    // DXGI does, once three frames are queued, so the program cannot run ahead of the GPU.
    void finish_offscreen_frame(MetalQueue& metal_queue) {
        constexpr size_t kMaxQueuedFrames = 3;
        id<MTLCommandBuffer> buffer = [metal_queue.queue commandBuffer];
        metal_queue.commit(buffer);
        queued_.push_back(buffer);
        if (queued_.size() > kMaxQueuedFrames) {
            [queued_.front() waitUntilCompleted];
            queued_.pop_front();
        }
        queue_ = &metal_queue;
        index_ = (index_ + 1) % buffer_count();
    }

    id<MTLDevice> device_;
    bool offscreen_ = false;
    std::deque<id<MTLCommandBuffer>> queued_;
    CAMetalLayer* layer_;
    MTLPixelFormat format_;
    uint32_t width_;
    uint32_t height_;
    uint32_t index_ = 0;
    MetalQueue* queue_ = nullptr;
    std::vector<std::shared_ptr<MetalTexture>> buffers_;
};

} // namespace

std::unique_ptr<backend::GpuSwapChain> make_swapchain(id<MTLDevice> device,
                                                      const backend::SwapChainDesc& desc) {
    @autoreleasepool {
        CAMetalLayer* layer = layer_for_window(desc.window);
        const MTLPixelFormat format = pixel_format(desc.format);
        if (layer == nil || format == MTLPixelFormatInvalid) {
            return nullptr;
        }
        const CGSize window = window_size(layer);
        const uint32_t width = desc.width != 0 ? desc.width : static_cast<uint32_t>(window.width);
        const uint32_t height =
            desc.height != 0 ? desc.height : static_cast<uint32_t>(window.height);
        if (width == 0 || height == 0) {
            return nullptr;
        }
        return std::make_unique<MetalSwapChain>(device, layer, format, width, height,
                                                desc.buffer_count);
    }
}

} // namespace me::metal
