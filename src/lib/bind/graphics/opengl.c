/*
 * opengl.c — modulo OpenGL do ElfOnMac.
 *
 * O binario Linux chama o shim GL (glshim.c), que empacota cada chamada
 * OpenGL num elf_gl_call_t e dispara a syscall ELF_GL_SYSCALL. Aqui as
 * calls are handled by the limited software renderer and presented via XPutImage.
 * This is not a complete GL implementation or a native CGL backend.
 */
#include "opengl.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* rasterizador de software */
extern int glsw_init(int,int);
extern void glsw_matrix(int);
extern int glsw_alloclists(int);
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

static Display *xdisplay;
static Window xwindow;
static GC xgc;
static int ready;

void elf_gl_init(void) {
  if (ready) return;
  ready = 1;
  xdisplay = XOpenDisplay(NULL);
  if (!xdisplay)
    fprintf(stderr, "[GL] XOpenDisplay falhou (DISPLAY=%s)\n",
            getenv("DISPLAY") ? getenv("DISPLAY") : "(null)");
}

static void set_window(Window window) {
  if (window != xwindow && xgc && xdisplay) {
    XFreeGC(xdisplay,xgc);
    xgc=0;
  }
  xwindow=window;
}
static unsigned long component(unsigned int value, unsigned long mask) {
  if(!mask)return 0;
  unsigned shift=0;
  while(!(mask&1UL)){mask>>=1;shift++;}
  return (((unsigned long)value*mask+127)/255)<<shift;
}
static int present(void) {
  if(!xdisplay || !xwindow || !glsw_pixels())return 0;
  XWindowAttributes attr;
  if(!XGetWindowAttributes(xdisplay,xwindow,&attr))return 0;
  int w=glsw_width(), h=glsw_height();
  if(w>attr.width)w=attr.width;
  if(h>attr.height)h=attr.height;
  if(w<=0 || h<=0 || !attr.visual ||
     (attr.visual->class!=TrueColor && attr.visual->class!=DirectColor))return 0;
  XImage *img=XCreateImage(xdisplay,attr.visual,(unsigned)attr.depth,
                          ZPixmap,0,NULL,w,h,32,0);
  if(!img)return 0;
  if(img->bytes_per_line<=0 ||
     (size_t)img->bytes_per_line>SIZE_MAX/(size_t)h) {
    XDestroyImage(img);return 0;
  }
  img->data=calloc((size_t)h,(size_t)img->bytes_per_line);
  if(!img->data){XDestroyImage(img);return 0;}
  const uint32_t *pixels=glsw_pixels();
  for(int y=0;y<h;y++) {
    const uint32_t *row=pixels+(size_t)y*glsw_width();
    if(img->bits_per_pixel==32 && img->byte_order==LSBFirst &&
       img->red_mask==0xff0000 && img->green_mask==0xff00 &&
       img->blue_mask==0xff) {
      memcpy(img->data+(size_t)y*img->bytes_per_line,row,(size_t)w*4);
    } else {
      for(int x=0;x<w;x++) {
        uint32_t px=row[x];
        unsigned long v=component((px>>16)&255,img->red_mask) |
                        component((px>>8)&255,img->green_mask) |
                        component(px&255,img->blue_mask);
        XPutPixel(img,x,y,v);
      }
    }
  }
  if(!xgc)xgc=XCreateGC(xdisplay,xwindow,0,NULL);
  if(xgc)XPutImage(xdisplay,xwindow,xgc,img,0,0,0,0,w,h);
  XDestroyImage(img);
  XFlush(xdisplay);
  return xgc!=0;
}

int64_t elf_gl_dispatch(elf_gl_call_t *c) {
  if(!c)return 0;
  elf_gl_init();
  double *d = c->d;
  int64_t *i = c->i;
  switch (c->op) {
    case GL_OP_CLEAR: if(!sw_ready)sw_ready=glsw_init(640,480); glsw_clear(); break;
    case GL_OP_VIEWPORT: {
      if(d[2]>=1 && d[2]<=8192 && d[3]>=1 && d[3]<=8192 &&
         glsw_init((int)d[2],(int)d[3]))sw_ready=1;
      break;
    }
    case GL_OP_MATRIXMODE: glsw_matrix((int)i[0]); break;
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
      if(i[0]<=0 || i[0]>=64)return 0;
      return glsw_alloclists((int)i[0]);
    case GL_OP_NEWLIST: glsw_genlist((int)i[0]); break;
    case GL_OP_ENDLIST: glsw_endlist(); break;
    case GL_OP_CALLLIST: glsw_calllist((int)i[0]); break;
    case GL_OP_DELETELISTS:
      if(i[0]>0 && i[0]<64 && i[1]>0)
        for(int k=(int)i[0];k<64 && k-i[0]<i[1];k++)glsw_deletelist(k);
      break;
    case GL_OP_ENABLE: case GL_OP_DISABLE: break;
    case GL_OP_LIGHTFV: break;
    case GL_OP_MATERIALFV: {
      uint32_t rgb=(uint32_t)i[0];
      glsw_material3(((rgb>>16)&255)/255.0,((rgb>>8)&255)/255.0,
                     (rgb&255)/255.0);
      break;
    }
    case GL_OP_GETSTRING: return 0;
    case GL_OP_DRAWBUFFER: case GL_OP_FLUSH: break;
    case GL_OP_GETINTEGERV: if(i[1]) *(int *)(uintptr_t)i[1]=0; break;
    case GL_OP_MAKECURRENT:
      if(!i[0]) { set_window(0); return 1; }
      if(!xdisplay)return 0;
      if(!sw_ready)sw_ready=glsw_init(640,480);
      if(!sw_ready)return 0;
      set_window((Window)(uintptr_t)i[0]);
      return 1;
    case GL_OP_SWAPBUFFERS: return present();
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
      set_window(XCreateSimpleWindow(xdisplay, DefaultRootWindow(xdisplay),
                                    (int)a0, (int)a1, (unsigned int)a2,
                                    (unsigned int)a3, 2, 0, 0));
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
    case 5: if(xwindow)XDestroyWindow(xdisplay,xwindow); set_window(0); return 1;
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
