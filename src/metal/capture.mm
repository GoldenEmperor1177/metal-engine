// Recording a GPU trace for Xcode's Metal tools.
#import <Metal/Metal.h>

#include <cstdint>

#include "core/log.h"

// The public header, metal_engine.h, declares these with Windows types, which clash with
// Objective-C's BOOL; an HRESULT is a 32-bit integer.
namespace {
constexpr int32_t kEFail = static_cast<int32_t>(0x80004005u);
constexpr int32_t kEInvalidArg = static_cast<int32_t>(0x80070057u);
} // namespace

extern "C" {

int32_t ME_GpuIsAppleSilicon(void) {
    @autoreleasepool {
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        return device != nil && [device supportsFamily:MTLGPUFamilyApple7] ? 1 : 0;
    }
}

int32_t ME_BeginGpuCapture(const char* path) {
    if (path == nullptr || path[0] == '\0') {
        return kEInvalidArg;
    }
    @autoreleasepool {
        MTLCaptureManager* manager = [MTLCaptureManager sharedCaptureManager];
        if (manager.isCapturing) {
            me::log("a GPU capture is already running");
            return kEFail;
        }
        if (![manager supportsDestination:MTLCaptureDestinationGPUTraceDocument]) {
            me::log("GPU capture is not available; start the program with MTL_CAPTURE_ENABLED=1");
            return kEFail;
        }
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (device == nil) {
            return kEFail;
        }
        MTLCaptureDescriptor* descriptor = [[MTLCaptureDescriptor alloc] init];
        descriptor.captureObject = device;
        descriptor.destination = MTLCaptureDestinationGPUTraceDocument;
        descriptor.outputURL = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
        NSError* error = nil;
        if (![manager startCaptureWithDescriptor:descriptor error:&error]) {
            me::log(std::string("GPU capture did not start: ") +
                    (error != nil ? error.localizedDescription.UTF8String : "unknown error"));
            return kEFail;
        }
    }
    return 0;
}

void ME_EndGpuCapture(void) {
    @autoreleasepool {
        MTLCaptureManager* manager = [MTLCaptureManager sharedCaptureManager];
        if (manager.isCapturing) {
            [manager stopCapture];
        }
    }
}
}
