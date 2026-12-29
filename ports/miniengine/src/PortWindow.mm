#import <AppKit/AppKit.h>

#include "PortWindow.h"

namespace {

NSWindow* g_window = nil;
bool g_closed = false;
bool g_down[PortWindow::kKeyCount] = {};
float g_right = 0.0f;
float g_up = 0.0f;

// macOS virtual key codes, which do not depend on the keyboard layout.
int key_of(unsigned short code) {
    switch (code) {
    case 53:
        return PortWindow::kEscape;
    case 13:
        return PortWindow::kW;
    case 0:
        return PortWindow::kA;
    case 1:
        return PortWindow::kS;
    case 2:
        return PortWindow::kD;
    case 12:
        return PortWindow::kQ;
    case 14:
        return PortWindow::kE;
    case 36:
        return PortWindow::kReturn;
    case 51:
        return PortWindow::kBackspace;
    case 123:
        return PortWindow::kLeft;
    case 124:
        return PortWindow::kRight;
    case 126:
        return PortWindow::kUp;
    case 125:
        return PortWindow::kDown;
    default:
        return -1;
    }
}

} // namespace

@interface MePortWindowDelegate : NSObject <NSWindowDelegate>
@end

@implementation MePortWindowDelegate
- (void)windowWillClose:(NSNotification*)notification {
    g_closed = true;
}
- (void)windowDidResignKey:(NSNotification*)notification {
    // Key releases are not delivered to a window in the background.
    for (bool& down : g_down) {
        down = false;
    }
}
@end

namespace PortWindow {

void* Open(unsigned width, unsigned height, const char* title) {
    @autoreleasepool {
        if (NSScreen.screens.count == 0) {
            return nullptr;
        }
        [NSApplication sharedApplication];
        NSApp.activationPolicy = NSApplicationActivationPolicyRegular;
        [NSApp finishLaunching];

        // One image pixel for each screen pixel, unless that does not fit.
        NSScreen* screen = NSScreen.mainScreen;
        const CGFloat scale = screen.backingScaleFactor;
        NSSize size = NSMakeSize(width / scale, height / scale);
        const NSSize room = screen.visibleFrame.size;
        const CGFloat fit =
            MIN(1.0, MIN(room.width / size.width, room.height / size.height * 0.95));
        size = NSMakeSize(size.width * fit, size.height * fit);

        g_window = [[NSWindow alloc]
            initWithContentRect:NSMakeRect(0, 0, size.width, size.height)
                      styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                NSWindowStyleMaskMiniaturizable
                        backing:NSBackingStoreBuffered
                          defer:NO];
        static MePortWindowDelegate* delegate = [[MePortWindowDelegate alloc] init];
        g_window.delegate = delegate;
        g_window.releasedWhenClosed = NO;
        g_window.title = [NSString stringWithUTF8String:title];
        [g_window center];
        [g_window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
        return (__bridge void*)g_window.contentView;
    }
}

void SetTitle(const char* title) {
    @autoreleasepool {
        g_window.title = [NSString stringWithUTF8String:title];
    }
}

bool Pump() {
    @autoreleasepool {
        while (NSEvent* event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                                   untilDate:NSDate.distantPast
                                                      inMode:NSDefaultRunLoopMode
                                                     dequeue:YES]) {
            const NSEventType type = event.type;
            const bool command = (event.modifierFlags & NSEventModifierFlagCommand) != 0;
            if ((type == NSEventTypeKeyDown || type == NSEventTypeKeyUp) && !command) {
                const int key = key_of(event.keyCode);
                if (key >= 0) {
                    g_down[key] = type == NSEventTypeKeyDown;
                }
                continue; // passing a key on to a view with no handler makes the system beep
            }
            if (type == NSEventTypeKeyDown && command && event.keyCode == 12) {
                g_closed = true; // Command-Q
            }
            if (type == NSEventTypeFlagsChanged) {
                g_down[kShift] = (event.modifierFlags & NSEventModifierFlagShift) != 0;
            }
            if (type == NSEventTypeLeftMouseDragged || type == NSEventTypeRightMouseDragged) {
                g_right += static_cast<float>(event.deltaX);
                g_up -= static_cast<float>(event.deltaY);
            }
            [NSApp sendEvent:event];
        }
        return !g_closed;
    }
}

void Close() {
    @autoreleasepool {
        [g_window close];
        g_window = nil;
    }
}

bool IsDown(Key key) {
    return g_down[key];
}

void TakeMouseMovement(float* right, float* up) {
    *right = g_right;
    *up = g_up;
    g_right = 0.0f;
    g_up = 0.0f;
}

} // namespace PortWindow
