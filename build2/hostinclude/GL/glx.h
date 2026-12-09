#ifndef FAKE_GLX_H
#define FAKE_GLX_H
#include "gl.h"
typedef unsigned char GLubyte;
#include <X11/Xlib.h>
typedef void *GLXContext; typedef void *GLXDrawable;
XVisualInfo *glXChooseVisual(void*,int,int*);
GLXContext glXCreateContext(void*,void*,GLXContext,int);
void glXDestroyContext(void*,GLXContext);
int glXMakeCurrent(void*,Window,GLXContext);
int glXSwapBuffers(void*,Window);
const char *glXQueryExtensionsString(void*,int);
int glXQueryDrawable(void*,GLXDrawable,int,unsigned int*);
void *glXGetProcAddressARB(const char*);
#define GLX_RGBA 4
#define GLX_DOUBLEBUFFER 5
#define GLX_STEREO 6
#define GLX_RED_SIZE 8
#define GLX_GREEN_SIZE 9
#define GLX_BLUE_SIZE 10
#define GLX_DEPTH_SIZE 12
#define GLX_SAMPLE_BUFFERS 100000
#define GLX_SAMPLES 100001
#define GLX_FRAMEBUFFER_SRGB_CAPABLE_EXT 0x20B2
#define GLX_NONE 0x8000
#endif
