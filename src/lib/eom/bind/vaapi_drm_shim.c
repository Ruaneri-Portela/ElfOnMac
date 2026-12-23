/* An opt-in libva display frontend for headless VideoToolbox sessions.
 * The application's fd stays open and belongs to the application. */
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <va/va_backend.h>
#include <va/va_drm.h>

/* Constructors used by the companion display libraries in libva 2.x. */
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

VADisplay vaGetDisplayDRM(int fd) {
  if (fd < 0 || fcntl(fd, F_GETFD) < 0)
    return NULL;
  VADisplayContextP display = va_newDisplayContext();
  if (!display)
    return NULL;
  VADriverContextP driver = va_newDriverContext(display);
  if (!driver) {
    free(display);
    return NULL;
  }
  driver->display_type = VA_DISPLAY_DRM_RENDERNODES;
  display->vaDestroy = destroy_display;
  display->vaGetDriverNames = driver_names;
  return display;
}
