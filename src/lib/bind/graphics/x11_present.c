/*
 * x11_present.c - apresentacao de frames RGBA na janela X11.
 *
 * Caminho rapido: MIT-SHM com um anel limitado de imagens compartilhadas.
 * Fallback: XImage reutilizavel + XPutImage. Toda a conversao de formato,
 * cache por janela e contabilidade de completions ficam aqui, para GL,
 * Vulkan e OpenCL usarem o mesmo transporte.
 *
 * MIT-SHM remove apenas o payload de pixels do protocolo X11; nao remove
 * o readback da GPU nem as copias internas do XQuartz.
 *
 * Com MIT-SHM 1.2 o transporte usa descritores de arquivo em vez de SysV,
 * fugindo do limite de 4 MiB por segmento do macOS. O fd vem de
 * xcb_shm_create_segment (o servidor aloca) ou de um arquivo nosso via
 * xcb_shm_attach_fd. O XCB usa uma conexao propria: a libX11 nao acompanha
 * os numeros de sequencia de requests feitos por XCB na mesma conexao.
 */
#include "x11_present.h"

#include "gpu_caps.h"

#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <time.h>
#include <unistd.h>

#ifdef EOM_HAVE_XCB_SHM
#include <fcntl.h>
#include <sys/mman.h>
#include <xcb/shm.h>
#include <xcb/xcb.h>
#endif

#define PRESENT_MAX_WINDOWS 8
#define PRESENT_MAX_SLOTS 3
#define PRESENT_SLOT_FREE 0
#define PRESENT_SLOT_IN_FLIGHT 1

typedef struct {
  int state;
  XImage *image;
  XShmSegmentInfo shm;
  int shm_attached;
} present_slot;

#ifdef EOM_HAVE_XCB_SHM
typedef struct {
  int state;
  xcb_shm_seg_t seg;
  void *addr;
  size_t size;
  int fd;
} present_xcb_slot;

typedef struct {
  xcb_gcontext_t gc;
  uint8_t completion_event;
  int slots;
  unsigned long red_mask, green_mask, blue_mask;
  present_xcb_slot slot[PRESENT_MAX_SLOTS];
} present_xcb;
#endif

typedef struct {
  Display *dpy;
  Window win;
  Visual *visual;
  int depth;
  int width, height;
  GC gc;
  int shm_ok; /* 1 anexado, 0 indisponivel */
  int slots;
  present_slot slot[PRESENT_MAX_SLOTS];
#ifdef EOM_HAVE_XCB_SHM
  present_xcb xcb;
  int xcb_ok;
#endif
  uint64_t last_used;
  int reported;
  pid_t owner; /* segmentos SysV sao por processo; filhos do fork nao mexem */
} present_window;

static present_window g_windows[PRESENT_MAX_WINDOWS];
static pthread_mutex_t g_present_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_atexit_registered;
static int g_mode = EOM_PRESENT_AUTO;
static int g_buffers = 2;
static int g_shm_event = -1;
/* -1 desconhecido, 0 servidor nao envia ShmCompletion, 1 envia. */
static int g_shm_completion = -1;
static uint64_t g_tick;
#ifdef EOM_HAVE_XCB_SHM
static xcb_connection_t *g_xcb;
/* Tracked separately: the XCB transport has its own connection and event
 * queue, so its completion state must not feed the Xlib reuse decision. */
static int g_xcb_shm_completion = -1;
#endif

static int completion_state(void) {
#ifdef EOM_HAVE_XCB_SHM
  if (g_xcb_shm_completion == 1)
    return 1;
#endif
  return g_shm_completion;
}

static struct {
  unsigned long frames, shm_frames, fd_frames, put_frames, in_flight_waits, errors;
  uint64_t convert_ns, enqueue_ns, pixel_bytes;
  uint64_t last_report;
} g_stats;

static uint64_t now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int metrics_on(void) { return getenv("EOM_PRESENT_METRICS") != NULL; }

void eom_x11_present_metrics(void) {
  if (!metrics_on() || !g_stats.frames)
    return;
  double conv_ms = (double)g_stats.convert_ns / 1e6 / (double)g_stats.frames;
  double enq_ms = (double)g_stats.enqueue_ns / 1e6 / (double)g_stats.frames;
  fprintf(stderr,
          "[X11-PRESENT] frames=%lu shmfd=%lu shm=%lu put=%lu waits=%lu errors=%lu "
          "convert_ms=%.2f enqueue_ms=%.2f pixel_mb=%.1f completion=%d\n",
          g_stats.frames, g_stats.fd_frames, g_stats.shm_frames, g_stats.put_frames,
          g_stats.in_flight_waits, g_stats.errors, conv_ms, enq_ms,
          (double)g_stats.pixel_bytes / (1024.0 * 1024.0), completion_state());
  g_stats.last_report = g_stats.frames;
}

static void metrics_maybe_report(void) {
  if (!metrics_on())
    return;
  const char *every = getenv("EOM_PRESENT_METRICS_EVERY");
  unsigned long n = every ? strtoul(every, NULL, 10) : 300;
  if (n && g_stats.frames - g_stats.last_report >= n)
    eom_x11_present_metrics();
}

void eom_x11_present_configure(int mode, int buffers) {
  if (mode >= EOM_PRESENT_AUTO && mode <= EOM_PRESENT_XPUTIMAGE)
    g_mode = mode;
  if (buffers >= 1 && buffers <= PRESENT_MAX_SLOTS)
    g_buffers = buffers;
}

/* XSetErrorHandler e global: as chamadas de setup ficam serializadas pelo
 * mutex do presenter e o handler anterior e restaurado em seguida. */
static int g_xerror;
static int present_error_handler(Display *dpy, XErrorEvent *ev) {
  (void)dpy;
  g_xerror = ev->error_code;
  return 0;
}

static int present_size_ok(uint32_t width, uint32_t height) {
  return width && height && width <= 16384 && height <= 16384 &&
         (uint64_t)width * height <= (uint64_t)1 << 28;
}

static void shm_slot_release(Display *dpy, present_slot *s) {
  if (s->shm_attached) {
    XShmDetach(dpy, &s->shm);
    s->shm_attached = 0;
  }
  if (s->image) {
    if (s->shm.shmaddr)
      s->image->data = NULL; /* o ponteiro vem de shmat, nao de malloc */
    XDestroyImage(s->image); /* no fallback o Xlib libera o calloc */
    s->image = NULL;
  }
  if (s->shm.shmaddr) {
    shmdt(s->shm.shmaddr);
    s->shm.shmaddr = NULL;
  }
  if (s->shm.shmid >= 0) {
    shmctl(s->shm.shmid, IPC_RMID, NULL);
    s->shm.shmid = -1;
  }
  s->state = PRESENT_SLOT_FREE;
}

#ifdef EOM_HAVE_XCB_SHM
static void xcb_slot_release(present_xcb_slot *s) {
  if (s->seg && g_xcb) {
    xcb_shm_detach(g_xcb, s->seg);
    s->seg = 0;
  }
  if (s->addr) {
    munmap(s->addr, s->size);
    s->addr = NULL;
  }
  if (s->fd >= 0) {
    close(s->fd);
    s->fd = -1;
  }
  s->state = PRESENT_SLOT_FREE;
}

static void xcb_release(present_xcb *t) {
  for (int i = 0; i < PRESENT_MAX_SLOTS; i++)
    xcb_slot_release(&t->slot[i]);
  if (t->gc && g_xcb) {
    xcb_free_gc(g_xcb, t->gc);
    t->gc = 0;
  }
  t->slots = 0;
}
#endif

static void window_destroy(present_window *w) {
  if (!w->dpy)
    return;
  if (w->gc) {
    XFreeGC(w->dpy, w->gc);
    w->gc = 0;
  }
  for (int i = 0; i < PRESENT_MAX_SLOTS; i++)
    shm_slot_release(w->dpy, &w->slot[i]);
#ifdef EOM_HAVE_XCB_SHM
  if (w->xcb_ok)
    xcb_release(&w->xcb);
#endif
  memset(w, 0, sizeof(*w));
}

/* Segmentos SysV sobrevivem ao processo: libere os deste pid na saida.
 * Filhos de fork herdam o estado, mas nao podem remover o segmento do pai. */
void eom_x11_present_shutdown(void) {
  pthread_mutex_lock(&g_present_lock);
  for (int i = 0; i < PRESENT_MAX_WINDOWS; i++) {
    present_window *w = &g_windows[i];
    if (w->dpy && w->owner == getpid())
      window_destroy(w);
  }
#ifdef EOM_HAVE_XCB_SHM
  if (g_xcb) {
    xcb_disconnect(g_xcb);
    g_xcb = NULL;
  }
#endif
  pthread_mutex_unlock(&g_present_lock);
}

static void present_atexit(void) { eom_x11_present_shutdown(); }

/* Consome ShmCompletion do nosso anel. Devolve quantos eventos foram
 * tratados. */
static int drain_locked(Display *dpy) {
  if (g_shm_event < 0)
    return 0;
  int handled = 0;
  XEvent ev;
  while (XCheckTypedEvent(dpy, g_shm_event + ShmCompletion, &ev)) {
    XShmCompletionEvent *se = (XShmCompletionEvent *)&ev;
    handled++;
    for (int i = 0; i < PRESENT_MAX_WINDOWS; i++) {
      present_window *w = &g_windows[i];
      if (!w->dpy)
        continue;
      for (int k = 0; k < w->slots; k++) {
        present_slot *s = &w->slot[k];
        if (s->state == PRESENT_SLOT_IN_FLIGHT && s->shm.shmseg == se->shmseg) {
          s->state = PRESENT_SLOT_FREE;
          break;
        }
      }
    }
  }
  if (handled)
    g_shm_completion = 1;
  return handled;
}

static int shm_setup_locked(Display *dpy, present_window *w, int slots) {
  if (g_mode == EOM_PRESENT_XPUTIMAGE)
    return 0;
  if (!XShmQueryExtension(dpy))
    return 0;
  g_shm_event = XShmGetEventBase(dpy);
  if (g_shm_event < 0)
    return 0;

  const char *why = NULL;
  int attached = 0;
  for (int i = 0; i < slots; i++) {
    present_slot *s = &w->slot[i];
    XShmSegmentInfo *si = &s->shm;
    si->shmid = -1;
    s->image = XShmCreateImage(dpy, w->visual, (unsigned)w->depth, ZPixmap, NULL, si,
                              (unsigned)w->width, (unsigned)w->height);
    if (!s->image) {
      why = "XShmCreateImage";
      goto fail;
    }
    size_t size = (size_t)s->image->bytes_per_line * (size_t)w->height;
    if (!size || size > ((size_t)1 << 30)) {
      why = "size";
      goto fail;
    }
    si->shmid = shmget(IPC_PRIVATE, size, IPC_CREAT | 0600);
    if (si->shmid < 0) {
      why = "shmget";
      goto fail;
    }
    si->shmaddr = (char *)shmat(si->shmid, NULL, 0);
    if (si->shmaddr == (char *)-1) {
      si->shmaddr = NULL;
      why = "shmat";
      goto fail;
    }
    si->readOnly = False;
    s->image->data = si->shmaddr;
    XErrorHandler old = XSetErrorHandler(present_error_handler);
    g_xerror = 0;
    XShmAttach(dpy, si);
    XSync(dpy, False);
    XSetErrorHandler(old);
    if (g_xerror) {
      why = "XShmAttach";
      goto fail;
    }
    /* Marca o segmento para remocao imediata: ele vive enquanto houver
     * anexos (o nosso shmat e o do servidor X). Assim nao sobra lixo no
     * kernel quando o convidado sai por _exit ou e morto. */
    shmctl(si->shmid, IPC_RMID, NULL);
    si->shmid = -1;
    s->shm_attached = 1;
    s->state = PRESENT_SLOT_FREE;
    attached++;
  }
  w->slots = attached;
  return 1;
fail:
  {
    int saved_errno = errno;
    if (attached) {
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[X11-PRESENT] shm reduzido para %d buffer(es) em %ux%d: %s\n",
                attached, w->width, w->height, why ? why : "?");
    } else if (getenv("ELFONMAC_DEBUG") || metrics_on()) {
      fprintf(stderr, "[X11-PRESENT] shm indisponivel em %ux%d: %s (errno=%d)\n",
              w->width, w->height, why ? why : "?", saved_errno);
    }
    errno = saved_errno;
  }
  /* O slot que falhou e sempre slot[attached]: os anteriores anexaram. */
  shm_slot_release(dpy, &w->slot[attached]);
  if (!attached)
    return 0;
  w->slots = attached;
  return 1;
}

#ifdef EOM_HAVE_XCB_SHM
/* Abre (uma vez) a conexao XCB usada apenas pelo transporte de pixels.
 * A Xlib nao sabe dos requests feitos por XCB na mesma conexao, entao o
 * presenter nunca mistura as duas no mesmo canal. */
static xcb_connection_t *xcb_conn_locked(Display *dpy) {
  if (g_xcb)
    return g_xcb;
  const char *disp = DisplayString(dpy);
  if (!disp || !*disp)
    return NULL;
  const char *host_auth = getenv("EOM_X11_HOST_AUTHORITY");
  char *saved = NULL;
  int had_auth = getenv("XAUTHORITY") != NULL;
  if (host_auth && *host_auth) {
    const char *cur = getenv("XAUTHORITY");
    if (cur)
      saved = strdup(cur);
    setenv("XAUTHORITY", host_auth, 1);
  }
  int screen = 0;
  xcb_connection_t *c = xcb_connect(disp, &screen);
  if (host_auth && *host_auth) {
    if (saved)
      setenv("XAUTHORITY", saved, 1);
    else if (!had_auth)
      unsetenv("XAUTHORITY");
    free(saved);
  }
  if (!c || xcb_connection_has_error(c)) {
    if (c)
      xcb_disconnect(c);
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[X11-PRESENT] conexao XCB indisponivel para %s\n", disp);
    return NULL;
  }
  g_xcb = c;
  return c;
}

/* Verifica um request void pelo proximo reply da conexao XCB. */
static int xcb_sync_error_locked(xcb_connection_t *c, xcb_generic_error_t **out) {
  xcb_generic_error_t *err = NULL;
  free(xcb_get_input_focus_reply(c, xcb_get_input_focus(c), &err));
  if (out)
    *out = err;
  else
    free(err);
  return err == NULL;
}

static int xcb_slot_setup(xcb_connection_t *c, present_xcb_slot *s, size_t size) {
  xcb_shm_seg_t seg = xcb_generate_id(c);
  xcb_generic_error_t *err = NULL;
  xcb_shm_create_segment_reply_t *rep =
      xcb_shm_create_segment_reply(c, xcb_shm_create_segment(c, seg, (uint32_t)size, 0), &err);
  if (rep) {
    int *fds = xcb_shm_create_segment_reply_fds(c, rep);
    int fd = (fds && rep->nfd) ? dup(fds[0]) : -1;
    free(rep);
    if (fd >= 0) {
      void *addr = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
      if (addr != MAP_FAILED) {
        s->seg = seg;
        s->fd = fd;
        s->addr = addr;
        s->size = size;
        s->state = PRESENT_SLOT_FREE;
        return 1;
      }
      close(fd);
    }
    xcb_shm_detach(c, seg);
    xcb_sync_error_locked(c, NULL);
    return 0;
  }
  free(err);
  /* Servidor recusou ShmCreateSegment: tenta entregar um fd nosso. */
  const char *tmp = getenv("TMPDIR");
  char path[512];
  snprintf(path, sizeof(path), "%s/eom-shmfd-XXXXXX", tmp && *tmp ? tmp : "/tmp");
  int fd = mkstemp(path);
  if (fd < 0)
    return 0;
  unlink(path);
  if (ftruncate(fd, (off_t)size) != 0) {
    close(fd);
    return 0;
  }
  void *addr = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (addr == MAP_FAILED) {
    close(fd);
    return 0;
  }
  seg = xcb_generate_id(c);
  xcb_shm_attach_fd(c, seg, fd, 0);
  if (!xcb_sync_error_locked(c, NULL)) {
    munmap(addr, size);
    close(fd);
    return 0;
  }
  s->seg = seg;
  s->fd = fd;
  s->addr = addr;
  s->size = size;
  s->state = PRESENT_SLOT_FREE;
  return 1;
}

static int xcb_setup_locked(Display *dpy, present_window *w, XWindowAttributes *attr,
                           int slots) {
  if (g_mode == EOM_PRESENT_XPUTIMAGE)
    return 0;
  if (getenv("EOM_SHMFD") && !atoi(getenv("EOM_SHMFD")))
    return 0;
  /* O caminho rapido de conversao cobre depth 24 (32 bpp, LSBFirst). */
  if (attr->depth != 24)
    return 0;
  xcb_connection_t *c = xcb_conn_locked(dpy);
  if (!c)
    return 0;
  const struct xcb_query_extension_reply_t *ext = xcb_get_extension_data(c, &xcb_shm_id);
  if (!ext || !ext->present)
    return 0;
  xcb_shm_query_version_reply_t *ver =
      xcb_shm_query_version_reply(c, xcb_shm_query_version(c), NULL);
  if (!ver)
    return 0;
  int fd_ok = ver->major_version > 1 ||
              (ver->major_version == 1 && ver->minor_version >= 2);
  free(ver);
  if (!fd_ok)
    return 0;

  present_xcb *t = &w->xcb;
  memset(t, 0, sizeof(*t));
  for (int i = 0; i < PRESENT_MAX_SLOTS; i++) {
    t->slot[i].fd = -1;
    t->slot[i].state = PRESENT_SLOT_FREE;
  }
  t->completion_event = ext->first_event + XCB_SHM_COMPLETION;
  t->red_mask = attr->visual->red_mask;
  t->green_mask = attr->visual->green_mask;
  t->blue_mask = attr->visual->blue_mask;
  t->gc = xcb_generate_id(c);
  xcb_generic_error_t *err = xcb_request_check(c, xcb_create_gc(c, t->gc, w->win, 0, NULL));
  if (err) {
    free(err);
    t->gc = 0;
    return 0;
  }
  size_t size = (size_t)w->width * (size_t)w->height * 4;
  if (!size || size > ((size_t)1 << 30))
    return 0;
  int attached = 0;
  for (int i = 0; i < slots; i++) {
    if (!xcb_slot_setup(c, &t->slot[i], size))
      break;
    attached++;
  }
  t->slots = attached;
  if (!attached) {
    xcb_free_gc(c, t->gc);
    t->gc = 0;
    return 0;
  }
  return 1;
}

static void xcb_drain_locked(present_xcb *t) {
  if (!g_xcb)
    return;
  xcb_generic_event_t *ev;
  while ((ev = xcb_poll_for_event(g_xcb))) {
    if ((ev->response_type & 0x7f) == t->completion_event) {
      xcb_shm_completion_event_t *se = (xcb_shm_completion_event_t *)ev;
      if (g_xcb_shm_completion != 1) {
        g_xcb_shm_completion = 1;
        eom_gpu_caps_note_shm(1, 1);
      }
      for (int i = 0; i < t->slots; i++) {
        present_xcb_slot *s = &t->slot[i];
        if (s->state == PRESENT_SLOT_IN_FLIGHT && s->seg == se->shmseg) {
          s->state = PRESENT_SLOT_FREE;
          break;
        }
      }
    }
    free(ev);
  }
}

static present_xcb_slot *xcb_slot_acquire_locked(present_xcb *t) {
  xcb_drain_locked(t);
  for (int i = 0; i < t->slots; i++)
    if (t->slot[i].state == PRESENT_SLOT_FREE)
      return &t->slot[i];
  /* Anel cheio: o reply de GetInputFocus garante que o servidor processou
   * os PutImage anteriores; as completions ja estao na fila. */
  g_stats.in_flight_waits++;
  xcb_sync_error_locked(g_xcb, NULL);
  xcb_drain_locked(t);
  for (int i = 0; i < t->slots; i++)
    if (t->slot[i].state == PRESENT_SLOT_FREE)
      return &t->slot[i];
  /* O servidor pode nao entregar ShmCompletion (XQuartz em algumas versoes),
   * ou entregar so para parte dos segmentos, ou o proprio convidado pode
   * consumir os eventos na conexao compartilhada. Depois do reply do sync o
   * servidor processou todos os PutImage anteriores, logo ja leu os
   * segmentos e reutilizar e seguro. Mesma politica do caminho Xlib
   * (slot_acquire_locked). */
  if (g_xcb_shm_completion < 0) {
    g_xcb_shm_completion = 0;
    eom_gpu_caps_note_shm(1, 0);
  }
  for (int i = 0; i < t->slots; i++)
    if (t->slot[i].state == PRESENT_SLOT_IN_FLIGHT)
      t->slot[i].state = PRESENT_SLOT_FREE;
  for (int i = 0; i < t->slots; i++)
    if (t->slot[i].state == PRESENT_SLOT_FREE)
      return &t->slot[i];
  return NULL;
}
#endif /* EOM_HAVE_XCB_SHM */

static int window_setup_locked(Display *dpy, Window win, present_window *w) {
  XWindowAttributes attr;
  XErrorHandler old = XSetErrorHandler(present_error_handler);
  g_xerror = 0;
  Status ok = XGetWindowAttributes(dpy, win, &attr);
  XSync(dpy, False);
  XSetErrorHandler(old);
  if (!ok || g_xerror || attr.width <= 0 || attr.height <= 0)
    return 0;
  w->dpy = dpy;
  w->win = win;
  w->visual = attr.visual;
  w->depth = attr.depth;
  w->width = attr.width;
  w->height = attr.height;
  if (!present_size_ok((uint32_t)w->width, (uint32_t)w->height)) {
    window_destroy(w);
    return 0;
  }
  old = XSetErrorHandler(present_error_handler);
  g_xerror = 0;
  w->gc = XCreateGC(dpy, win, 0, NULL);
  XSync(dpy, False);
  XSetErrorHandler(old);
  if (!w->gc || g_xerror) {
    window_destroy(w);
    return 0;
  }
  int slots = g_buffers;
  if (slots < 1)
    slots = 1;
  if (slots > PRESENT_MAX_SLOTS)
    slots = PRESENT_MAX_SLOTS;
  w->slots = slots;
#ifdef EOM_HAVE_XCB_SHM
  w->xcb_ok = xcb_setup_locked(dpy, w, &attr, slots);
  if (w->xcb_ok) {
    w->slots = w->xcb.slots;
    eom_gpu_caps_note_shm(1, completion_state() == 1);
  }
#endif
  if (
#ifdef EOM_HAVE_XCB_SHM
      !w->xcb_ok &&
#endif
      1) {
    w->shm_ok = shm_setup_locked(dpy, w, slots);
    if (w->shm_ok)
      eom_gpu_caps_note_shm(1, g_shm_completion == 1);
    if (!w->shm_ok) {
      /* Um unico XImage reutilizavel no slot 0. */
      present_slot *s = &w->slot[0];
      s->shm.shmid = -1;
      s->image = XCreateImage(dpy, w->visual, (unsigned)w->depth, ZPixmap, 0, NULL,
                              (unsigned)w->width, (unsigned)w->height, 32, 0);
      if (!s->image) {
        window_destroy(w);
        return 0;
      }
      size_t size = (size_t)s->image->bytes_per_line * (size_t)w->height;
      s->image->data = calloc(1, size);
      if (!s->image->data) {
        s->image->data = NULL;
        XDestroyImage(s->image);
        s->image = NULL;
        window_destroy(w);
        return 0;
      }
      w->slots = 1;
    }
  }
  const char *backend =
#ifdef EOM_HAVE_XCB_SHM
      w->xcb_ok ? "xshm-fd" :
#endif
                  (w->shm_ok ? "xshm" : "xputimage");
  if (getenv("ELFONMAC_DEBUG") || metrics_on())
    fprintf(stderr,
            "[X11-PRESENT] win=%#llx backend=%s ring=%d %dx%d depth=%d\n",
            (unsigned long long)win, backend, w->slots, w->width, w->height,
            w->depth);
  w->reported = 1;
  return 1;
}

static present_window *window_get_locked(Display *dpy, Window win) {
  present_window *free_slot = NULL;
  present_window *oldest = &g_windows[0];
  for (int i = 0; i < PRESENT_MAX_WINDOWS; i++) {
    present_window *w = &g_windows[i];
    if (w->dpy && w->owner != getpid()) {
      /* Herdado por fork: os segmentos pertencem ao processo pai. */
      memset(w, 0, sizeof(*w));
    }
    if (w->dpy == dpy && w->win == win && w->width > 0)
      return w;
    if (!w->dpy && !free_slot)
      free_slot = w;
    if (w->last_used < oldest->last_used)
      oldest = w;
  }
  if (!free_slot) {
    free_slot = oldest;
    window_destroy(free_slot);
  }
  if (!window_setup_locked(dpy, win, free_slot))
    return NULL;
  free_slot->owner = getpid();
  if (!g_atexit_registered) {
    atexit(present_atexit);
    g_atexit_registered = 1;
  }
  free_slot->last_used = ++g_tick;
  return free_slot;
}

static int slot_acquire_locked(Display *dpy, present_window *w) {
  if (!w->shm_ok)
    return 0;
  drain_locked(dpy);
  for (int i = 0; i < w->slots; i++)
    if (w->slot[i].state == PRESENT_SLOT_FREE)
      return i;
  /* Anel cheio: espera o servidor consumir tudo. O XSync garante que os
   * requests anteriores foram processados; as completions ja estao na
   * fila e o drain as libera. */
  g_stats.in_flight_waits++;
  XSync(dpy, False);
  int completions = drain_locked(dpy);
  for (int i = 0; i < w->slots; i++)
    if (w->slot[i].state == PRESENT_SLOT_FREE)
      return i;
  /* Servidor que nunca envia ShmCompletion (XQuartz em algumas versoes):
   * depois do XSync o servidor ja leu os segmentos, entao reutilizar e
   * seguro. Com completion conhecido, nunca reutilize antes do evento. */
  if (g_shm_completion != 1 && !completions) {
    if (g_shm_completion < 0) {
      g_shm_completion = 0;
      eom_gpu_caps_note_shm(1, 0);
      if (getenv("ELFONMAC_DEBUG") || getenv("EOM_GPU_REPORT"))
        fprintf(stderr, "[X11-PRESENT] no ShmCompletion from server; "
                        "reusing slots after XSync\n");
    }
    for (int i = 0; i < w->slots; i++)
      if (w->slot[i].state == PRESENT_SLOT_IN_FLIGHT)
        w->slot[i].state = PRESENT_SLOT_FREE;
    for (int i = 0; i < w->slots; i++)
      if (w->slot[i].state == PRESENT_SLOT_FREE)
        return i;
  }
  return -1;
}

/* Converte o frame top-down para o formato do XImage, na posicao (dx,dy). */
static void convert_frame(const uint8_t *src_base, uint32_t stride, int format,
                          XImage *img, int width, int height, int dx, int dy) {
  int flip = format == EOM_X11_FMT_RGBA_BOTTOMUP;
  int fast = img->bits_per_pixel == 32 && img->byte_order == LSBFirst &&
             img->red_mask == 0xff0000 && img->green_mask == 0xff00 &&
             img->blue_mask == 0xff;
  for (int y = 0; y < height; y++) {
    uint32_t *dst = (uint32_t *)(void *)(img->data + (size_t)(y + dy) * img->bytes_per_line);
    const uint8_t *row = src_base + (size_t)(flip ? height - 1 - y : y) * stride;
    if (fast && format == EOM_X11_FMT_ARGB32) {
      memcpy(dst + dx, row, (size_t)width * 4);
    } else if (fast) {
      for (int x = 0; x < width; x++)
        dst[dx + x] = ((uint32_t)row[x * 4] << 16) | ((uint32_t)row[x * 4 + 1] << 8) |
                      (uint32_t)row[x * 4 + 2];
    } else {
      for (int x = 0; x < width; x++) {
        unsigned long v = 0;
        unsigned long masks[3] = {img->red_mask, img->green_mask, img->blue_mask};
        for (int c = 0; c < 3; c++) {
          unsigned long mask = masks[c];
          if (!mask)
            continue;
          unsigned shift = (unsigned)__builtin_ctzl(mask);
          unsigned long range = mask >> shift;
          unsigned src = format == EOM_X11_FMT_ARGB32
                             ? (uint32_t)((row[x * 4 + (2 - c)]))
                             : row[x * 4 + c];
          v |= ((src * range + 127) / 255 << shift) & mask;
        }
        XPutPixel(img, x + dx, y + dy, v);
      }
    }
  }
}

#ifdef EOM_HAVE_XCB_SHM
/* Alvo 32 bpp LSBFirst (depth 24); o transporte XCB so aceita esse caso.
 * dst_pitch e o pitch do segmento (largura da janela * 4). */
static void convert_to_xcb(const uint8_t *src_base, uint32_t stride, int format,
                           present_xcb *t, void *dst_base, unsigned dst_pitch,
                           int width, int height, int dx, int dy) {
  int flip = format == EOM_X11_FMT_RGBA_BOTTOMUP;
  int fast = t->red_mask == 0xff0000 && t->green_mask == 0xff00 && t->blue_mask == 0xff;
  for (int y = 0; y < height; y++) {
    uint32_t *dst =
        (uint32_t *)(void *)((uint8_t *)dst_base + (size_t)(y + dy) * dst_pitch + (size_t)dx * 4);
    const uint8_t *row = src_base + (size_t)(flip ? height - 1 - y : y) * stride;
    if (fast && format == EOM_X11_FMT_ARGB32) {
      memcpy(dst, row, (size_t)width * 4);
    } else if (fast) {
      for (int x = 0; x < width; x++)
        dst[x] = ((uint32_t)row[x * 4] << 16) | ((uint32_t)row[x * 4 + 1] << 8) |
                 (uint32_t)row[x * 4 + 2];
    } else {
      for (int x = 0; x < width; x++) {
        unsigned src[3];
        if (format == EOM_X11_FMT_ARGB32) {
          src[0] = row[x * 4 + 2];
          src[1] = row[x * 4 + 1];
          src[2] = row[x * 4];
        } else {
          src[0] = row[x * 4];
          src[1] = row[x * 4 + 1];
          src[2] = row[x * 4 + 2];
        }
        unsigned long masks[3] = {t->red_mask, t->green_mask, t->blue_mask};
        unsigned long v = 0;
        for (int c = 0; c < 3; c++) {
          unsigned long mask = masks[c];
          if (!mask)
            continue;
          unsigned shift = (unsigned)__builtin_ctzl(mask);
          unsigned long range = mask >> shift;
          v |= ((src[c] * range + 127) / 255 << shift) & mask;
        }
        dst[x] = (uint32_t)v;
      }
    }
  }
}
#endif

int eom_x11_present_window(Display *dpy, Window win, const uint8_t *rgba,
                          uint32_t width, uint32_t height) {
  return eom_x11_present_window_fmt(dpy, win, rgba, width, height, width * 4,
                                   EOM_X11_FMT_RGBA);
}

int eom_x11_present_window_fmt(Display *dpy, Window win, const uint8_t *rgba,
                              uint32_t width, uint32_t height, uint32_t stride,
                              int format) {
  return eom_x11_present_window_fmt_at(dpy, win, rgba, width, height, stride, format, 0, 0);
}

int eom_x11_present_window_fmt_at(Display *dpy, Window win, const uint8_t *rgba,
                                 uint32_t width, uint32_t height, uint32_t stride,
                                 int format, int dx, int dy) {
  if (!dpy || !win || !rgba || !present_size_ok(width, height) ||
      stride < width * 4 || dx < 0 || dy < 0)
    return 0;
  uint64_t t0 = now_ns();
  int ok = 0;
  const char *why = "ok";
  pthread_mutex_lock(&g_present_lock);
  present_window *w = window_get_locked(dpy, win);
  if (!w) {
    why = "no-window";
    goto out;
  }
  w->last_used = ++g_tick;
  /* Only a frame larger than the transport buffer forces a new window setup.
   * A smaller frame is clipped below: recreating on every size mismatch made
   * a viewport smaller than its window re-attach the SHM segments each frame,
   * so no ShmCompletion ever matched and the ring-full sync could block. */
  if (width + (uint32_t)dx > (uint32_t)w->width ||
      height + (uint32_t)dy > (uint32_t)w->height) {
    window_destroy(w);
    if (!window_setup_locked(dpy, win, w))
      goto out;
  }
#ifdef EOM_HAVE_XCB_SHM
  if (w->xcb_ok) {
    present_xcb_slot *s = xcb_slot_acquire_locked(&w->xcb);
    if (!s) {
      why = "no-xcb-slot";
      goto out;
    }
    /* A window manager may still not have applied a requested resize: never
     * write past the transport buffer. The overlapping region is the same
     * policy used by the GL present path. */
    uint32_t pw = width < (uint32_t)(w->width - dx) ? width : (uint32_t)(w->width - dx);
    uint32_t ph = height < (uint32_t)(w->height - dy) ? height : (uint32_t)(w->height - dy);
    if (!pw || !ph)
      goto out;
    convert_to_xcb(rgba, stride, format, &w->xcb, s->addr, (unsigned)w->width * 4,
                   (int)pw, (int)ph, dx, dy);
    uint64_t t1 = now_ns();
    s->state = PRESENT_SLOT_IN_FLIGHT;
    xcb_shm_put_image(g_xcb, w->win, w->xcb.gc, (uint16_t)w->width,
                      (uint16_t)w->height, (int16_t)dx, (int16_t)dy, (uint16_t)pw,
                      (uint16_t)ph, (int16_t)dx, (int16_t)dy, (uint8_t)w->depth,
                      XCB_IMAGE_FORMAT_Z_PIXMAP, 1, s->seg, 0);
    xcb_flush(g_xcb);
    uint64_t t2 = now_ns();
    g_stats.convert_ns += t1 - t0;
    g_stats.enqueue_ns += t2 - t1;
    g_stats.pixel_bytes += (uint64_t)pw * ph * 4u;
    g_stats.frames++;
    g_stats.fd_frames++;
    ok = 1;
    goto out;
  }
#endif
  int slot = slot_acquire_locked(dpy, w);
  if (slot < 0)
    goto out;
  present_slot *s = &w->slot[slot];
  uint32_t pw = width < (uint32_t)(w->width - dx) ? width : (uint32_t)(w->width - dx);
  uint32_t ph = height < (uint32_t)(w->height - dy) ? height : (uint32_t)(w->height - dy);
  if (!pw || !ph)
    goto out;
  convert_frame(rgba, stride, format, s->image, (int)pw, (int)ph, dx, dy);
  uint64_t t1 = now_ns();
  if (w->shm_ok) {
    s->state = PRESENT_SLOT_IN_FLIGHT;
    XShmPutImage(dpy, win, w->gc, s->image, dx, dy, dx, dy, pw, ph, True);
    XFlush(dpy);
    g_stats.shm_frames++;
  } else {
    XPutImage(dpy, win, w->gc, s->image, dx, dy, dx, dy, pw, ph);
    XFlush(dpy);
    g_stats.put_frames++;
  }
  uint64_t t2 = now_ns();
  g_stats.convert_ns += t1 - t0;
  g_stats.enqueue_ns += t2 - t1;
  g_stats.pixel_bytes += (uint64_t)pw * ph * 4u;
  g_stats.frames++;
  ok = 1;
out:
  if (!ok)
    g_stats.errors++;
  if ((!ok || getenv("EOM_X11_PRESENT_DEBUG")) && (getenv("ELFONMAC_DEBUG") || getenv("EOM_X11_PRESENT_DEBUG")))
    fprintf(stderr, "[X11-PRESENT] fmt win=%#llx %ux%u ok=%d why=%s xcb=%d shm=%d ring=%d\n",
            (unsigned long long)win, width, height, ok, why,
#ifdef EOM_HAVE_XCB_SHM
            w ? w->xcb_ok : 0,
#else
            0,
#endif
            w ? w->shm_ok : 0, w ? w->slots : 0);
  pthread_mutex_unlock(&g_present_lock);
  metrics_maybe_report();
  return ok;
}

int eom_x11_present_event(Display *dpy, XEvent *ev) {
  if (!ev || g_shm_event < 0 || ev->type != g_shm_event + ShmCompletion)
    return 0;
  XShmCompletionEvent *se = (XShmCompletionEvent *)ev;
  pthread_mutex_lock(&g_present_lock);
  for (int i = 0; i < PRESENT_MAX_WINDOWS; i++) {
    present_window *w = &g_windows[i];
    if (!w->dpy || w->dpy != dpy)
      continue;
    for (int k = 0; k < w->slots; k++) {
      present_slot *s = &w->slot[k];
      if (s->state == PRESENT_SLOT_IN_FLIGHT && s->shm.shmseg == se->shmseg) {
        s->state = PRESENT_SLOT_FREE;
        break;
      }
    }
  }
  pthread_mutex_unlock(&g_present_lock);
  return 1;
}

const char *eom_x11_present_backend(Display *dpy, Window win) {
  const char *name = "none";
  pthread_mutex_lock(&g_present_lock);
  for (int i = 0; i < PRESENT_MAX_WINDOWS; i++) {
    present_window *w = &g_windows[i];
    if (w->dpy == dpy && w->win == win) {
      name =
#ifdef EOM_HAVE_XCB_SHM
          w->xcb_ok ? "xshm-fd" :
#endif
                     (w->shm_ok ? "xshm" : "xputimage");
      break;
    }
  }
  pthread_mutex_unlock(&g_present_lock);
  return name;
}
