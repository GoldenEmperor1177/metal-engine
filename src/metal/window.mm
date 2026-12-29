#import <AppKit/AppKit.h>

#include <mutex>

#include "metal/metal_types.h"

namespace {

std::mutex g_mutex;
NSMutableDictionary<NSNumber*, CAMetalLayer*>* g_layers = [NSMutableDictionary dictionary];
int g_next = 1;
// The view each view-backed layer belongs to, without keeping the view alive.
NSMapTable<CAMetalLayer*, NSView*>* g_views = [NSMapTable weakToWeakObjectsMapTable];

CGSize backing_size(NSView* view) {
    const NSSize size = [view convertSizeToBacking:view.bounds.size];
    return CGSizeMake(size.width, size.height);
}

int add(CAMetalLayer* layer) {
    std::lock_guard lock(g_mutex);
    const int handle = g_next++;
    g_layers[@(handle)] = layer;
    return handle;
}

} // namespace

namespace me::metal {

CAMetalLayer* layer_for_window(uint32_t handle) {
    std::lock_guard lock(g_mutex);
    return g_layers[@(handle)];
}

CGSize window_size(CAMetalLayer* layer) {
    NSView* view = nil;
    {
        std::lock_guard lock(g_mutex);
        view = [g_views objectForKey:layer];
    }
    return view != nil ? backing_size(view) : layer.drawableSize;
}

} // namespace me::metal

extern "C" {

// Declared in include/metal_engine.h with Windows types; that header cannot share a file with
// Objective-C headers because both define BOOL.
int ME_CreateOffscreenWindow(unsigned int width, unsigned int height) {
    @autoreleasepool {
        if (width == 0 || height == 0) {
            return 0;
        }
        me::metal::note_metal_used();
        CAMetalLayer* layer = [CAMetalLayer layer];
        layer.drawableSize = CGSizeMake(width, height);
        layer.name = me::metal::kOffscreenLayer;
        return add(layer);
    }
}

int ME_RegisterNativeView(void* ns_view) {
    @autoreleasepool {
        NSView* view = (__bridge NSView*)ns_view;
        if (view == nil) {
            return 0;
        }
        me::metal::note_metal_used();
        CAMetalLayer* layer = [CAMetalLayer layer];
        // The layer first, then wantsLayer: the view then hosts this layer instead of drawing its
        // own.
        view.layer = layer;
        view.wantsLayer = YES;
        layer.drawableSize = backing_size(view);
        {
            std::lock_guard lock(g_mutex);
            [g_views setObject:view forKey:layer];
        }
        return add(layer);
    }
}

void ME_ReleaseWindow(int window) {
    @autoreleasepool {
        std::lock_guard lock(g_mutex);
        [g_layers removeObjectForKey:@(window)];
    }
}
}
