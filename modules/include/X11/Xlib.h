#ifndef FAKE_XLIB_H
#define FAKE_XLIB_H
typedef struct { int dummy; } Display;
typedef unsigned long Window; typedef unsigned long VisualID;
typedef unsigned long Atom; typedef unsigned long KeySym;
typedef struct { int screen; unsigned long root; unsigned long visual; int depth; int width,height; } XVisualInfo;
typedef struct { int x,y; unsigned int width,height; int min_width,min_height,max_width,max_height; int flags; } XSizeHints;
typedef union { int type; long pad[24];
  struct { int type; unsigned long serial; int send_event; Display *display; Window window;
           int message_type; int format; union { char b[20]; short s[10]; long l[5]; } data; } xclient;
  struct { int type; unsigned long serial; int send_event; Display *display; Window window;
           int x,y,width,height,border_width; } xconfigure;
  struct { int type; unsigned long serial; int send_event; Display *display; int keycode; } xkey;
} XEvent;
#define None 0L
#define ExposureMask (1L<<15)
#define CWBackPixel (1L<<1)
#define CWBorderPixel (1L<<3)
#define CWColormap (1L<<13)
#define CWBackPixmap (1L<<0)
#define NULL 0
#define USSize (1L<<2)
#define USPosition (1L<<0)
#define True 1
#define False 0
#define PropModeReplace 0

typedef struct {
  int background_pixmap, border_pixmap;
  unsigned long background_pixel, border_pixel;
  int bit_gravity, win_gravity, backing_store;
  unsigned long backing_planes, backing_pixel;
  int save_under, do_not_propagate_mask, override_redirect;
  unsigned long colormap, event_mask;
} XSetWindowAttributes;

#define Expose 12
#define ConfigureNotify 17
#define KeyPress 2
#define KeyPressMask 1
#define ButtonPressMask 4
#define StructureNotifyMask (1L<<17)
#define CWEventMask (1L<<11)
#define InputOutput 1
#define CopyFromParent 0
#define AllocNone 0
#define NoEventMask 0
Display *XOpenDisplay(const char*); int XCloseDisplay(Display*);
int DefaultScreen(Display*); int DisplayWidth(Display*,int); int DisplayHeight(Display*,int);
Window XCreateWindow(Display*,Window,int,int,unsigned int,unsigned int,unsigned int,int,int,VisualID,unsigned long,XSetWindowAttributes*);
#define RootWindow(d,s) (0L)
unsigned long XCreateColormap(Display*,Window,VisualID,int);
int XChangeWindowAttributes(Display*,Window,unsigned long,XSetWindowAttributes*);
int XMapWindow(Display*,Window); int XDestroyWindow(Display*,Window);
int XNextEvent(Display*,XEvent*); int XPending(Display*);
int XLookupString(XEvent*,char*,int,KeySym*,void*);
KeySym XLookupKeysym(void*,int);
Atom XInternAtom(Display*,const char*,int);
int XChangeProperty(Display*,Window,Atom,Atom,int,int,const unsigned char*,int);
int XSetNormalHints(Display*,Window,XSizeHints*);
int XSetStandardProperties(Display*,Window,const char*,const char*,void*,char**,int,XSizeHints*);
int XFree(void*); int XParseGeometry(const char*,int*,int*,unsigned int*,unsigned int*);
int XFlush(Display*);
unsigned long XDefaultVisualID(Display*,int);
#endif
