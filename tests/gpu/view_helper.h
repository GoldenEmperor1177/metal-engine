#pragma once

// A view that is in no window, for testing ME_RegisterNativeView. Kept apart from the test because
// the Objective-C headers and the Windows types both define BOOL.
void* me_test_create_view(double width, double height);
unsigned int me_test_view_scale(void* view);
void me_test_resize_view(void* view, double width, double height);
bool me_test_view_has_metal_layer(void* view);
void me_test_release_view(void* view);
