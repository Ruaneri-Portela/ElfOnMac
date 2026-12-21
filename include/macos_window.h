#ifndef EOM_MACOS_WINDOW_H
#define EOM_MACOS_WINDOW_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void *eom_macos_window_create_metal_view(void);
void *eom_macos_window_metal_layer(void *view);
void eom_macos_window_pump(void);
void eom_macos_window_destroy_metal_view(void *view);
/* Offscreen CAMetalLayer used when the host has no VK_EXT_headless_surface
 * (e.g. KosmicKrisp). The layer is kept alive until the matching destroy. */
void *eom_macos_offscreen_metal_layer_create(uint32_t width, uint32_t height);
int eom_macos_offscreen_metal_layer_resize(void *layer, uint32_t width, uint32_t height);
int eom_macos_offscreen_metal_layer_is(void *layer);

#ifdef __cplusplus
}
#endif

#endif
