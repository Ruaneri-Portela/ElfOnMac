#ifndef EOM_MACOS_WINDOW_H
#define EOM_MACOS_WINDOW_H

#ifdef __cplusplus
extern "C" {
#endif

void *eom_macos_window_create_metal_view(void);
void *eom_macos_window_metal_layer(void *view);
void eom_macos_window_pump(void);
void eom_macos_window_destroy_metal_view(void *view);

#ifdef __cplusplus
}
#endif

#endif
