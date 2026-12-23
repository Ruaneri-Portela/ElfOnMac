#ifndef FAKE_GLX_H
#define FAKE_GLX_H
#include "eom/bind/include/GL/gl.h"
typedef unsigned char GLubyte;
#include <X11/Xlib.h>
typedef void *GLXContext; typedef unsigned long GLXDrawable;
typedef void *GLXFBConfig;
typedef void (*GLXProc)(void);
XVisualInfo *glXChooseVisual(void*,int,int*);
GLXContext glXCreateContext(void*,void*,GLXContext,int);
void glXDestroyContext(void*,GLXContext);
int glXMakeCurrent(void*,Window,GLXContext);
void glXSwapBuffers(void*,Window);
const char *glXQueryExtensionsString(void*,int);
void glXQueryDrawable(void*,GLXDrawable,int,unsigned int*);
GLXProc glXGetProcAddress(const GLubyte*);
GLXProc glXGetProcAddressARB(const GLubyte*);
int glXQueryVersion(void*,int*,int*);
int glXQueryExtension(void*,int*,int*);
int glXGetConfig(void*,XVisualInfo*,int,int*);
GLXFBConfig *glXGetFBConfigs(void*,int,int*);
GLXFBConfig *glXChooseFBConfig(void*,int,const int*,int*);
int glXGetFBConfigAttrib(void*,GLXFBConfig,int,int*);
XVisualInfo *glXGetVisualFromFBConfig(void*,GLXFBConfig);
GLXContext glXCreateNewContext(void*,GLXFBConfig,int,GLXContext,int);
const char *glXGetClientString(void*,int);
const char *glXQueryServerString(void*,int,int);
int glXIsDirect(void*,GLXContext);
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
