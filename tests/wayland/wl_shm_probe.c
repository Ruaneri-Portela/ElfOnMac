/* Minimal Wayland client probe: connects to the compositor, enumerates
 * globals, creates an xdg_toplevel and commits one wl_shm buffer. Every
 * milestone is printed so a run can be checked without looking at the screen.
 *
 * Build with tests/wayland/build.sh (cross-compiled for the guest root). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <wayland-client.h>

#include "xdg-shell-client-protocol.h"

#define WIDTH 320
#define HEIGHT 200

struct probe {
  struct wl_display *display;
  struct wl_registry *registry;
  struct wl_compositor *compositor;
  struct wl_shm *shm;
  struct xdg_wm_base *wm_base;
  struct wl_seat *seat;
  struct wl_output *output;
  int configured;
  int shm_formats;
};

static void shm_format(void *data, struct wl_shm *shm, uint32_t format) {
  struct probe *p = data;
  (void)shm;
  printf("shm.format 0x%x\n", format);
  p->shm_formats++;
}

static const struct wl_shm_listener shm_listener = {.format = shm_format};

static void wm_base_ping(void *data, struct xdg_wm_base *wm_base, uint32_t serial) {
  (void)data;
  xdg_wm_base_pong(wm_base, serial);
}

static const struct xdg_wm_base_listener wm_base_listener = {.ping = wm_base_ping};

static void xdg_surface_configure(void *data, struct xdg_surface *surface, uint32_t serial) {
  struct probe *p = data;
  xdg_surface_ack_configure(surface, serial);
  p->configured = 1;
}

static const struct xdg_surface_listener xdg_surface_listener = {
    .configure = xdg_surface_configure};

static void toplevel_configure(void *data, struct xdg_toplevel *toplevel, int32_t w,
                              int32_t h, struct wl_array *states) {
  (void)data, (void)toplevel, (void)states;
  printf("toplevel.configure %dx%d\n", w, h);
}

static void toplevel_close(void *data, struct xdg_toplevel *toplevel) {
  (void)data, (void)toplevel;
  printf("toplevel.close\n");
}

static const struct xdg_toplevel_listener toplevel_listener = {
    .configure = toplevel_configure, .close = toplevel_close};

static void registry_global(void *data, struct wl_registry *registry, uint32_t name,
                           const char *interface, uint32_t version) {
  struct probe *p = data;
  printf("global %s v%u\n", interface, version);
  if (!strcmp(interface, wl_compositor_interface.name))
    p->compositor =
        wl_registry_bind(registry, name, &wl_compositor_interface, version < 4 ? version : 4);
  else if (!strcmp(interface, wl_shm_interface.name)) {
    p->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    wl_shm_add_listener(p->shm, &shm_listener, p);
  } else if (!strcmp(interface, xdg_wm_base_interface.name)) {
    p->wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
    xdg_wm_base_add_listener(p->wm_base, &wm_base_listener, p);
  } else if (!strcmp(interface, wl_seat_interface.name))
    p->seat = wl_registry_bind(registry, name, &wl_seat_interface, version < 5 ? version : 5);
  else if (!strcmp(interface, wl_output_interface.name))
    p->output = wl_registry_bind(registry, name, &wl_output_interface, 1);
}

static void registry_global_remove(void *data, struct wl_registry *registry, uint32_t name) {
  (void)data, (void)registry, (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global, .global_remove = registry_global_remove};

static struct wl_buffer *make_shm_buffer(struct probe *p) {
  int stride = WIDTH * 4, size = stride * HEIGHT;
  int fd = memfd_create("eom-wl-shm-probe", MFD_CLOEXEC);
  if (fd < 0) {
    fprintf(stderr, "memfd_create: %s\n", strerror(errno));
    return NULL;
  }
  if (ftruncate(fd, size) < 0) {
    fprintf(stderr, "ftruncate: %s\n", strerror(errno));
    close(fd);
    return NULL;
  }
  uint32_t *pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (pixels == MAP_FAILED) {
    fprintf(stderr, "mmap: %s\n", strerror(errno));
    close(fd);
    return NULL;
  }
  for (int y = 0; y < HEIGHT; y++)
    for (int x = 0; x < WIDTH; x++)
      pixels[y * WIDTH + x] = ((uint32_t)(x * 255 / WIDTH) << 16) |
                             ((uint32_t)(y * 255 / HEIGHT) << 8) | 0x40;
  struct wl_shm_pool *pool = wl_shm_create_pool(p->shm, fd, size);
  struct wl_buffer *buffer =
      wl_shm_pool_create_buffer(pool, 0, WIDTH, HEIGHT, stride, WL_SHM_FORMAT_XRGB8888);
  wl_shm_pool_destroy(pool);
  munmap(pixels, size);
  close(fd);
  return buffer;
}

int main(void) {
  struct probe p = {0};
  p.display = wl_display_connect(NULL);
  if (!p.display) {
    fprintf(stderr, "wl_display_connect failed: %s\n", strerror(errno));
    return 1;
  }
  printf("connected display=%p\n", (void *)p.display);
  p.registry = wl_display_get_registry(p.display);
  wl_registry_add_listener(p.registry, &registry_listener, &p);
  if (wl_display_roundtrip(p.display) < 0) {
    fprintf(stderr, "roundtrip(globals): %s\n", strerror(errno));
    return 1;
  }
  if (!p.compositor || !p.shm || !p.wm_base) {
    fprintf(stderr, "missing globals: compositor=%p shm=%p xdg_wm_base=%p\n",
            (void *)p.compositor, (void *)p.shm, (void *)p.wm_base);
    return 1;
  }
  printf("globals ok compositor=%p shm=%p wm_base=%p seat=%p output=%p formats=%d\n",
         (void *)p.compositor, (void *)p.shm, (void *)p.wm_base, (void *)p.seat,
         (void *)p.output, p.shm_formats);

  struct wl_surface *surface = wl_compositor_create_surface(p.compositor);
  struct xdg_surface *xdg_surface = xdg_wm_base_get_xdg_surface(p.wm_base, surface);
  xdg_surface_add_listener(xdg_surface, &xdg_surface_listener, &p);
  struct xdg_toplevel *toplevel = xdg_surface_get_toplevel(xdg_surface);
  xdg_toplevel_add_listener(toplevel, &toplevel_listener, &p);
  xdg_toplevel_set_title(toplevel, "ElfOnMac Wayland probe");
  xdg_toplevel_set_app_id(toplevel, "dev.elfonmac.wl-probe");
  wl_surface_commit(surface);
  printf("surface+role committed, waiting configure\n");

  for (int i = 0; i < 20 && !p.configured; i++)
    if (wl_display_dispatch(p.display) < 0)
      break;
  if (!p.configured) {
    fprintf(stderr, "no xdg_surface.configure received\n");
    return 1;
  }
  printf("configured\n");
  struct wl_buffer *buffer = make_shm_buffer(&p);
  if (!buffer)
    return 1;
  wl_surface_attach(surface, buffer, 0, 0);
  wl_surface_damage_buffer(surface, 0, 0, WIDTH, HEIGHT);
  wl_surface_commit(surface);
  printf("buffer attached and committed\n");

  for (int i = 0; i < 10; i++)
    wl_display_dispatch_pending(p.display);
  if (wl_display_roundtrip(p.display) < 0) {
    fprintf(stderr, "roundtrip(final): %s\n", strerror(errno));
    return 1;
  }
  printf("PROBE-OK\n");
  wl_buffer_destroy(buffer);
  xdg_toplevel_destroy(toplevel);
  xdg_surface_destroy(xdg_surface);
  wl_surface_destroy(surface);
  wl_display_disconnect(p.display);
  return 0;
}
