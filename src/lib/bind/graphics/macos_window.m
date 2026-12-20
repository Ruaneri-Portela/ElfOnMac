#import <AppKit/AppKit.h>
#import <QuartzCore/CAMetalLayer.h>

#include "macos_window.h"

static NSWindow *eom_vulkan_window;
static NSView *eom_vulkan_view;

void *eom_macos_window_create_metal_view(void) {
  if (![NSThread isMainThread] || eom_vulkan_view)
    return nil;
  @autoreleasepool {
    NSApplication *application = [NSApplication sharedApplication];
    [application setActivationPolicy:NSApplicationActivationPolicyRegular];
    NSRect frame = NSMakeRect(0, 0, 800, 600);
    eom_vulkan_window = [[NSWindow alloc]
        initWithContentRect:frame
                  styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                             NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable)
                    backing:NSBackingStoreBuffered
                      defer:NO];
    if (!eom_vulkan_window)
      return nil;
    [eom_vulkan_window setTitle:@"ElfOnDarwin Vulkan"];
    eom_vulkan_view = [[NSView alloc] initWithFrame:frame];
    [eom_vulkan_view setWantsLayer:YES];
    [eom_vulkan_view setLayer:[CAMetalLayer layer]];
    [eom_vulkan_window setContentView:eom_vulkan_view];
    [eom_vulkan_window center];
    [eom_vulkan_window makeKeyAndOrderFront:nil];
    [application activateIgnoringOtherApps:YES];
    [application updateWindows];
    if (![eom_vulkan_window isVisible]) {
      [eom_vulkan_window close];
      eom_vulkan_view = nil;
      eom_vulkan_window = nil;
      return nil;
    }
    return (__bridge void *)eom_vulkan_view;
  }
}

void eom_macos_window_pump(void) {
  if (![NSThread isMainThread] || !eom_vulkan_window)
    return;
  @autoreleasepool {
    NSApplication *application = [NSApplication sharedApplication];
    NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:0.002];
    for (;;) {
      NSEvent *event = [application nextEventMatchingMask:NSEventMaskAny
                                                untilDate:deadline
                                                   inMode:NSDefaultRunLoopMode
                                                  dequeue:YES];
      if (!event)
        break;
      [application sendEvent:event];
    }
    [application updateWindows];
  }
}

void *eom_macos_window_metal_layer(void *view) {
  if (view != (__bridge void *)eom_vulkan_view)
    return nil;
  return (__bridge void *)[eom_vulkan_view layer];
}

void eom_macos_window_destroy_metal_view(void *view) {
  if (![NSThread isMainThread] || view != (__bridge void *)eom_vulkan_view)
    return;
  @autoreleasepool {
    [eom_vulkan_window close];
    eom_vulkan_view = nil;
    eom_vulkan_window = nil;
  }
}
