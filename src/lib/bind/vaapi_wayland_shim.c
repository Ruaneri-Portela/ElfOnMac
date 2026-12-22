/* libva Wayland display frontend for the ElfOnMac VideoToolbox driver.
 *
 * The stock libva-wayland enumerates compositor DRM globals (wl_drm or
 * zwp_linux_dmabuf_v1) to pick a render node. Cocoa-Way exposes neither, so
 * the no-copy VA-API interop in mpv/VLC could not create a VA display even
 * though the ElfOnMac driver only needs a display context backed by
 * VideoToolbox. Keep the application's wl_display open (it belongs to the
 * application) and advertise the elfonmac driver, like libva-drm does.
 */
#include <stdlib.h>
#include <string.h>
#include <va/va_backend.h>

struct wl_display;

/* Constructors used by the display libraries in libva 2.x. */
extern VADisplayContextP va_newDisplayContext(void);
extern VADriverContextP va_newDriverContext(VADisplayContextP display);

static void destroy_display(VADisplayContextP display) {
  free(display->pDriverContext);
  free(display);
}

static VAStatus driver_names(VADisplayContextP display, char **drivers, unsigned *count) {
  (void)display;
  if (!*count)
    return VA_STATUS_ERROR_MAX_NUM_EXCEEDED;
  drivers[0] = strdup("elfonmac");
  *count = drivers[0] ? 1 : 0;
  return drivers[0] ? VA_STATUS_SUCCESS : VA_STATUS_ERROR_ALLOCATION_FAILED;
}

VADisplay vaGetDisplayWl(struct wl_display *wayland_display) {
  if (!wayland_display)
    return NULL;
  VADisplayContextP display = va_newDisplayContext();
  if (!display)
    return NULL;
  VADriverContextP driver = va_newDriverContext(display);
  if (!driver) {
    free(display);
    return NULL;
  }
  driver->display_type = VA_DISPLAY_WAYLAND;
  display->vaDestroy = destroy_display;
  display->vaGetDriverNames = driver_names;
  return display;
}

/* No-copy wl_buffer export is not implemented: the VideoToolbox driver hands
 * frames over through VA images. Clients that probe these entry points get
 * VA_INVALID_ID and fall back to vaGetImage/vaPutImage. They must exist,
 * though: the guest's libva (and vainfo) resolve them when libva-wayland is
 * loaded, and a missing symbol aborts the whole program at startup. */
VABufferID vaGetSurfaceBufferWl(VADisplay dpy, VASurfaceID surface, unsigned int flags) {
  (void)dpy;
  (void)surface;
  (void)flags;
  return VA_INVALID_ID;
}

VABufferID vaGetImageBufferWl(VADisplay dpy, VAImageID image, unsigned int flags) {
  (void)dpy;
  (void)image;
  (void)flags;
  return VA_INVALID_ID;
}
