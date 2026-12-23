/* Host regression for the shared X11 presenter.
 *
 * Runs against the local X server (XQuartz here). Skips cleanly when no
 * display is available, so CI without X still passes.
 * Covers: multiple windows, resize, RGBA and bottom-up formats, pixel
 * correctness through XGetImage, the fd MIT-SHM transport above the 4 MiB
 * SysV limit, ring reuse and teardown. Also prints real transport
 * benchmarks (never asserted, no invented numbers).
 */
#include "eom/x11_present.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static Display *dpy;
static int failures;

#define CHECK(cond, ...)                     \
  do {                                       \
    if (!(cond)) {                           \
      failures++;                            \
      fprintf(stderr, "FAIL: " __VA_ARGS__);  \
      fprintf(stderr, "\n");                  \
    }                                        \
  } while (0)

static uint64_t now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void fill_rgba(uint8_t *p, int w, int h, int seed) {
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      uint8_t *q = p + ((size_t)y * w + x) * 4;
      q[0] = (uint8_t)((x * 7 + seed * 31) & 0xff);
      q[1] = (uint8_t)((y * 5 + seed * 17) & 0xff);
      q[2] = (uint8_t)(((x + y) * 3 + seed) & 0xff);
      q[3] = 0xff;
    }
}

/* OpenGL order: row 0 is the bottom of the image. */
static void fill_rgba_bottomup(uint8_t *p, int w, int h, int seed) {
  fill_rgba(p, w, h, seed);
  for (int y = 0; y < h / 2; y++) {
    uint8_t *a = p + (size_t)y * w * 4;
    uint8_t *b = p + (size_t)(h - 1 - y) * w * 4;
    for (int x = 0; x < w * 4; x++) {
      uint8_t t = a[x];
      a[x] = b[x];
      b[x] = t;
    }
  }
}

static int channel(unsigned long mask, unsigned long pixel) {
  if (!mask)
    return 0;
  unsigned shift = (unsigned)__builtin_ctzl(mask);
  unsigned long range = mask >> shift;
  return (int)(((pixel & mask) >> shift) * 255 / range);
}

/* Compares the window against the expected top-down RGBA buffer. */
static int verify(Window win, int w, int h, const uint8_t *rgba, const char *tag) {
  int ew = w; /* expected buffer stride, before any drawable clamp */
  XWindowAttributes a;
  if (XGetWindowAttributes(dpy, win, &a)) {
    /* A window manager may have constrained the size: read only what the
     * drawable really has, matching the presenter's clamp policy. */
    if (a.width < w)
      w = a.width;
    if (a.height < h)
      h = a.height;
  }
  if (w <= 0 || h <= 0) {
    fprintf(stderr, "FAIL: %s empty drawable\n", tag);
    failures++;
    return 0;
  }
  XImage *img = XGetImage(dpy, win, 0, 0, (unsigned)w, (unsigned)h, AllPlanes, ZPixmap);
  if (!img) {
    fprintf(stderr, "FAIL: XGetImage %s\n", tag);
    failures++;
    return 0;
  }
  int bad = 0;
  for (int y = 0; y < h && bad < 4; y += 7) {
    for (int x = 0; x < w && bad < 4; x += 5) {
      unsigned long px = XGetPixel(img, x, y);
      const uint8_t *e = rgba + ((size_t)y * ew + x) * 4;
      int r = channel(img->red_mask, px);
      int g = channel(img->green_mask, px);
      int b = channel(img->blue_mask, px);
      if (abs(r - e[0]) > 2 || abs(g - e[1]) > 2 || abs(b - e[2]) > 2) {
        fprintf(stderr, "FAIL: %s at %d,%d got %d,%d,%d want %d,%d,%d\n", tag, x, y, r,
                g, b, e[0], e[1], e[2]);
        bad++;
        failures++;
      }
    }
  }
  XDestroyImage(img);
  return bad == 0;
}

static Window make_window(int w, int h) {
  /* Unredirected test windows: the XQuartz window manager leaves a black
   * 15x15 resize corner inside the drawable, which corrupts pixel reads. */
  XSetWindowAttributes ova;
  ova.override_redirect = True;
  Window win = XCreateWindow(dpy, DefaultRootWindow(dpy), 0, 0, (unsigned)w,
                             (unsigned)h, 0, CopyFromParent, InputOutput,
                             CopyFromParent, CWOverrideRedirect, &ova);
  XMapWindow(dpy, win);
  XSync(dpy, False);
  /* XQuartz maps through the WindowServer asynchronously: wait until the
   * window is actually viewable before reading pixels from it. */
  for (int i = 0; i < 100; i++) {
    XWindowAttributes a;
    if (XGetWindowAttributes(dpy, win, &a) && a.map_state == IsViewable)
      break;
    struct timespec ts = {0, 10 * 1000 * 1000};
    nanosleep(&ts, NULL);
    XSync(dpy, False);
  }
  return win;
}

/* Presents the same frame twice: with ring=1 the second present waits for
 * the server to release the first slot, so the pixels are already visible
 * when it returns. */
static int present_synced(Window win, const uint8_t *px, int w, int h, int fmt) {
  int ok = eom_x11_present_window_fmt(dpy, win, px, (uint32_t)w, (uint32_t)h,
                                     (uint32_t)w * 4, fmt);
  ok = eom_x11_present_window_fmt(dpy, win, px, (uint32_t)w, (uint32_t)h,
                                 (uint32_t)w * 4, fmt) && ok;
  XSync(dpy, False);
  return ok;
}

static int compare_u64(const void *a, const void *b) {
  uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
  return x < y ? -1 : x > y;
}

static void benchmark(const char *label, int w, int h, int frames, int mode,
                      int buffers) {
  Window win = make_window(w, h);
  eom_x11_present_configure(mode, buffers);
  uint8_t *px = malloc((size_t)w * h * 4);
  uint64_t *samples = calloc((size_t)frames, sizeof(*samples));
  if (!px || !samples) {
    free(px);
    free(samples);
    return;
  }
  fill_rgba(px, w, h, 3);
  /* Warm-up also forces the transport setup (SHM attach or fallback). */
  for (int i = 0; i < 5; i++)
    eom_x11_present_window_fmt(dpy, win, px, (uint32_t)w, (uint32_t)h, (uint32_t)w * 4,
                              EOM_X11_FMT_RGBA);
  XSync(dpy, False);
  uint64_t t0 = now_ns();
  int ok = 0;
  for (int i = 0; i < frames; i++) {
    uint64_t t = now_ns();
    ok += eom_x11_present_window_fmt(dpy, win, px, (uint32_t)w, (uint32_t)h,
                                    (uint32_t)w * 4, EOM_X11_FMT_RGBA);
    samples[i] = now_ns() - t;
  }
  uint64_t t1 = now_ns();
  XSync(dpy, False);
  const char *backend = eom_x11_present_backend(dpy, win);
  double ms = (double)(t1 - t0) / 1e6 / frames;
  double mb = (double)w * h * 4 * frames / (1024.0 * 1024.0);
  double secs = (double)(t1 - t0) / 1e9;
  qsort(samples, (size_t)frames, sizeof(*samples), compare_u64);
  double p50 = (double)samples[frames * 50 / 100] / 1e6;
  double p95 = (double)samples[frames * 95 / 100] / 1e6;
  double p99 = (double)samples[frames * 99 / 100] / 1e6;
  printf("[x11-present bench] %-22s %4dx%-4d %-9s ring=%d frames=%d ok=%d "
         "%.3f ms/frame p50=%.3f p95=%.3f p99=%.3f %.1f MiB/s\n",
         label, w, h, backend, buffers, frames, ok, ms, p50, p95, p99,
         mb / (secs > 0 ? secs : 1));
  eom_x11_present_configure(EOM_PRESENT_AUTO, 2);
  XDestroyWindow(dpy, win);
  XSync(dpy, False);
  free(samples);
  free(px);
}

int main(void) {
  dpy = XOpenDisplay(NULL);
  if (!dpy) {
    printf("x11_present: SKIP (no X display)\n");
    return 77;
  }
  int screen_w = DisplayWidth(dpy, DefaultScreen(dpy));
  int screen_h = DisplayHeight(dpy, DefaultScreen(dpy));
  printf("x11_present: display %dx%d\n", screen_w, screen_h);

  /* ---- correctness, ring 1 so presents are serialized ---- */
  eom_x11_present_configure(EOM_PRESENT_AUTO, 1);
  const int cw = 320, ch = 240;
  Window win = make_window(cw, ch);
  uint8_t *top = malloc((size_t)cw * ch * 4);
  uint8_t *bot = malloc((size_t)cw * ch * 4);
  uint8_t *exp = malloc((size_t)cw * ch * 4);
  fill_rgba(top, cw, ch, 1);
  CHECK(present_synced(win, top, cw, ch, EOM_X11_FMT_RGBA), "present RGBA");
  verify(win, cw, ch, top, "RGBA");
  fill_rgba(exp, cw, ch, 2);
  fill_rgba_bottomup(bot, cw, ch, 2);
  CHECK(present_synced(win, bot, cw, ch, EOM_X11_FMT_RGBA_BOTTOMUP),
        "present RGBA bottom-up");
  verify(win, cw, ch, exp, "RGBA bottom-up");

  /* ---- resize (a window manager may apply it asynchronously) ---- */
  const int rw = 480, rh = 360;
  XResizeWindow(dpy, win, (unsigned)rw, (unsigned)rh);
  XSync(dpy, False);
  for (int i = 0; i < 200; i++) {
    XWindowAttributes a;
    if (XGetWindowAttributes(dpy, win, &a) && a.width == rw && a.height == rh)
      break;
    struct timespec ts = {0, 10 * 1000 * 1000};
    nanosleep(&ts, NULL);
    XSync(dpy, False);
  }
  uint8_t *rz = malloc((size_t)rw * rh * 4);
  fill_rgba(rz, rw, rh, 4);
  CHECK(present_synced(win, rz, rw, rh, EOM_X11_FMT_RGBA), "present after resize");
  verify(win, rw, rh, rz, "resize");

  /* ---- second window, independent ring ---- */
  Window win2 = make_window(cw, ch);
  /* XGetImage on an obscured window has undefined pixels in X11. Keep the
   * two small test drawables disjoint when the screen permits it. */
  if (screen_w >= rw + cw + 64) {
    XMoveWindow(dpy, win, 0, 0);
    XMoveWindow(dpy, win2, rw + 48, 0);
    XSync(dpy, False);
  }
  uint8_t *top2 = malloc((size_t)cw * ch * 4);
  fill_rgba(top2, cw, ch, 9);
  CHECK(present_synced(win, rz, rw, rh, EOM_X11_FMT_RGBA), "window 1");
  CHECK(present_synced(win2, top2, cw, ch, EOM_X11_FMT_RGBA), "window 2");
  /* A window manager may ignore the placement. Raise and repaint each
   * drawable before readback; still alternate between independent rings. */
  XRaiseWindow(dpy, win);
  XSync(dpy, False);
  CHECK(present_synced(win, rz, rw, rh, EOM_X11_FMT_RGBA), "window 1 raised");
  verify(win, rw, rh, rz, "multi-window 1");
  XRaiseWindow(dpy, win2);
  XSync(dpy, False);
  CHECK(present_synced(win2, top2, cw, ch, EOM_X11_FMT_RGBA), "window 2 raised");
  verify(win2, cw, ch, top2, "multi-window 2");

  /* ---- 1080p: larger than the 4 MiB SysV shmmax ---- */
  int hw = 1920, hh = 1080;
  int check_hw = screen_w >= hw && screen_h >= hh;
  if (!check_hw) {
    hw = screen_w & ~7;
    hh = screen_h & ~7;
  }
  if (hw >= 64 && hh >= 64) {
    Window big = make_window(hw, hh);
    uint8_t *bp = malloc((size_t)hw * hh * 4);
    fill_rgba(bp, hw, hh, 7);
    CHECK(present_synced(big, bp, hw, hh, EOM_X11_FMT_RGBA), "present %dx%d", hw, hh);
    const char *backend = eom_x11_present_backend(dpy, big);
    printf("x11_present: %dx%d backend=%s (SysV shmmax is 4 MiB)\n", hw, hh, backend);
    verify(big, hw, hh, bp, "large window");
    XDestroyWindow(dpy, big);
    XSync(dpy, False);
    free(bp);
  }

  /* ---- teardown with pending work ---- */
  XDestroyWindow(dpy, win2);
  XDestroyWindow(dpy, win);
  XSync(dpy, False);
  free(top);
  free(bot);
  free(rz);
  free(top2);
  eom_x11_present_shutdown();

  /* ---- transport benchmarks (real measured numbers, not asserted) ---- */
  benchmark("720p shmfd", 1280, 720, 120, EOM_PRESENT_AUTO, 2);
  benchmark("1080p shmfd ring2", 1920, 1080, 90, EOM_PRESENT_AUTO, 2);
  benchmark("1080p shmfd ring3", 1920, 1080, 90, EOM_PRESENT_AUTO, 3);
  benchmark("1440p shmfd", 2560, 1440, 45, EOM_PRESENT_AUTO, 2);
  benchmark("4K shmfd", 3840, 2160, 24, EOM_PRESENT_AUTO, 2);
  /* Compatibility transport, same sizes: the before/after comparison. */
  benchmark("720p xputimage", 1280, 720, 120, EOM_PRESENT_XPUTIMAGE, 2);
  benchmark("1080p xputimage", 1920, 1080, 90, EOM_PRESENT_XPUTIMAGE, 2);
  benchmark("1440p xputimage", 2560, 1440, 45, EOM_PRESENT_XPUTIMAGE, 2);
  benchmark("4K xputimage", 3840, 2160, 24, EOM_PRESENT_XPUTIMAGE, 2);

  /* ---- forced SysV MIT-SHM transport (EOM_SHMFD=0) ---- */
  eom_x11_present_shutdown();
  setenv("EOM_SHMFD", "0", 1);
  eom_x11_present_configure(EOM_PRESENT_AUTO, 1);
  Window win_sysv = make_window(cw, ch);
  uint8_t *sv = malloc((size_t)cw * ch * 4);
  fill_rgba(sv, cw, ch, 11);
  CHECK(present_synced(win_sysv, sv, cw, ch, EOM_X11_FMT_RGBA), "present SysV MIT-SHM");
  printf("x11_present: %dx%d forced EOM_SHMFD=0 backend=%s\n", cw, ch,
         eom_x11_present_backend(dpy, win_sysv));
  verify(win_sysv, cw, ch, sv, "SysV MIT-SHM");
  XDestroyWindow(dpy, win_sysv);
  XSync(dpy, False);
  free(sv);
  unsetenv("EOM_SHMFD");

  /* Presenter resources use the X Display: release them before closing it.
   * The atexit handler is a safety net for the guest's _exit paths. */
  eom_x11_present_shutdown();
  XCloseDisplay(dpy);
  if (failures) {
    fprintf(stderr, "x11_present: %d failure(s)\n", failures);
    return 1;
  }
  printf("x11_present: ok\n");
  return 0;
}
