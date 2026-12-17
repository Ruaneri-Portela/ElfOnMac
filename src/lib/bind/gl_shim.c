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
void glMaterialfv(GLenum f,GLenum p,const GLfloat *v){
  u32 r=(u32)(v[0]*255), g=(u32)(v[1]*255), b=(u32)(v[2]*255);
  gl_call(MATERIALFV,(u64)((r<<16)|(g<<8)|b),0,0,0,0,0);
}
const unsigned char *glGetString(GLenum n){ return (const unsigned char *)gl_call(GETSTRING,(u64)n,0,0,0,0,0); }
void glDrawBuffer(GLenum m){ gl_call(DRAWBUFFER,(u64)m,0,0,0,0,0); }
void glFlush(void){ gl_call(FLUSH,0,0,0,0,0,0); }
void glGetIntegerv(GLenum n,GLint *v){ gl_call(GETINTEGERV,(u64)n,(u64)v,0,0,0,0); }

/* GLX */
typedef void *GLXContext;
typedef void *GLXDrawable;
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
  (void)d;(void)c;return (int)gl_call(MAKECURRENT,(u64)w,0,0,0,0,0);
}
int glXSwapBuffers(void *d,Window w){(void)d;(void)w;return (int)gl_call(SWAPBUFFERS,0,0,0,0,0,0);}
const char *glXQueryExtensionsString(void *d,int s){(void)d;(void)s;return "";}
int glXQueryDrawable(void *d,GLXDrawable w,int attr,unsigned int *v){
  (void)d;(void)w;(void)attr;if(v)*v=0;return 1;
}
void *glXGetProcAddressARB(const char *n){(void)n;return 0;}
int glXGetSwapIntervalMESA(void){return 1;}
int glXSwapIntervalMESA(int v){(void)v;return 0;}
int glXSwapIntervalSGI(int v){(void)v;return 0;}
int glXSwapIntervalEXT(void *d,Window w,int v){(void)d;(void)w;(void)v;return 0;}
