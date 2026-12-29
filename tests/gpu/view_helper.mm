#import <AppKit/AppKit.h>
#import <QuartzCore/CAMetalLayer.h>

#include "view_helper.h"

void* me_test_create_view(double width, double height) {
    NSView* view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, width, height)];
    return (__bridge_retained void*)view;
}

unsigned int me_test_view_scale(void* view) {
    const NSSize pixels = [(__bridge NSView*)view convertSizeToBacking:NSMakeSize(1, 1)];
    return static_cast<unsigned int>(pixels.width);
}

void me_test_resize_view(void* view, double width, double height) {
    [(__bridge NSView*)view setFrameSize:NSMakeSize(width, height)];
}

bool me_test_view_has_metal_layer(void* view) {
    return [((__bridge NSView*)view).layer isKindOfClass:[CAMetalLayer class]];
}

void me_test_release_view(void* view) {
    NSView* owned = (__bridge_transfer NSView*)view;
    owned.layer = nil;
}
