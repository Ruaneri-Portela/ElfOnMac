#ifndef EOM_X11_PRESENT_H
#define EOM_X11_PRESENT_H

#include <stdint.h>
#include <X11/Xlib.h>

/* Backends de apresentacao X11. GLX e tratado pelo backend nativo do modulo
 * OpenGL (glx_backend.c) e nao passa pelo transporte de pixels. */
enum {
  EOM_PRESENT_AUTO = 0,
  EOM_PRESENT_SHM,
  EOM_PRESENT_XPUTIMAGE,
  EOM_PRESENT_GLX,
};

/* Configura o backend (auto por padrao) e o tamanho do anel (2..3).
 * Vem de EOM_PRESENT / EOM_PRESENT_BUFFERS ou das flags do launcher. */
void eom_x11_present_configure(int mode, int buffers);

/* Formatos de origem aceitos pelo presenter. */
enum {
  EOM_X11_FMT_RGBA = 0,          /* bytes R,G,B,A, top-down */
  EOM_X11_FMT_ARGB32,            /* uint32 0xAARRGGBB (memoria B,G,R,A) */
  EOM_X11_FMT_RGBA_BOTTOMUP,      /* bytes R,G,B,A, origem OpenGL (y=0 embaixo) */
};

/* Apresenta um frame RGBA (top-down) na janela. Devolve 1 em sucesso. */
int eom_x11_present_window(Display *dpy, Window win, const uint8_t *rgba,
                          uint32_t width, uint32_t height);

/* Variante com formato e stride (bytes por linha) explicitos. */
int eom_x11_present_window_fmt(Display *dpy, Window win, const uint8_t *pixels,
                              uint32_t width, uint32_t height, uint32_t stride,
                              int format);

/* Same, drawing the frame at (dx,dy) inside the window (clipped to it). */
int eom_x11_present_window_fmt_at(Display *dpy, Window win, const uint8_t *pixels,
                                 uint32_t width, uint32_t height, uint32_t stride,
                                 int format, int dx, int dy);

/* Consome um ShmCompletion do nosso anel. Devolve 1 quando o evento era
 * nosso (nao deve ser entregue ao convidado). */
int eom_x11_present_event(Display *dpy, XEvent *ev);

/* Nome do backend efetivamente usado por esta janela (diagnostico). */
const char *eom_x11_present_backend(Display *dpy, Window win);

/* Imprime o acumulado de metricas (linha unica) quando ligado. */
void eom_x11_present_metrics(void);

/* Libera segmentos/caches deste processo (chamado na saida do convidado;
 * exit_group usa _exit e nao roda atexit). */
void eom_x11_present_shutdown(void);

#endif
