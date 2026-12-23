/*
 * src/bind/x11_shim.c — shim X11 (libX11.so.6) para binarios Linux no ElfOnMac.
 * As operacoes X basics sao encaminhadas ao Xlib do host via syscall 0x1001
 * (ver opengl.c :: elf_x11_call), evitando protocolo X11 cru no convidado.
 */
#include "eom/bind/common.h"
#include <stddef.h>

typedef struct { int dummy; } Display;
typedef unsigned long Window;
typedef unsigned long VisualID;
typedef unsigned long Atom;
typedef unsigned long KeySym;
typedef struct { int screen; unsigned long root; unsigned long visual;
                 int depth, width, height; } XVisualInfo;
typedef struct { int x,y; unsigned int width,height; int flags; } XSizeHints;
typedef struct {
  int background_pixmap, border_pixmap;
  unsigned long background_pixel, border_pixel;
  int bit_gravity, win_gravity, backing_store;
  unsigned long backing_planes, backing_pixel;
  int save_under, do_not_propagate_mask, override_redirect;
  unsigned long colormap, event_mask;
} XSetWindowAttributes;
typedef union {
  int type;
  long pad[24];
  struct { int type; unsigned long serial; int send_event; Display *display;
           Window window; int message_type; int format;
           union { char b[20]; short s[10]; long l[5]; } data; } xclient;
} XEvent;

#define KeyPress 2
#define KeyPressMask 1
#define ButtonPressMask 4
#define StructureNotifyMask (1L<<17)
#define CWEventMask (1L<<11)
#define InputOutput 1
#define CopyFromParent 0
#define AllocNone 0

static Display guest_display;

static s64 xcall(u64 op, u64 a0, u64 a1, u64 a2, u64 a3) {
  return mod_sys6(0x2000, (s64)op, (s64)a0, (s64)a1, (s64)a2, (s64)a3, 0);
}

Display *XOpenDisplay(const char *name) {
  (void)name;
  return xcall(0,0,0,0,0) ? &guest_display : NULL;
}
int XCloseDisplay(Display *d) { (void)d; return 0; }
int DefaultScreen(Display *d) { (void)d; return 0; }
int DisplayWidth(Display *d, int s) { (void)d;(void)s; return 2560; }
int DisplayHeight(Display *d, int s) { (void)d;(void)s; return 1410; }

Window XCreateWindow(Display *d, Window parent, int x, int y,
                     unsigned int w, unsigned int h, unsigned int bw,
                     int depth, int class, VisualID visual,
                     unsigned long vmask, XSetWindowAttributes *attrs) {
  (void)d;(void)parent;(void)bw;(void)depth;(void)class;
  (void)visual;(void)vmask;(void)attrs;
  return (Window)xcall(1, (u64)x, (u64)y, w, h);
}
int XMapWindow(Display *d, Window w) { (void)d;(void)w; return (int)xcall(2,0,0,0,0); }
int XDestroyWindow(Display *d, Window w) { (void)d;(void)w; return (int)xcall(5,0,0,0,0); }
int eomXPutRGBA(Display *d, Window w, const unsigned char *pixels,
                unsigned int width, unsigned int height) {
  (void)d;
  return (int)xcall(6, (u64)w, (u64)pixels, width, height);
}
int XFlush(Display *d) { (void)d; return (int)xcall(3,0,0,0,0); }
int XPending(Display *d) { (void)d; return 0; }
int XNextEvent(Display *d, XEvent *e) { (void)d; return (int)xcall(4,(u64)e,0,0,0); }
int XLookupString(XEvent *e, char *buf, int n, KeySym *ks, void *st) {
  (void)e;(void)buf;(void)n;(void)st; if(ks)*ks=0; return 0;
}
KeySym XLookupKeysym(void *e, int i) { (void)e;(void)i; return 0; }
Atom XInternAtom(Display *d, const char *n, int o) { (void)d;(void)n;(void)o; return 1; }
int XChangeProperty(Display *d, Window w, Atom p, Atom t, int f, int m,
                    const unsigned char *data, int n) {
  (void)d;(void)w;(void)p;(void)t;(void)f;(void)m;(void)data;(void)n; return 1;
}
int XSetNormalHints(Display *d, Window w, XSizeHints *h) { (void)d;(void)w;(void)h; return 1; }
int XSetStandardProperties(Display *d, Window w, const char *n, const char *i,
                           void *p, char **av, int ac, XSizeHints *h) {
  (void)d;(void)w;(void)n;(void)i;(void)p;(void)av;(void)ac;(void)h; return 1;
}
int XFree(void *p) { (void)p; return 0; }
int XParseGeometry(const char *s, int *x, int *y, unsigned int *w, unsigned int *h) {
  (void)s;(void)x;(void)y;(void)w;(void)h; return 0;
}
unsigned long XDefaultVisualID(Display *d, int s) { (void)d;(void)s; return 0x22; }

unsigned long XCreateColormap(Display *d, Window w, VisualID v, int a) {
  (void)d;(void)w;(void)v;(void)a; return 0;
}
int XChangeWindowAttributes(Display *d, Window w, unsigned long m,
                            XSetWindowAttributes *a) {
  (void)d;(void)w;(void)m;(void)a; return 1;
}
