#ifndef EOM_X11_WINDOW_H
#define EOM_X11_WINDOW_H

#include <stdint.h>

int eom_x11_window_bounds(uint64_t window, uint32_t *width, uint32_t *height);
int eom_x11_present_rgba(uint64_t window, const uint8_t *pixels, uint32_t width, uint32_t height);
/* Hand the GL module a Display opened before the guest VFS is active. */
void eom_gl_set_host_display(void *display);

#endif
