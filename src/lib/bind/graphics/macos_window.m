#import <AppKit/AppKit.h>
#import <QuartzCore/CAMetalLayer.h>
#import <Metal/Metal.h>

#include "macos_window.h"

static NSWindow *eom_vulkan_window;
static NSView *eom_vulkan_view;
static NSMutableArray *eom_offscreen_layers;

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
  if (!view)
    return;
  NSUInteger offscreen = [eom_offscreen_layers indexOfObjectIdenticalTo:(id)view];
  if (offscreen != NSNotFound) {
    [eom_offscreen_layers removeObjectAtIndex:offscreen];
    return;
  }
  if (![NSThread isMainThread] || view != (__bridge void *)eom_vulkan_view)
    return;
  @autoreleasepool {
    [eom_vulkan_window close];
    eom_vulkan_view = nil;
    eom_vulkan_window = nil;
  }
}

void *eom_macos_offscreen_metal_layer_create(uint32_t width, uint32_t height) {
  if (!width || !height)
    return nil;
  @autoreleasepool {
    CAMetalLayer *layer = [CAMetalLayer layer];
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!layer || !device)
      return nil;
    layer.device = device;
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    layer.framebufferOnly = YES;
    layer.drawableSize = CGSizeMake(width, height);
    if (!eom_offscreen_layers)
      eom_offscreen_layers = [[NSMutableArray alloc] init];
    [eom_offscreen_layers addObject:layer];
    return (__bridge void *)layer;
  }
}

int eom_macos_offscreen_metal_layer_is(void *layer) {
  return layer && [eom_offscreen_layers indexOfObjectIdenticalTo:(id)layer] != NSNotFound;
}

int eom_macos_offscreen_metal_layer_resize(void *layer, uint32_t width, uint32_t height) {
  if (!eom_macos_offscreen_metal_layer_is(layer) || !width || !height)
    return 0;
  ((CAMetalLayer *)layer).drawableSize = CGSizeMake(width, height);
  return 1;
}
