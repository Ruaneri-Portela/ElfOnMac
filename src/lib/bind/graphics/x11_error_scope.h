#ifndef EOM_X11_ERROR_SCOPE_H
#define EOM_X11_ERROR_SCOPE_H
#include <X11/Xlib.h>

typedef struct {
  XErrorHandler (*set_handler)(XErrorHandler);
  int (*sync)(Display *,Bool);
  void (*lock_display)(Display *);
  void (*unlock_display)(Display *);
} eom_x11_error_api;
typedef struct {
  Display *display,*prior_display;
  XErrorHandler previous,prior_forward;
  int prior_error;
  eom_x11_error_api api;
} eom_x11_error_scope;
/* All runtime Xlib probes must share this process-wide serialization.
 * The API can be from a separately loaded XQuartz Xlib image. */
void eom_x11_error_begin(eom_x11_error_scope *scope,Display *display,
                          const eom_x11_error_api *api);
int eom_x11_error_end(eom_x11_error_scope *scope);
#endif
