#ifndef EOM_X11_WINDOW_H
#define EOM_X11_WINDOW_H

#include <stdint.h>

int eom_x11_window_bounds(uint64_t window, uint32_t *width, uint32_t *height);
/* Same query without the geometry cache (resize tracking). */
int eom_x11_window_bounds_refresh(uint64_t window, uint32_t *width, uint32_t *height);
int eom_x11_present_rgba(uint64_t window, const uint8_t *pixels, uint32_t width, uint32_t height);
/* Presents a top-down 0xAARRGGBB frame (memory B,G,R,A), e.g. a BGRA Vulkan
 * readback, without an intermediate RGBA conversion. */
int eom_x11_present_argb32(uint64_t window, const uint8_t *pixels, uint32_t width,
                           uint32_t height);
/* Same, drawing at (dx,dy) inside the window (clipped to its bounds). */
int eom_x11_present_argb32_at(uint64_t window, const uint8_t *pixels, uint32_t width,
                             uint32_t height, int dx, int dy);
/* Hand the GL module a Display opened before the guest VFS is active. */
void eom_gl_set_host_display(void *display);

#endif
