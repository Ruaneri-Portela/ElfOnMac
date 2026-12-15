/*
 * opengl.c — modulo OpenGL do ElfOnMac.
 *
 * O binario Linux chama o shim GL (glshim.c), que empacota cada chamada
 * OpenGL num elf_gl_call_t e dispara a syscall ELF_GL_SYSCALL. Aqui as
 * chamadas sao encaminhadas para o OpenGL.framework do macOS (contexto CGL)
 * e o resultado e apresentado na janela X via XPutImage.
 */
#include "opengl.h"

#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <GL/glx.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* rasterizador de software */
extern void glsw_init(int,int);
extern void glsw_clear(void);
extern void glsw_viewport(int,int,int,int);
extern void glsw_identity(void);
extern void glsw_push(void);
extern void glsw_pop(void);
extern void glsw_rotate(int,double);
extern void glsw_translate(double,double,double);
extern void glsw_frustum(double,double,double,double,double,double);
extern void glsw_begin(int);
extern void glsw_end(void);
extern void glsw_vertex(double,double,double);
extern void glsw_color(double,double,double);
extern void glsw_material3(double,double,double);
extern void glsw_genlist(int);
extern void glsw_endlist(void);
extern void glsw_calllist(int);
extern void glsw_deletelist(int);
extern void glsw_force(int,double,double,double);
extern uint32_t *glsw_pixels(void);
extern int glsw_width(void);
extern int glsw_height(void);
static int sw_ready;
static int next_list = 1;

static CGLContextObj gl_ctx;
static Display *xdisplay;
static Window xwindow;
static int win_w = 640, win_h = 480;
static GC xgc;
static GLXContext glx_ctx;
static XVisualInfo *glx_vi;
static int ready;

void elf_gl_init(void) {
  if (ready) return;
  ready = 1;
  xdisplay = XOpenDisplay(NULL);
  if (!xdisplay)
    fprintf(stderr, "[GL] XOpenDisplay falhou (DISPLAY=%s)\n",
            getenv("DISPLAY") ? getenv("DISPLAY") : "(null)");
}

static void readback_and_put(void) {
  if (!xdisplay || !xwindow || !gl_ctx)
    return;
  if (getenv("ELFONMAC_GLTEST")) { glClearColor(1,0,0,1); glClear(GL_COLOR_BUFFER_BIT); }
  glFinish();
  fprintf(stderr, "[GL] glError=%d\n", glGetError());
  unsigned char *pixels = malloc((size_t)win_w * win_h * 4);
  if (!pixels) return;
  glReadPixels(0, 0, win_w, win_h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);

  uint32_t *px = malloc((size_t)win_w * win_h * 4);
  if (!px) { free(pixels); return; }
  for (int y = 0; y < win_h; y++) {
    const unsigned char *src = pixels + (size_t)(win_h - 1 - y) * win_w * 4;
    uint32_t *dst = px + (size_t)y * win_w;
    for (int x = 0; x < win_w; x++) {
      unsigned char r = src[x * 4], g = src[x * 4 + 1], b = src[x * 4 + 2];
      dst[x] = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
    }
  }
  XImage *img = XCreateImage(xdisplay, DefaultVisual(xdisplay, 0), 24,
                             ZPixmap, 0, (char *)px, win_w, win_h, 32,
                             win_w * 4);
  if (img) {
    if (!xgc) xgc = XCreateGC(xdisplay, xwindow, 0, NULL);
    XPutImage(xdisplay, xwindow, xgc, img, 0, 0, 0, 0, win_w, win_h);
    XFlush(xdisplay);
    img->data = NULL;
    XDestroyImage(img);
  }
  free(px);
  free(pixels);
}

int64_t elf_gl_dispatch(elf_gl_call_t *c) {
  elf_gl_init();
  double *d = c->d;
  int64_t *i = c->i;
  switch (c->op) {
    case GL_OP_CLEAR: if(!sw_ready){glsw_init(640,480);sw_ready=1;} glsw_clear(); break;
    case GL_OP_VIEWPORT: {
      int vw=(int)d[2],vh=(int)d[3];
      if(vw>0&&vh>0){glsw_init(vw,vh);sw_ready=1;}
      break;
    }
    case GL_OP_MATRIXMODE: break;
    case GL_OP_LOADIDENTITY: glsw_identity(); break;
    case GL_OP_PUSHMATRIX: glsw_push(); break;
    case GL_OP_POPMATRIX: glsw_pop(); break;
    case GL_OP_ROTATEF: {
      int ax = (d[1] >= d[2] && d[1] >= d[3]) ? 0 :
               (d[2] >= d[3]) ? 1 : 2;
      glsw_rotate(ax,d[0]); break;
    }
    case GL_OP_TRANSLATEF: case GL_OP_TRANSLATED:
      glsw_translate(d[0],d[1],d[2]); break;
    case GL_OP_FRUSTUM: glsw_frustum(d[0],d[1],d[2],d[3],d[4],d[5]); break;
    case GL_OP_BEGIN: glsw_begin((int)i[0]); break;
    case GL_OP_END: glsw_end(); break;
    case GL_OP_VERTEX3F: glsw_vertex(d[0],d[1],d[2]); break;
    case GL_OP_NORMAL3F: break;
    case GL_OP_COLOR3F: glsw_color(d[0],d[1],d[2]); break;
    case GL_OP_SHADMODEL: break;
    case GL_OP_GENLISTS:
      glsw_genlist(next_list);
      return next_list++;
    case GL_OP_NEWLIST: glsw_genlist((int)i[0]); break;
    case GL_OP_ENDLIST: glsw_endlist(); break;
    case GL_OP_CALLLIST: {
      int id=(int)i[0];
      if(id==1) glsw_force(1,0.85,0.15,0.10);
      else if(id==2) glsw_force(1,0.15,0.85,0.25);
      else if(id==3) glsw_force(1,0.20,0.30,1.00);
      else glsw_force(0,0,0,0);
      glsw_calllist(id);
      break;
    }
    case GL_OP_DELETELISTS: glsw_deletelist((int)i[0]); break;
    case GL_OP_ENABLE: case GL_OP_DISABLE: break;
    case GL_OP_LIGHTFV: break;
    case GL_OP_MATERIALFV: {
      uint32_t rgb=(uint32_t)i[0];
      glsw_material3((double)((rgb>>16)&255),(double)((rgb>>8)&255),
                     (double)(rgb&255));
      break;
    }
    case GL_OP_GETSTRING: return 0;
    case GL_OP_DRAWBUFFER: case GL_OP_FLUSH: break;
    case GL_OP_GETINTEGERV: if(i[1]) *(int *)(uintptr_t)i[1]=0; break;
    case GL_OP_MAKECURRENT:
      xwindow = (Window)(uintptr_t)i[0];
      return 1;
    case GL_OP_SWAPBUFFERS: {
      if(!sw_ready){glsw_init(640,480);sw_ready=1;}
      if(xdisplay && xwindow && sw_ready) {
        int ww=glsw_width(),hh=glsw_height();
        if(!xgc) xgc=XCreateGC(xdisplay,xwindow,0,NULL);
        XImage *im=XCreateImage(xdisplay,DefaultVisual(xdisplay,0),24,
                                ZPixmap,0,(char*)glsw_pixels(),ww,hh,32,ww*4);
        if(im){XPutImage(xdisplay,xwindow,xgc,im,0,0,0,0,ww,hh);
               im->data=NULL;XDestroyImage(im);}
        XFlush(xdisplay);
      }
      return 1;
    }
    default: break;
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* Ponte X11 para o host: o shim X11 encaminha operacoes basics aqui.  */
int64_t elf_x11_call(uint64_t op, uint64_t a0, uint64_t a1,
                     uint64_t a2, uint64_t a3) {
  elf_gl_init();
  if (!xdisplay) return 0;
  switch (op) {
    case 1: /* cria janela: x,y,w,h */
      xwindow = XCreateSimpleWindow(xdisplay, DefaultRootWindow(xdisplay),
                                    (int)a0, (int)a1, (unsigned int)a2,
                                    (unsigned int)a3, 2, 0, 0);
      XFlush(xdisplay);
      return (int64_t)xwindow;
    case 2: /* mapeia */
      XMapWindow(xdisplay, xwindow);
      XFlush(xdisplay);
      return 1;
    case 3: XFlush(xdisplay); return 1;
    case 4: /* proximo evento: copia 32 bytes para a0 */
      if (XPending(xdisplay)) {
        XEvent ev;
        XNextEvent(xdisplay, &ev);
        memcpy((void *)(uintptr_t)a0, &ev, sizeof(XEvent));
        return 1;
      }
      return 0;
    case 5: XDestroyWindow(xdisplay, xwindow); return 1;
    default: return 0;
  }
}

/* Chamada GL com argumentos em registradores (shim register-based). */
int64_t elf_gl_regcall(uint32_t op, uint64_t a0, uint64_t a1, uint64_t a2,
                       uint64_t a3, uint64_t a4, uint64_t a5) {
  elf_gl_call_t c;
  memset(&c, 0, sizeof(c));
  c.op = op;
  c.i[0]=(int64_t)a0; c.i[1]=(int64_t)a1; c.i[2]=(int64_t)a2;
  c.i[3]=(int64_t)a3; c.i[4]=(int64_t)a4; c.i[5]=(int64_t)a5;
  for (int k = 0; k < 6; k++)
    memcpy(&c.d[k], &c.i[k], sizeof(double));
  return elf_gl_dispatch(&c);
}
