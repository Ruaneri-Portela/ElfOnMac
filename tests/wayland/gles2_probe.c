/* Bounded Wayland GLES2 probe: xdg_toplevel + wl_egl_window, clears a few
 * frames through Mesa's Wayland EGL platform and exits. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <wayland-client.h>
#include <wayland-egl.h>

#include "xdg-shell-client-protocol.h"

#define WIDTH 320
#define HEIGHT 200
#define FRAMES 5

struct probe {
  struct wl_display *display;
  struct wl_compositor *compositor;
  struct xdg_wm_base *wm_base;
  int configured;
};
static struct probe p;

static void wm_base_ping(void *data, struct xdg_wm_base *wm_base, uint32_t serial) {
  (void)data;
  xdg_wm_base_pong(wm_base, serial);
}
static const struct xdg_wm_base_listener wm_base_listener = {.ping = wm_base_ping};

static void xdg_surface_configure(void *data, struct xdg_surface *surface, uint32_t serial) {
  (void)data;
  xdg_surface_ack_configure(surface, serial);
  p.configured = 1;
}
static const struct xdg_surface_listener xdg_surface_listener = {
    .configure = xdg_surface_configure};

static void global(void *data, struct wl_registry *registry, uint32_t name,
                   const char *interface, uint32_t version) {
  (void)data;
  printf("global %s v%u\n", interface, version);
  if (!strcmp(interface, wl_compositor_interface.name))
    p.compositor = wl_registry_bind(registry, name, &wl_compositor_interface, version < 4 ? version : 4);
  else if (!strcmp(interface, xdg_wm_base_interface.name)) {
    p.wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
    xdg_wm_base_add_listener(p.wm_base, &wm_base_listener, &p);
  }
}
static void global_remove(void *data, struct wl_registry *registry, uint32_t name) {
  (void)data, (void)registry, (void)name;
}
static const struct wl_registry_listener registry_listener = {.global = global,
                                                              .global_remove = global_remove};

int main(void) {
  p.display = wl_display_connect(NULL);
  if (!p.display) {
    fprintf(stderr, "wl_display_connect failed\n");
    return 1;
  }
  struct wl_registry *registry = wl_display_get_registry(p.display);
  wl_registry_add_listener(registry, &registry_listener, &p);
  if (wl_display_roundtrip(p.display) < 0 || !p.compositor || !p.wm_base) {
    fprintf(stderr, "missing compositor/xdg_wm_base\n");
    return 1;
  }
  struct wl_surface *surface = wl_compositor_create_surface(p.compositor);
  struct xdg_surface *xdg_surface = xdg_wm_base_get_xdg_surface(p.wm_base, surface);
  xdg_surface_add_listener(xdg_surface, &xdg_surface_listener, &p);
  struct xdg_toplevel *toplevel = xdg_surface_get_toplevel(xdg_surface);
  xdg_toplevel_set_title(toplevel, "ElfOnMac GLES2 probe");
  wl_surface_commit(surface);
  for (int i = 0; i < 20 && !p.configured; i++)
    if (wl_display_dispatch(p.display) < 0)
      break;
  if (!p.configured) {
    fprintf(stderr, "no xdg configure\n");
    return 1;
  }
  struct wl_egl_window *egl_window = wl_egl_window_create(surface, WIDTH, HEIGHT);
  EGLDisplay display = eglGetDisplay((EGLNativeDisplayType)p.display);
  if (display == EGL_NO_DISPLAY || !eglInitialize(display, NULL, NULL)) {
    fprintf(stderr, "eglInitialize failed: 0x%x\n", eglGetError());
    return 1;
  }
  if (!eglBindAPI(EGL_OPENGL_ES_API)) {
    fprintf(stderr, "eglBindAPI failed\n");
    return 1;
  }
  EGLint cfg_attribs[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE,
                         EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                         EGL_BLUE_SIZE, 8, EGL_NONE};
  EGLConfig config = NULL;
  EGLint count = 0;
  if (!eglChooseConfig(display, cfg_attribs, &config, 1, &count) || !count) {
    fprintf(stderr, "eglChooseConfig failed\n");
    return 1;
  }
  EGLSurface egl_surface =
      eglCreateWindowSurface(display, config, (EGLNativeWindowType)egl_window, NULL);
  EGLint ctx_attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
  EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, ctx_attribs);
  if (egl_surface == EGL_NO_SURFACE || context == EGL_NO_CONTEXT ||
      !eglMakeCurrent(display, egl_surface, egl_surface, context)) {
    fprintf(stderr, "EGL surface/context failed: 0x%x\n", eglGetError());
    return 1;
  }
  printf("GL_VERSION %s\nGL_RENDERER %s\n", glGetString(GL_VERSION),
         glGetString(GL_RENDERER));
  int vw = WIDTH, vh = HEIGHT;
  for (int frame = 0; frame < FRAMES; frame++) {
    if (frame == 2) {
      /* The compositor would send a configure and the app resizes its
       * window; exercise the shim's FBO/buffer resize path the same way. */
      vw = 400;
      vh = 300;
      wl_egl_window_resize(egl_window, vw, vh, 0, 0);
      printf("resized to %dx%d\n", vw, vh);
    }
    glViewport(0, 0, vw, vh);
    glClearColor((float)frame / FRAMES, 0.25f, 0.75f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!eglSwapBuffers(display, egl_surface)) {
      fprintf(stderr, "eglSwapBuffers failed: 0x%x\n", eglGetError());
      return 1;
    }
    wl_display_dispatch_pending(p.display);
  }
  printf("GLES2-PROBE-OK frames=%d\n", FRAMES);
  eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  eglDestroySurface(display, egl_surface);
  eglDestroyContext(display, context);
  eglTerminate(display);
  wl_egl_window_destroy(egl_window);
  xdg_toplevel_destroy(toplevel);
  xdg_surface_destroy(xdg_surface);
  wl_surface_destroy(surface);
  wl_display_disconnect(p.display);
  return 0;
}
