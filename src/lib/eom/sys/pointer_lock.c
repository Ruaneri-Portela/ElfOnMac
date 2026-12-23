/*
 * pointer_lock.c - confine the macOS cursor to the focused X11 window.
 *
 * XQuartz runs rootless on macOS: each X11 top-level window is a macOS
 * window and the system cursor is not confined by X11 grabs. Games that use
 * relative mouse mode (SDL2 does: XI2 raw motion + warps, no grab) therefore
 * let the cursor escape the game window. This helper polls the X11 focus and,
 * while XQuartz is the frontmost app and the focused top-level window is a
 * large viewable window (a game), warps the cursor back inside its bounds.
 *
 * The macOS window belonging to the X11 window is located by title with
 * CGWindowListCopyWindowInfo; its bounds are already in the CoreGraphics
 * point space that CGWarpMouseCursorPosition uses. (The XQuartz X root can be
 * much larger than the physical display, so X pixels are not converted.)
 *
 * It deliberately does not use CGAssociateMouseAndMouseCursorPosition(false):
 * that would decouple the mouse system-wide and stays in effect if the
 * process is killed. Warping is self-healing - when this thread stops, the
 * cursor simply stops being pushed back.
 *
 * Starts only with EOM_POINTER_LOCK=1; EOM_POINTER_LOCK_DEBUG=1 logs.
 */
#include "eom/pointer_lock.h"

#include <ApplicationServices/ApplicationServices.h>
#include <X11/Xlib.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct lock_rect {
  double x, y, w, h;
};

static int debug_enabled(void) {
  static int value = -1;
  if (value < 0)
    value = getenv("EOM_POINTER_LOCK_DEBUG") != NULL;
  return value;
}

/* The launcher rewrites DISPLAY/XAUTHORITY for the guest early in main, so
 * the host X11 environment must be captured before main runs. */
static char *g_host_display;
static char *g_host_authority;
__attribute__((constructor)) static void capture_x11_env(void) {
  const char *display = getenv("DISPLAY");
  const char *authority = getenv("XAUTHORITY");
  if (display)
    g_host_display = strdup(display);
  if (authority)
    g_host_authority = strdup(authority);
}

/* True while the frontmost macOS application is the X11 server. The X11
 * windows belong to XQuartz, so this follows the user switching apps even
 * when the X input focus is stale (quartz-wm does not clear it). */
static int xquartz_frontmost(void) {
  Class workspace_class = objc_getClass("NSWorkspace");
  if (!workspace_class)
    return 1; /* no AppKit: keep the old behaviour rather than disabling */
  id workspace = ((id(*)(id, SEL))objc_msgSend)((id)workspace_class,
                                               sel_registerName("sharedWorkspace"));
  id app = workspace ? ((id(*)(id, SEL))objc_msgSend)(workspace,
                                                      sel_registerName("frontmostApplication"))
                     : nil;
  if (!app)
    return 1;
  id bundle = ((id(*)(id, SEL))objc_msgSend)(app, sel_registerName("bundleIdentifier"));
  const char *identifier =
      bundle ? ((const char *(*)(id, SEL))objc_msgSend)(bundle, sel_registerName("UTF8String"))
             : NULL;
  return identifier && !strncmp(identifier, "org.xquartz", 11);
}

/* Title of the top-level ancestor of the focused window. */
static int focused_window_title(Display *dpy, char *title, size_t size) {
  Window focus = None;
  int revert = 0;
  XGetInputFocus(dpy, &focus, &revert);
  Window root = DefaultRootWindow(dpy);
  if (focus == None || focus == PointerRoot || focus == root)
    return 0;
  Window win = focus;
  for (;;) {
    Window parent = 0, r = 0, *children = NULL;
    unsigned int count = 0;
    if (!XQueryTree(dpy, win, &r, &parent, &children, &count))
      return 0;
    if (children)
      XFree(children);
    if (parent == root)
      break;
    if (!parent)
      return 0;
    win = parent;
  }
  XWindowAttributes attr;
  if (!XGetWindowAttributes(dpy, win, &attr) || attr.map_state != IsViewable)
    return 0;
  /* quartz-wm reparents the client into a frame: the title lives on the
   * focused client window, not necessarily on the top-level frame. */
  char *name = NULL;
  int ok = XFetchName(dpy, focus, &name) && name && *name;
  if (!ok) {
    if (name)
      XFree(name);
    name = NULL;
    ok = XFetchName(dpy, win, &name) && name && *name;
  }
  if (ok)
    snprintf(title, size, "%s", name);
  if (name)
    XFree(name);
  return ok;
}

/* Bounds (CoreGraphics points) of the on-screen XQuartz window titled
 * `title`. */
static int xquartz_window_rect(const char *title, struct lock_rect *rect) {
  CFArrayRef list = CGWindowListCopyWindowInfo(
      kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID);
  if (!list)
    return 0;
  int found = 0;
  for (CFIndex i = 0, n = CFArrayGetCount(list); i < n && !found; i++) {
    CFDictionaryRef info = CFArrayGetValueAtIndex(list, i);
    CFStringRef owner = CFDictionaryGetValue(info, kCGWindowOwnerName);
    CFStringRef name = CFDictionaryGetValue(info, kCGWindowName);
    if (!owner || !name || CFStringCompare(owner, CFSTR("XQuartz"), 0) != kCFCompareEqualTo)
      continue;
    char buf[256];
    if (!CFStringGetCString(name, buf, sizeof buf, kCFStringEncodingUTF8) || strcmp(buf, title))
      continue;
    CFDictionaryRef bounds = CFDictionaryGetValue(info, kCGWindowBounds);
    CGRect r;
    if (bounds && CGRectMakeWithDictionaryRepresentation(bounds, &r) && r.size.width > 0 &&
        r.size.height > 0) {
      rect->x = r.origin.x;
      rect->y = r.origin.y;
      rect->w = r.size.width;
      rect->h = r.size.height;
      found = 1;
    }
  }
  CFRelease(list);
  return found;
}

static void cursor_position(CGPoint *point) {
  CGEventRef event = CGEventCreate(NULL);
  if (!event)
    return;
  *point = CGEventGetLocation(event);
  CFRelease(event);
}

static void *lock_thread(void *arg) {
  (void)arg;
  /* eom_main rewrites DISPLAY/XAUTHORITY for the guest (and may re-exec
   * with DISPLAY=:0). The loader keeps the real host X11 endpoint in
   * EOM_X11_HOST_SOCKET/EOM_X11_HOST_AUTHORITY; fall back to the values
   * captured before main when those are absent. */
  const char *socket = getenv("EOM_X11_HOST_SOCKET");
  const char *authority = getenv("EOM_X11_HOST_AUTHORITY");
  if (socket && *socket)
    setenv("DISPLAY", socket, 1);
  else if (g_host_display)
    setenv("DISPLAY", g_host_display, 1);
  if (authority && *authority)
    setenv("XAUTHORITY", authority, 1);
  else if (g_host_authority)
    setenv("XAUTHORITY", g_host_authority, 1);
  Display *dpy = XOpenDisplay(NULL);
  if (!dpy) {
    if (debug_enabled())
      fprintf(stderr, "[PTR-LOCK] XOpenDisplay failed (DISPLAY='%s' XAUTHORITY='%s'); pointer lock disabled\n",
              getenv("DISPLAY") ? getenv("DISPLAY") : "(unset)",
              getenv("XAUTHORITY") ? getenv("XAUTHORITY") : "(unset)");
    return NULL;
  }
  CGRect display = CGDisplayBounds(CGMainDisplayID());
  const double display_area = display.size.width * display.size.height;
  const char *min_env = getenv("EOM_POINTER_LOCK_MIN_PERCENT");
  const double min_share = (min_env && atoi(min_env) > 0 ? atoi(min_env) : 25) / 100.0;
  struct lock_rect rect = {0, 0, 0, 0};
  int active = 0;
  unsigned long tick = 0;
  for (;;) {
    if (tick++ % 25 == 0) { /* ~200 ms */
      int was = active;
      char title[256];
      active = xquartz_frontmost() && focused_window_title(dpy, title, sizeof title) &&
               xquartz_window_rect(title, &rect) && rect.w * rect.h >= display_area * min_share;
      if (debug_enabled() && active != was)
        fprintf(stderr, "[PTR-LOCK] %s title='%s' rect=%.0f,%.0f %.0fx%.0f\n",
                active ? "lock" : "release", title, rect.x, rect.y, rect.w, rect.h);
    }
    if (active) {
      CGPoint pos;
      cursor_position(&pos);
      double nx = pos.x < rect.x + 1 ? rect.x + 1
                  : pos.x > rect.x + rect.w - 2 ? rect.x + rect.w - 2 : pos.x;
      double ny = pos.y < rect.y + 1 ? rect.y + 1
                  : pos.y > rect.y + rect.h - 2 ? rect.y + rect.h - 2 : pos.y;
      if (nx != pos.x || ny != pos.y) {
        CGWarpMouseCursorPosition(CGPointMake(nx, ny));
        if (debug_enabled())
          fprintf(stderr, "[PTR-LOCK] warp (%.0f,%.0f) -> (%.0f,%.0f)\n", pos.x, pos.y, nx, ny);
      }
    }
    usleep(8000);
  }
  XCloseDisplay(dpy);
  return NULL;
}

void eom_pointer_lock_start(void) {
  static atomic_int started;
  if (atomic_exchange(&started, 1))
    return;
  pthread_t thread;
  if (pthread_create(&thread, NULL, lock_thread, NULL) != 0) {
    atomic_store(&started, 0);
    if (debug_enabled())
      fprintf(stderr, "[PTR-LOCK] pthread_create failed\n");
    return;
  }
  pthread_detach(thread);
}
