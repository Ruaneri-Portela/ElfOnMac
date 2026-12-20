/*
 * src/bind/gl_shim.c — shim OpenGL (libGL.so.1) do ElfOnMac.
 * Cada chamada GL e enviada ao modulo OpenGL do host com os argumentos
 * diretamente nos registradores da syscall (0x1000 + opcode).
 */
#include "common.h"

typedef float GLfloat;
typedef double GLdouble;
typedef int GLint;
typedef unsigned int GLuint;
typedef unsigned char GLboolean;
typedef unsigned char GLubyte;
typedef unsigned int GLenum;
typedef unsigned int GLbitfield;
typedef int GLsizei;
typedef float GLclampf;
typedef unsigned long Window;
#define GL_FALSE 0
#define GL_TRUE 1

enum {
  CLEAR=1,VIEWPORT,MATRIXMODE,LOADID,PUSH,POP,ROTATE,TRANSLATEF,TRANSLATED,
  FRUSTUM,BEGIN,END,VERTEX,NORMAL,COLOR,SHADMODEL,GENLISTS,NEWLIST,ENDLIST,
  CALLLIST,DELETELISTS,ENABLE,DISABLE,LIGHTFV,MATERIALFV,GETSTRING,
  DRAWBUFFER,FLUSH,GETINTEGERV,MAKECURRENT,SWAPBUFFERS
};
typedef union { double d; u64 u; } du_t;
#define DB(x) (((du_t){.d=(double)(x)}).u)
static s64 gl_call(u32 op, u64 a, u64 b, u64 c, u64 d, u64 e, u64 f) {
  return mod_sys6(0x1000 + op, (s64)a, (s64)b, (s64)c, (s64)d, (s64)e, (s64)f);
}

void glClear(GLbitfield m) { gl_call(CLEAR,(u64)m,0,0,0,0,0); }
void glViewport(GLint x,GLint y,GLsizei w,GLsizei h) {
  gl_call(VIEWPORT,DB(x),DB(y),DB(w),DB(h),0,0);
}
void glMatrixMode(GLenum m){ gl_call(MATRIXMODE,(u64)m,0,0,0,0,0); }
void glLoadIdentity(void){ gl_call(LOADID,0,0,0,0,0,0); }
void glPushMatrix(void){ gl_call(PUSH,0,0,0,0,0,0); }
void glPopMatrix(void){ gl_call(POP,0,0,0,0,0,0); }
void glRotatef(GLfloat a,GLfloat x,GLfloat y,GLfloat z){
  gl_call(ROTATE,DB(a),DB(x),DB(y),DB(z),0,0);
}
void glTranslatef(GLfloat x,GLfloat y,GLfloat z){
  gl_call(TRANSLATEF,DB(x),DB(y),DB(z),0,0,0);
}
void glTranslated(GLdouble x,GLdouble y,GLdouble z){
  gl_call(TRANSLATED,DB(x),DB(y),DB(z),0,0,0);
}
void glFrustum(GLdouble l,GLdouble r,GLdouble b,GLdouble t,GLdouble n,GLdouble f){
  gl_call(FRUSTUM,DB(l),DB(r),DB(b),DB(t),DB(n),DB(f));
}
void glBegin(GLenum m){ gl_call(BEGIN,(u64)m,0,0,0,0,0); }
void glEnd(void){ gl_call(END,0,0,0,0,0,0); }
void glVertex3f(GLfloat x,GLfloat y,GLfloat z){ gl_call(VERTEX,DB(x),DB(y),DB(z),0,0,0); }
void glNormal3f(GLfloat x,GLfloat y,GLfloat z){ gl_call(NORMAL,DB(x),DB(y),DB(z),0,0,0); }
void glColor3f(GLfloat r,GLfloat g,GLfloat b){ gl_call(COLOR,DB(r),DB(g),DB(b),0,0,0); }
void glShadeModel(GLenum m){ gl_call(SHADMODEL,(u64)m,0,0,0,0,0); }
GLuint glGenLists(GLsizei r){ return (GLuint)gl_call(GENLISTS,(u64)r,0,0,0,0,0); }
void glNewList(GLuint l,GLenum m){ gl_call(NEWLIST,(u64)l,(u64)m,0,0,0,0); }
void glEndList(void){ gl_call(ENDLIST,0,0,0,0,0,0); }
void glCallList(GLuint l){ gl_call(CALLLIST,(u64)l,0,0,0,0,0); }
void glDeleteLists(GLuint l,GLsizei r){ gl_call(DELETELISTS,(u64)l,(u64)r,0,0,0,0); }
void glEnable(GLenum c){ gl_call(ENABLE,(u64)c,0,0,0,0,0); }
void glDisable(GLenum c){ gl_call(DISABLE,(u64)c,0,0,0,0,0); }
void glLightfv(GLenum l,GLenum p,const GLfloat *v){ gl_call(LIGHTFV,(u64)l,(u64)p,(u64)v,0,0,0); }
static u32 gl_channel(GLfloat v) {
  if (!(v > 0)) return 0;
  if (v >= 1) return 255;
  return (u32)(v*255);
}
void glMaterialfv(GLenum f,GLenum p,const GLfloat *v){
  (void)f;
  /* Only color-valued material properties are supported by this renderer.
   * GL_SHININESS is a single float: never read it as a color vector. */
  if(!v || (p!=0x1200 && p!=0x1201 && p!=0x1202 && p!=0x1600 && p!=0x1602))
    return;
  u32 r=gl_channel(v[0]), g=gl_channel(v[1]), b=gl_channel(v[2]);
  gl_call(MATERIALFV,(u64)((r<<16)|(g<<8)|b),0,0,0,0,0);
}
const unsigned char *glGetString(GLenum n){ return (const unsigned char *)gl_call(GETSTRING,(u64)n,0,0,0,0,0); }
void glDrawBuffer(GLenum m){ gl_call(DRAWBUFFER,(u64)m,0,0,0,0,0); }
void glFlush(void){ gl_call(FLUSH,0,0,0,0,0,0); }
void glGetIntegerv(GLenum n,GLint *v){ gl_call(GETINTEGERV,(u64)n,(u64)v,0,0,0,0); }

/* GLX */
typedef void *GLXContext;
typedef unsigned long GLXDrawable;
typedef void *GLXFBConfig;
typedef void (*GLXProc)(void);
typedef struct { int screen; unsigned long root, visual;
  int depth, width, height; } XVisualInfo;
static XVisualInfo fake_vi = {0, 0xc0, 0x22, 24, 2560, 1410};
XVisualInfo *glXChooseVisual(void *d,int s,int *a){
  (void)d;(void)s;(void)a;return &fake_vi;
}
GLXContext glXCreateContext(void *d,void *v,GLXContext sh,int dir){
  (void)d;(void)v;(void)sh;(void)dir;return (GLXContext)1;
}
void glXDestroyContext(void *d,GLXContext c){(void)d;(void)c;}
int glXMakeCurrent(void *d,Window w,GLXContext c){
  (void)d;
  if ((c && (c!=(GLXContext)1 || !w)) || (!c && w)) return 0;
  return gl_call(MAKECURRENT,(u64)w,0,0,0,0,0)==1;
}
void glXSwapBuffers(void *d,Window w){(void)d;(void)w;gl_call(SWAPBUFFERS,0,0,0,0,0,0);}
const char *glXQueryExtensionsString(void *d,int s){(void)d;(void)s;return "";}
void glXQueryDrawable(void *d,GLXDrawable w,int attr,unsigned int *v){
  (void)d;(void)w;(void)attr;if(v)*v=0;
}

/* ABI entry points for loaders such as mesa-demos. The legacy software
 * renderer has no GLX protocol or FBConfig implementation. Do not fabricate
 * server versions/configurations or advertise unsupported extensions. */
int glXQueryVersion(void *d,int *major,int *minor){
  (void)d;if(major)*major=0;if(minor)*minor=0;return 0;
}
int glXQueryExtension(void *d,int *error,int *event){
  (void)d;if(error)*error=0;if(event)*event=0;return 0;
}
int glXGetConfig(void *d,XVisualInfo *v,int attr,int *value){
  (void)d;(void)v;(void)attr;if(value)*value=0;return 4; /* GLX_BAD_VISUAL */
}
GLXFBConfig *glXGetFBConfigs(void *d,int screen,int *count){
  (void)d;(void)screen;if(count)*count=0;return 0;
}
GLXFBConfig *glXChooseFBConfig(void *d,int screen,const int *attrs,int *count){
  (void)attrs;return glXGetFBConfigs(d,screen,count);
}
int glXGetFBConfigAttrib(void *d,GLXFBConfig config,int attr,int *value){
  (void)d;(void)config;(void)attr;if(value)*value=0;return 9; /* GLX_BAD_FBCONFIG */
}
XVisualInfo *glXGetVisualFromFBConfig(void *d,GLXFBConfig config){
  (void)d;(void)config;return 0;
}
GLXContext glXCreateNewContext(void *d,GLXFBConfig config,int type,
                               GLXContext share,int direct){
  (void)d;(void)config;(void)type;(void)share;(void)direct;return 0;
}
const char *glXGetClientString(void *d,int name){
  (void)d;
  if(name==1)return "ElfOnMac legacy software shim";
  if(name==3)return "";
  return 0;
}
const char *glXQueryServerString(void *d,int screen,int name){
  (void)d;(void)screen;(void)name;return 0;
}
int glXIsDirect(void *d,GLXContext c){(void)d;(void)c;return 0;}

int glXGetSwapIntervalMESA(void){return 0;}
int glXSwapIntervalMESA(unsigned int v){(void)v;return 1;}
int glXSwapIntervalSGI(int v){(void)v;return 1;}
void glXSwapIntervalEXT(void *d,Window w,int v){(void)d;(void)w;(void)v;}

GLXProc glXGetProcAddress(const GLubyte *name);
GLXProc glXGetProcAddressARB(const GLubyte *name);
static int gl_name_equal(const GLubyte *a,const char *b){
  while(*a && *b && *a==(unsigned char)*b){a++;b++;}
  return *a==(unsigned char)*b;
}
GLXProc glXGetProcAddress(const GLubyte *name){
  if(!name)return 0;
#define GL_ENTRY(fn) if(gl_name_equal(name,#fn))return (GLXProc)fn
  GL_ENTRY(glClear); GL_ENTRY(glViewport); GL_ENTRY(glMatrixMode);
  GL_ENTRY(glLoadIdentity); GL_ENTRY(glPushMatrix); GL_ENTRY(glPopMatrix);
  GL_ENTRY(glRotatef); GL_ENTRY(glTranslatef); GL_ENTRY(glTranslated);
  GL_ENTRY(glFrustum); GL_ENTRY(glBegin); GL_ENTRY(glEnd);
  GL_ENTRY(glVertex3f); GL_ENTRY(glNormal3f); GL_ENTRY(glColor3f);
  GL_ENTRY(glShadeModel); GL_ENTRY(glGenLists); GL_ENTRY(glNewList);
  GL_ENTRY(glEndList); GL_ENTRY(glCallList); GL_ENTRY(glDeleteLists);
  GL_ENTRY(glEnable); GL_ENTRY(glDisable); GL_ENTRY(glLightfv);
  GL_ENTRY(glMaterialfv); GL_ENTRY(glGetString); GL_ENTRY(glDrawBuffer);
  GL_ENTRY(glFlush); GL_ENTRY(glGetIntegerv); GL_ENTRY(glXChooseVisual);
  GL_ENTRY(glXCreateContext); GL_ENTRY(glXDestroyContext);
  GL_ENTRY(glXMakeCurrent); GL_ENTRY(glXSwapBuffers);
  GL_ENTRY(glXQueryExtensionsString); GL_ENTRY(glXQueryDrawable);
  GL_ENTRY(glXQueryVersion); GL_ENTRY(glXQueryExtension); GL_ENTRY(glXGetConfig);
  GL_ENTRY(glXGetFBConfigs); GL_ENTRY(glXChooseFBConfig);
  GL_ENTRY(glXGetFBConfigAttrib); GL_ENTRY(glXGetVisualFromFBConfig);
  GL_ENTRY(glXCreateNewContext); GL_ENTRY(glXGetClientString);
  GL_ENTRY(glXQueryServerString); GL_ENTRY(glXIsDirect);
  GL_ENTRY(glXGetProcAddress); GL_ENTRY(glXGetProcAddressARB);
#undef GL_ENTRY
  return 0;
}
GLXProc glXGetProcAddressARB(const GLubyte *name){return glXGetProcAddress(name);}

