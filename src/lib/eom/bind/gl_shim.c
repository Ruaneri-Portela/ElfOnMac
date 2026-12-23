/*
 * src/bind/gl_shim.c — shim OpenGL (libGL.so.1) do ElfOnMac.
 * Cada chamada GL e enviada ao modulo OpenGL do host com os argumentos
 * diretamente nos registradores da syscall (0x1000 + opcode).
 */
#include "eom/bind/common.h"

#ifndef EOM_GL_SHIM_HOST_TEST
/* Toolkits such as freeglut resolve GL entry points through RTLD_DEFAULT.
 * If this shim was mapped outside the global scope those lookups return
 * NULL and the app jumps to address zero.  Promote the already-loaded
 * object once at load time.  musl: RTLD_LAZY=1, RTLD_NOLOAD=4,
 * RTLD_GLOBAL=0x100. */
extern void *dlopen(const char *, int);
__attribute__((constructor)) static void eom_gl_promote_global(void) {
  dlopen("libGL.so.1", 1 | 4 | 0x100);
}
#endif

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

/* Must stay in the same order as the GL_OP_ enum in include/opengl.h. */
enum {
  CLEAR=1,VIEWPORT,MATRIXMODE,LOADID,PUSH,POP,ROTATE,TRANSLATEF,TRANSLATED,
  FRUSTUM,BEGIN,END,VERTEX,NORMAL,COLOR,SHADMODEL,GENLISTS,NEWLIST,ENDLIST,
  CALLLIST,DELETELISTS,ENABLE,DISABLE,LIGHTFV,MATERIALFV,GETSTRING,
  DRAWBUFFER,FLUSH,GETINTEGERV,MAKECURRENT,SWAPBUFFERS,
  LOADMATRIXF,MULTMATRIXF,CLEARCOLOR,CLEARDEPTH,CLEARSTENCIL,COLOR4UB,RECTF,
  FRONTFACE,HINT,ALPHAFUNC,FOGF,FOGFV,FOGI,TEXENVF,TEXENVI,TEXPARAMETERF,
  TEXPARAMETERI,PIXELSTOREI,GETERROR,GETFLOATV,LINEWIDTH,POINTSIZE,POLYGONMODE,
  POLYGONOFFSET,SCISSOR,READPIXELS,DRAWARRAYS,DRAWELEMENTS,VERTEXPOINTER,
  COLORPOINTER,NORMALPOINTER,TEXCOORDPOINTER,ENABLECLIENTSTATE,
  DISABLECLIENTSTATE,COPYTEXSUBIMAGE2D,
  COLOR4F,COLOR3FV,COLOR4FV,VERTEX2F,VERTEX3FV,NORMAL3FV,TEXCOORD2F,
  TEXCOORD2FV,MATERIALF,LIGHTF,LIGHTMODELFV,COLORMATERIAL,GENTEXTURES,
  BINDTEXTURE,DELETETEXTURES,TEXIMAGE2D,TEXSUBIMAGE2D,COMPRESSEDTEXSUBIMAGE2D,
  COMPRESSEDTEXIMAGE2D,GENERATEMIPMAP,TEXPARAMETERFV,
  TEXPARAMETERIV,BLENDFUNC,DEPTHFUNC,DEPTHMASK,CULLFACE,STENCILFUNC,
  STENCILOP,STENCILMASK,COLORMASK,FINISH,READBUFFER,PUSHATTRIB,POPATTRIB,
  MULTMATRIXD,LOADMATRIXD,ORTHO,
  SCALEF,COLOR3D,COLOR3UB,COLOR4UBV,GETTEXIMAGE,TEXCOORD2I,TEXENVFV,VERTEX2D,
  GENERIC=250,GENERIC_STUB,CREATE_CONTEXT,EGL_MAKECURRENT,EGL_SWAP,GLX_CURRENT,GLX_BIND,
  EGL_IMAGE_TEXTURE,
  TEXGENI=263, LIGHTMODELI=264, CLIPPLANE=265
};
extern char *getenv(const char *);
extern int dprintf(int, const char *, ...);
typedef union { double d; u64 u; } du_t;
#define DB(x) (((du_t){.d=(double)(x)}).u)
/* EGL images are imported as ordinary 2D textures on Apple GL. */
#define EOM_GL_TEXTURE_EXTERNAL_OES 0x8D65
#define EOM_GL_TEXTURE_2D 0x0DE1
static GLenum eom_tex_target(GLenum t) {
  return t == EOM_GL_TEXTURE_EXTERNAL_OES ? EOM_GL_TEXTURE_2D : t;
}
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
void glOrtho(GLdouble l,GLdouble r,GLdouble b,GLdouble t,GLdouble n,GLdouble f){
  gl_call(ORTHO,DB(l),DB(r),DB(b),DB(t),DB(n),DB(f));
}
void glScalef(GLfloat x,GLfloat y,GLfloat z){ gl_call(SCALEF,DB(x),DB(y),DB(z),0,0,0); }
void glColor3d(GLdouble r,GLdouble g,GLdouble b){ gl_call(COLOR3D,DB(r),DB(g),DB(b),0,0,0); }
void glColor3ub(GLubyte r,GLubyte g,GLubyte b){
  gl_call(COLOR3UB,(u64)((u32)r|((u32)g<<8)|((u32)b<<16)),0,0,0,0,0);
}
void glColor4ubv(const GLubyte *v){ gl_call(COLOR4UBV,(u64)v,0,0,0,0,0); }
void glGetTexImage(GLenum t,GLint l,GLenum f,GLenum ty,void *p){
  s64 a[5]={(s64)t,(s64)l,(s64)f,(s64)ty,(s64)(u64)p};
  gl_call(GETTEXIMAGE,(u64)a,0,0,0,0,0);
}
void glTexCoord2i(GLint s,GLint t){ gl_call(TEXCOORD2I,(u64)s,(u64)t,0,0,0,0); }
void glTexEnvfv(GLenum t,GLenum p,const GLfloat *v){ gl_call(TEXENVFV,(u64)t,(u64)p,(u64)v,0,0,0); }
void glVertex2d(GLdouble x,GLdouble y){ gl_call(VERTEX2D,DB(x),DB(y),0,0,0,0); }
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

/* Fixed-function surface used by GL 1.x apps (Irrlicht/luanti). */
typedef unsigned char GLubyte;
void glLoadMatrixf(const GLfloat *m){ gl_call(LOADMATRIXF,(u64)m,0,0,0,0,0); }
void glMultMatrixf(const GLfloat *m){ gl_call(MULTMATRIXF,(u64)m,0,0,0,0,0); }
void glClearColor(GLclampf r,GLclampf g,GLclampf b,GLclampf a){
  gl_call(CLEARCOLOR,DB(r),DB(g),DB(b),DB(a),0,0);
}
void glClearDepth(GLdouble d){ gl_call(CLEARDEPTH,DB(d),0,0,0,0,0); }
void glClearStencil(GLint s){ gl_call(CLEARSTENCIL,(u64)s,0,0,0,0,0); }
void glColor4ub(GLubyte r,GLubyte g,GLubyte b,GLubyte a){
  gl_call(COLOR4UB,(u64)((u32)r|((u32)g<<8)|((u32)b<<16)|((u32)a<<24)),0,0,0,0,0);
}
void glRectf(GLfloat x1,GLfloat y1,GLfloat x2,GLfloat y2){
  gl_call(RECTF,DB(x1),DB(y1),DB(x2),DB(y2),0,0);
}
void glFrontFace(GLenum m){ gl_call(FRONTFACE,(u64)m,0,0,0,0,0); }
void glHint(GLenum t,GLenum m){ gl_call(HINT,(u64)t,(u64)m,0,0,0,0); }
void glAlphaFunc(GLenum f,GLclampf r){ gl_call(ALPHAFUNC,(u64)f,DB(r),0,0,0,0); }
void glFogf(GLenum p,GLfloat v){ gl_call(FOGF,(u64)p,DB(v),0,0,0,0); }
void glFogfv(GLenum p,const GLfloat *v){ gl_call(FOGFV,(u64)p,(u64)v,0,0,0,0); }
void glFogi(GLenum p,GLint v){ gl_call(FOGI,(u64)p,(u64)v,0,0,0,0); }
void glTexEnvf(GLenum t,GLenum p,GLfloat v){ gl_call(TEXENVF,(u64)t,(u64)p,DB(v),0,0,0); }
void glTexEnvi(GLenum t,GLenum p,GLint v){ gl_call(TEXENVI,(u64)t,(u64)p,(u64)v,0,0,0); }
void glTexParameterf(GLenum t,GLenum p,GLfloat v){ gl_call(TEXPARAMETERF,(u64)eom_tex_target(t),(u64)p,DB(v),0,0,0); }
void glTexParameteri(GLenum t,GLenum p,GLint v){ gl_call(TEXPARAMETERI,(u64)eom_tex_target(t),(u64)p,(u64)v,0,0,0); }
void glPixelStorei(GLenum p,GLint v){ gl_call(PIXELSTOREI,(u64)p,(u64)v,0,0,0,0); }
GLenum glGetError(void){ return (GLenum)gl_call(GETERROR,0,0,0,0,0,0); }
void glGetFloatv(GLenum n,GLfloat *v){ gl_call(GETFLOATV,(u64)n,(u64)v,0,0,0,0); }
void glLineWidth(GLfloat w){ gl_call(LINEWIDTH,DB(w),0,0,0,0,0); }
void glPointSize(GLfloat s){ gl_call(POINTSIZE,DB(s),0,0,0,0,0); }
void glPolygonMode(GLenum f,GLenum m){ gl_call(POLYGONMODE,(u64)f,(u64)m,0,0,0,0); }
void glPolygonOffset(GLfloat a,GLfloat b){ gl_call(POLYGONOFFSET,DB(a),DB(b),0,0,0,0); }
void glScissor(GLint x,GLint y,GLsizei w,GLsizei h){
  gl_call(SCISSOR,(u64)x,(u64)y,(u64)w,(u64)h,0,0);
}
void glReadPixels(GLint x,GLint y,GLsizei w,GLsizei h,GLenum f,GLenum t,void *p){
  s64 a[7]={(s64)x,(s64)y,(s64)w,(s64)h,(s64)f,(s64)t,(s64)(u64)p};
  gl_call(READPIXELS,(u64)a,0,0,0,0,0);
}
void glDrawArrays(GLenum m,GLint first,GLsizei n){ gl_call(DRAWARRAYS,(u64)m,(u64)first,(u64)n,0,0,0); }
void glDrawElements(GLenum m,GLsizei n,GLenum t,const void *idx){
  gl_call(DRAWELEMENTS,(u64)m,(u64)n,(u64)t,(u64)idx,0,0);
}
void glVertexPointer(GLint s,GLenum t,GLsizei st,const void *p){
  gl_call(VERTEXPOINTER,(u64)s,(u64)t,(u64)st,(u64)p,0,0);
}
void glColorPointer(GLint s,GLenum t,GLsizei st,const void *p){
  gl_call(COLORPOINTER,(u64)s,(u64)t,(u64)st,(u64)p,0,0);
}
void glNormalPointer(GLenum t,GLsizei st,const void *p){
  gl_call(NORMALPOINTER,(u64)t,(u64)st,(u64)p,0,0,0);
}
void glTexCoordPointer(GLint s,GLenum t,GLsizei st,const void *p){
  gl_call(TEXCOORDPOINTER,(u64)s,(u64)t,(u64)st,(u64)p,0,0);
}
void glEnableClientState(GLenum c){ gl_call(ENABLECLIENTSTATE,(u64)c,0,0,0,0,0); }
void glDisableClientState(GLenum c){ gl_call(DISABLECLIENTSTATE,(u64)c,0,0,0,0,0); }
void glCopyTexSubImage2D(GLenum t,GLint l,GLint xo,GLint yo,GLint x,GLint y,GLsizei w,GLsizei h){
  s64 a[8]={(s64)t,(s64)l,(s64)xo,(s64)yo,(s64)x,(s64)y,(s64)w,(s64)h};
  gl_call(COPYTEXSUBIMAGE2D,(u64)a,0,0,0,0,0);
}

/* GL 1.1 surface used by Irrlicht (luanti). */
void glColor4f(GLfloat r,GLfloat g,GLfloat b,GLfloat a){ gl_call(COLOR4F,DB(r),DB(g),DB(b),DB(a),0,0); }
void glColor3fv(const GLfloat *v){ gl_call(COLOR3FV,(u64)v,0,0,0,0,0); }
void glColor4fv(const GLfloat *v){ gl_call(COLOR4FV,(u64)v,0,0,0,0,0); }
void glVertex2f(GLfloat x,GLfloat y){ gl_call(VERTEX2F,DB(x),DB(y),0,0,0,0); }
void glVertex3fv(const GLfloat *v){ gl_call(VERTEX3FV,(u64)v,0,0,0,0,0); }
void glNormal3fv(const GLfloat *v){ gl_call(NORMAL3FV,(u64)v,0,0,0,0,0); }
void glTexCoord2f(GLfloat s,GLfloat t){ gl_call(TEXCOORD2F,DB(s),DB(t),0,0,0,0); }
void glTexCoord2fv(const GLfloat *v){ gl_call(TEXCOORD2FV,(u64)v,0,0,0,0,0); }
void glMaterialf(GLenum f,GLenum p,GLfloat v){ gl_call(MATERIALF,(u64)f,(u64)p,DB(v),0,0,0); }
void glLightf(GLenum l,GLenum p,GLfloat v){ gl_call(LIGHTF,(u64)l,(u64)p,DB(v),0,0,0); }
void glLightModelfv(GLenum p,const GLfloat *v){ gl_call(LIGHTMODELFV,(u64)p,(u64)v,0,0,0,0); }
void glColorMaterial(GLenum f,GLenum m){ gl_call(COLORMATERIAL,(u64)f,(u64)m,0,0,0,0); }
void glGenTextures(GLsizei n,GLuint *t){ gl_call(GENTEXTURES,(u64)n,(u64)t,0,0,0,0); }
void glBindTexture(GLenum t,GLuint x){ gl_call(BINDTEXTURE,(u64)eom_tex_target(t),(u64)x,0,0,0,0); }
void glEGLImageTargetTexture2DOES(GLenum t,void *image){
  if(getenv("GLPROCDBG")) dprintf(2,"[GL-SHIM] EGLImage target=%#x image=%p\n",t,image);
  gl_call(EGL_IMAGE_TEXTURE,(u64)eom_tex_target(t),(u64)(unsigned long)image,0,0,0,0);
}
void glEGLImageTargetTexStorageEXT(GLenum t,void *image,const GLint *attribs){
  (void)attribs;
  glEGLImageTargetTexture2DOES(t,image);
}
/* GL_OES_EGL_image: attach the EGLImage to the bound renderbuffer. There is no
 * desktop-GL renderbuffer import, so the image is imported as a texture and
 * swapped in for the renderbuffer on the framebuffer attachment it backs. */
u64 glFramebufferTexture2D(u64,u64,u64,u64,u64,u64,u64,u64);
u64 glGetFramebufferAttachmentParameteriv(u64,u64,u64,u64,u64,u64,u64,u64);
#define EOM_GL_RENDERBUFFER_BINDING 0x8CA7
#define EOM_GL_FRAMEBUFFER 0x8D40
#define EOM_GL_RENDERBUFFER 0x8D41
#define EOM_GL_FB_ATT_OBJECT_TYPE 0x8CD0
#define EOM_GL_FB_ATT_OBJECT_NAME 0x8CD1
#define EOM_GL_COLOR_ATTACHMENT0 0x8CE0
#define EOM_GL_DEPTH_ATTACHMENT 0x8D00
#define EOM_GL_STENCIL_ATTACHMENT 0x8D20
#define EOM_GL_TEXTURE_2D 0x0DE1
static GLenum eom_renderbuffer_attachment(GLint rb) {
  GLenum attachments[10];
  for (int i = 0; i < 8; ++i) attachments[i] = EOM_GL_COLOR_ATTACHMENT0 + i;
  attachments[8] = EOM_GL_DEPTH_ATTACHMENT;
  attachments[9] = EOM_GL_STENCIL_ATTACHMENT;
  for (int i = 0; i < 10; ++i) {
    u64 type = 0, name = 0;
    glGetFramebufferAttachmentParameteriv((u64)EOM_GL_FRAMEBUFFER, (u64)attachments[i],
                                         (u64)EOM_GL_FB_ATT_OBJECT_TYPE,
                                         (u64)(unsigned long)&type, 0, 0, 0, 0);
    if ((GLint)type != EOM_GL_RENDERBUFFER) continue;
    glGetFramebufferAttachmentParameteriv((u64)EOM_GL_FRAMEBUFFER, (u64)attachments[i],
                                         (u64)EOM_GL_FB_ATT_OBJECT_NAME,
                                         (u64)(unsigned long)&name, 0, 0, 0, 0);
    if ((GLint)name == rb) return attachments[i];
  }
  return 0;
}
void glEGLImageTargetRenderbufferStorageOES(GLenum target,void *image){
  if(getenv("GLPROCDBG")) dprintf(2,"[GL-SHIM] EGLImage renderbuffer target=%#x image=%p\n",target,image);
  GLint rb = 0;
  glGetIntegerv(EOM_GL_RENDERBUFFER_BINDING,&rb);
  if(!rb) return;
  GLenum attachment = eom_renderbuffer_attachment(rb);
  if(!attachment) return;
  GLuint tex = 0;
  glGenTextures(1,&tex);
  if(!tex) return;
  glBindTexture(EOM_GL_TEXTURE_2D,tex);
  glEGLImageTargetTexture2DOES(EOM_GL_TEXTURE_2D,image);
  glFramebufferTexture2D((u64)EOM_GL_FRAMEBUFFER, (u64)attachment, (u64)EOM_GL_TEXTURE_2D, (u64)tex,
                         0, 0, 0, 0);
}
void glDeleteTextures(GLsizei n,const GLuint *t){ gl_call(DELETETEXTURES,(u64)n,(u64)t,0,0,0,0); }
void glTexImage2D(GLenum t,GLint l,GLint ifmt,GLsizei w,GLsizei h,GLint b,GLenum f,GLenum ty,const void *p){
  s64 a[9]={(s64)t,(s64)l,(s64)ifmt,(s64)w,(s64)h,(s64)b,(s64)f,(s64)ty,(s64)(u64)p};
  gl_call(TEXIMAGE2D,(u64)a,0,0,0,0,0);
}
void glTexSubImage2D(GLenum t,GLint l,GLint x,GLint y,GLsizei w,GLsizei h,GLenum f,GLenum ty,const void *p){
  s64 a[9]={(s64)t,(s64)l,(s64)x,(s64)y,(s64)w,(s64)h,(s64)f,(s64)ty,(s64)(u64)p};
  gl_call(TEXSUBIMAGE2D,(u64)a,0,0,0,0,0);
}
void glCompressedTexSubImage2D(GLenum t,GLint l,GLint x,GLint y,GLsizei w,GLsizei h,GLenum f,GLsizei s,const void *p){
  s64 a[9]={(s64)t,(s64)l,(s64)x,(s64)y,(s64)w,(s64)h,(s64)f,(s64)s,(s64)(u64)p};
  gl_call(COMPRESSEDTEXSUBIMAGE2D,(u64)a,0,0,0,0,0);
}
void glCompressedTexImage2D(GLenum t,GLint l,GLenum ifmt,GLsizei w,GLsizei h,GLint b,GLsizei s,const void *p){
  s64 a[8]={(s64)t,(s64)l,(s64)ifmt,(s64)w,(s64)h,(s64)b,(s64)s,(s64)(u64)p};
  gl_call(COMPRESSEDTEXIMAGE2D,(u64)a,0,0,0,0,0);
}
void glGenerateMipmap(GLenum t){ gl_call(GENERATEMIPMAP,(u64)eom_tex_target(t),0,0,0,0,0); }
void glTexParameterfv(GLenum t,GLenum p,const GLfloat *v){ gl_call(TEXPARAMETERFV,(u64)eom_tex_target(t),(u64)p,(u64)v,0,0,0); }
void glTexParameteriv(GLenum t,GLenum p,const GLint *v){ gl_call(TEXPARAMETERIV,(u64)eom_tex_target(t),(u64)p,(u64)v,0,0,0); }
void glBlendFunc(GLenum s,GLenum d){ gl_call(BLENDFUNC,(u64)s,(u64)d,0,0,0,0); }
void glDepthFunc(GLenum f){ gl_call(DEPTHFUNC,(u64)f,0,0,0,0,0); }
void glDepthMask(GLboolean m){ gl_call(DEPTHMASK,(u64)m,0,0,0,0,0); }
void glCullFace(GLenum m){ gl_call(CULLFACE,(u64)m,0,0,0,0,0); }
void glStencilFunc(GLenum f,GLint r,GLuint m){ gl_call(STENCILFUNC,(u64)f,(u64)r,(u64)m,0,0,0); }
void glStencilOp(GLenum a,GLenum b,GLenum c){ gl_call(STENCILOP,(u64)a,(u64)b,(u64)c,0,0,0); }
void glStencilMask(GLuint m){ gl_call(STENCILMASK,(u64)m,0,0,0,0,0); }
void glColorMask(GLboolean r,GLboolean g,GLboolean b,GLboolean a){
  gl_call(COLORMASK,(u64)((u32)r|((u32)g<<8)|((u32)b<<16)|((u32)a<<24)),0,0,0,0,0);
}
void glFinish(void){ gl_call(FINISH,0,0,0,0,0,0); }
void glReadBuffer(GLenum m){ gl_call(READBUFFER,(u64)m,0,0,0,0,0); }
void glPushAttrib(GLbitfield m){ gl_call(PUSHATTRIB,(u64)m,0,0,0,0,0); }
void glPopAttrib(void){ gl_call(POPATTRIB,0,0,0,0,0,0); }
void glMultMatrixd(const GLdouble *m){ gl_call(MULTMATRIXD,(u64)m,0,0,0,0,0); }
void glLoadMatrixd(const GLdouble *m){ gl_call(LOADMATRIXD,(u64)m,0,0,0,0,0); }

/* GLX */
typedef void *GLXContext;
typedef void *GLXDrawable;
typedef struct __GLXFBConfigRec *GLXFBConfig;
static int eom_fbconfig;
/* Display of the current GLX context, reported to apps (GLEW checks it). */
/* Layout of the guest libX11's XVisualInfo (LP64). */
typedef struct {
  void *visual; unsigned long visualid; int screen, depth, c_class;
  unsigned long red_mask, green_mask, blue_mask; int colormap_size, bits_per_rgb;
} XVisualInfo;
extern void *malloc(unsigned long);
extern void *dlopen(const char *, int);
extern void *dlsym(void *, const char *);
extern char *getenv(const char *);
extern int dprintf(int, const char *, ...);
/* Resolved at runtime: a weak reference stays NULL when libX11 is loaded
 * after the shim. With the ElfOnMac x11 shim (no real Xlib) it stays NULL. */
typedef int (*x_match_visual_t)(void *, int, int, int, XVisualInfo *);
static x_match_visual_t x_match_visual;
static void *x11_handle;
static XVisualInfo fallback_vi;
/* Visual selected through this shim; the host uses it when the window has
 * not reached the server yet. */
static unsigned long eom_last_visualid;
static x_match_visual_t load_x_match_visual(void) {
  if (!x_match_visual) {
    if (!x11_handle)
      x11_handle = dlopen("libX11.so.6", 1);
    if (x11_handle)
      x_match_visual = (x_match_visual_t)dlsym(x11_handle, "XMatchVisualInfo");
  }
  return x_match_visual;
}
typedef void *(*x_open_display_t)(const char *);
static x_open_display_t x_open_display;
/* Flushes the guest Xlib queue before the host GLX context is made current:
 * the window creation may still be buffered in the guest connection, and the
 * host GLX connection (a separate X connection) would see BadDrawable. */
typedef int (*x_sync_t)(void *, int);
static x_sync_t x_sync_fn;
static x_sync_t load_x_sync(void) {
  if (!x_sync_fn) {
    if (!x11_handle)
      x11_handle = dlopen("libX11.so.6", 1);
    if (x11_handle)
      x_sync_fn = (x_sync_t)dlsym(x11_handle, "XSync");
  }
  return x_sync_fn;
}
static x_open_display_t load_x_open_display(void) {
  if (!x_open_display) {
    if (!x11_handle)
      x11_handle = dlopen("libX11.so.6", 1);
    if (x11_handle)
      x_open_display = (x_open_display_t)dlsym(x11_handle, "XOpenDisplay");
  }
  return x_open_display;
}
extern char *getenv(const char *);
static void glx_trace(const char *fn, long a, long b) {
  if (!getenv("EOM_GLX_TRACE"))
    return;
  dprintf(2, "[GLX] %s %#lx %#lx\n", fn, (unsigned long)a, (unsigned long)b);
}

/* Proves which libGL image a process actually loaded when tracing. */
__attribute__((constructor)) static void eom_glx_shim_loaded(void) {
  if (getenv("EOM_GLX_TRACE"))
    dprintf(2, "[GLX] libGL shim loaded\n");
}

XVisualInfo *glXChooseVisual(void *d,int s,int *a){
  (void)a;
  glx_trace("glXChooseVisual", s, 0);
  if (load_x_match_visual()) {
    XVisualInfo matched;
    /* 4 == TrueColor */
    if (!x_match_visual(d, s, 24, 4, &matched)) {
      glx_trace("glXChooseVisual-nomatch", s, 0);
      return 0;
    }
    glx_trace("glXChooseVisual-visual", (long)matched.visualid, 0);
    /* Real libX11 callers XFree() the visual, so it must come from malloc. */
    XVisualInfo *vi = (XVisualInfo *)malloc(sizeof(*vi));
    if (vi) *vi = matched;
    eom_last_visualid = matched.visualid;
    return vi;
  }
  /* ElfOnMac x11 shim: XFree is a no-op and window visuals are ignored. */
  fallback_vi.visual = (void *)0x22;
  fallback_vi.screen = s;
  fallback_vi.depth = 24;
  fallback_vi.c_class = 4;
  eom_last_visualid = 0x22;
  return &fallback_vi;
}
/* Core-profile contexts are tagged so glXMakeCurrent can pick the right
 * path per context: SDL may hold several (a legacy probe context and the
 * real GL3+ one) in the same process. */
#define EOM_CORE_CONTEXT ((GLXContext)2)
GLXContext glXCreateContext(void *d,void *v,GLXContext sh,int dir){
  glx_trace("glXCreateContext", dir, (long)v);
  (void)d;(void)v;(void)sh;(void)dir;
  /* Legacy entry point: request the compatibility context. Apps that want
   * 3.2/4.1 core call glXCreateContextAttribsARB. Returning the core marker
   * here switched contexts after fixed-function apps had already recorded
   * display lists in the core context, losing them. */
  if (!gl_call(CREATE_CONTEXT,0,0,0,0,0,0))
    return 0;
  return (GLXContext)1;
}
GLXContext glXCreateContextAttribsARB(void *d,GLXFBConfig c,GLXContext sh,int dir,
                                     const int *attribs){
  glx_trace("glXCreateContextAttribsARB", dir, (long)attribs);
  (void)d;(void)c;(void)sh;(void)dir;
  if (getenv("ELFONMAC_DEBUG"))
    for (const int *a = attribs; a && a[0]; a += 2)
      dprintf(2, "[GLXCTX] %#x=%d\n", a[0], a[1]);
  int major = 0, profile = 0;
  for (const int *a = attribs; a && a[0]; a += 2) {
    if (a[0] == 0x2091) major = a[1];        /* GLX_CONTEXT_MAJOR_VERSION_ARB */
    else if (a[0] == 0x9126) profile = a[1]; /* GLX_CONTEXT_PROFILE_MASK_ARB */
  }
  /* Apple exposes only a legacy 2.1 compatibility context or a 3.2/4.1 core
   * one. There is no >= 3 compatibility profile on macOS, so a 3.0+ request
   * (even one asking for a compatibility profile) gets the core context,
   * which is the only way to provide GL 3 features here. A pre-3.0 or
   * version-less request keeps the legacy context. */
  if (major == 0 || major < 3)
    return (GLXContext)1;
  if (!gl_call(CREATE_CONTEXT,1,0,0,0,0,0))
    return 0;
  return EOM_CORE_CONTEXT;
}
void glXDestroyContext(void *d,GLXContext c){(void)d;(void)c;}
int glXMakeCurrent(void *d,Window w,GLXContext c){
  glx_trace("glXMakeCurrent", (long)w, (long)c);
  if (!c)
    return !w && gl_call(GLX_BIND, 0, 0, 0, 0, 0, 0);
  if (!d || !w)
    return 0;
  /* The guest's Xlib connection owns the window; flush it so the host GLX
   * connection (opened by ElfOnMac) finds the drawable on the server. */
  int sr = -1;
  if (x_sync_fn || load_x_sync())
    sr = x_sync_fn(d, 0);
  /* EGL_MAKECURRENT carries an offscreen marker in arg 1, not a visual:
   * passing the visual id there made a windowed GLX drawable look like a
   * pbuffer and the presenter lost the window. */
  u32 op = c == EOM_CORE_CONTEXT ? EGL_MAKECURRENT : MAKECURRENT;
  int r1 = op == EGL_MAKECURRENT
      ? (int)gl_call(op, (u64)w, 0, 0, 0, 0, 0)
      : (int)gl_call(op, (u64)w, eom_last_visualid, (u64)(long)sr, 0, 0, 0);
  int r2 = r1 ? (int)gl_call(GLX_BIND, (u64)d, (u64)w, (u64)c, 0, 0, 0) : 0;
  glx_trace("glXMakeCurrent-r", r1, r2);
  return r1 && r2;
}
Window glXCreateWindow(void *display, GLXFBConfig config, Window window, const int *attributes) {
  (void)display;
  return config && (!attributes || !attributes[0]) ? window : 0;
}
void glXDestroyWindow(void *display, Window window) {
  /* A GLX window aliases an X window owned by the guest's Xlib caller. */
  (void)display;
  (void)window;
}
int glXMakeContextCurrent(void *display, Window draw, Window read, GLXContext context) {
  return draw == read && glXMakeCurrent(display, draw, context);
}
void *glXGetCurrentDisplay(void){return (void *)gl_call(GLX_CURRENT, 0, 0, 0, 0, 0, 0);}
int glXSwapBuffers(void *d,Window w){return (int)gl_call(SWAPBUFFERS,(u64)d,(u64)w,0,0,0,0);}
/* GLX sync entry points: ANGLE's GLX display resolves them with dlsym and
 * fails eglInitialize when they are missing. X calls in this shim are
 * synchronous, so glXWaitX has nothing to wait for; glXWaitGL maps to FINISH. */
void glXWaitX(void){}
void glXWaitGL(void){ gl_call(FINISH,0,0,0,0,0,0); }
/* Offscreen and swap-counter GLX entry points: ANGLE resolves every one of
 * them during display initialization. The shim has no pbuffer/pixmap surfaces
 * nor swap counters, so creation returns a distinct synthetic id and the sync
 * queries fail cleanly. */
unsigned long glXCreatePbuffer(void *d,GLXFBConfig c,const int *a){
  (void)d;(void)c;(void)a;return 0xe0a0001UL;
}
void glXDestroyPbuffer(void *d,unsigned long p){(void)d;(void)p;}
unsigned long glXCreatePixmap(void *d,GLXFBConfig c,unsigned long pix,const int *a){
  (void)d;(void)c;(void)a;return pix ? pix : 0xe0a0002UL;
}
void glXDestroyPixmap(void *d,unsigned long p){(void)d;(void)p;}
void glXBindTexImageEXT(void *d,GLXDrawable w,int b,const int *a){
  (void)d;(void)w;(void)b;(void)a;
}
void glXReleaseTexImageEXT(void *d,GLXDrawable w,int b){(void)d;(void)w;(void)b;}
int glXGetMscRateOML(void *d,GLXDrawable w,int *num,int *den){
  (void)d;(void)w;if(num)*num=0;if(den)*den=0;return 0;
}
int glXGetSyncValuesOML(void *d,GLXDrawable w,long long *ust,long long *msc,long long *sbc){
  (void)d;(void)w;if(ust)*ust=0;if(msc)*msc=0;if(sbc)*sbc=0;return 0;
}
char *glXGetScreenDriver(void *d,int scr){(void)d;(void)scr;return (char *)"swrast";}
/* GLX_SGI_video_sync: a monotonic frame counter. There is no host refresh
 * source to wait on, so the counter advances on each query/wait. */
static unsigned g_video_sync_count;
int glXGetVideoSyncSGI(unsigned *count){
  g_video_sync_count++;
  if(count)*count=g_video_sync_count;
  return 0;
}
int glXWaitVideoSyncSGI(int divisor,int remainder,unsigned *count){
  if(divisor>0){
    unsigned d=(unsigned)divisor, rem=(unsigned)remainder;
    while((g_video_sync_count%d)!=rem)g_video_sync_count++;
  }
  if(count)*count=g_video_sync_count;
  return 0;
}
const char *glXQueryExtensionsString(void *d,int s){
  (void)d;(void)s;
  return "GLX_ARB_get_proc_address GLX_ARB_create_context GLX_ARB_create_context_profile GLX_SGI_video_sync";
}
int glXQueryDrawable(void *d,GLXDrawable w,int attr,unsigned int *v){
  (void)d;(void)w;(void)attr;if(v)*v=0;return 1;
}
int glXQueryExtension(void *d,int *error_base,int *event_base){
  glx_trace("glXQueryExtension", 0, 0);
  (void)d;if(error_base)*error_base=0;if(event_base)*event_base=0;return 1;
}
GLXContext glXGetCurrentContext(void){return (GLXContext)gl_call(GLX_CURRENT, 2, 0, 0, 0, 0, 0);}
GLXDrawable glXGetCurrentDrawable(void){return (GLXDrawable)gl_call(GLX_CURRENT, 1, 0, 0, 0, 0, 0);}
GLXDrawable glXGetCurrentReadDrawable(void) { return glXGetCurrentDrawable(); }
/* Defined below; declared here so the GLX proc table can reference them. */
int glXQueryVersion(void *, int *, int *);
const char *glXGetClientString(void *, int);
const char *glXQueryServerString(void *, int, int);
int glXGetConfig(void *, XVisualInfo *, int, int *);
GLXFBConfig *glXChooseFBConfig(void *, int, const int *, int *);
GLXFBConfig *glXGetFBConfigs(void *, int, int *);
int glXGetFBConfigAttrib(void *, GLXFBConfig, int, int *);
int glXQueryContext(void *, GLXContext, int, int *);
XVisualInfo *glXGetVisualFromFBConfig(void *, GLXFBConfig);
GLXContext glXCreateNewContext(void *, GLXFBConfig, int, GLXContext, int);
GLXContext glXCreateContextAttribsARB(void *, GLXFBConfig, GLXContext, int,
                                     const int *);
int glXIsDirect(void *, GLXContext);
void *glXGetProcAddressARB(const char *);
void *glXGetProcAddress(const char *);
int glXGetVideoSyncSGI(unsigned *);
int glXWaitVideoSyncSGI(int, int, unsigned *);
int glXGetSwapIntervalMESA(void);
int glXSwapIntervalMESA(int);
int glXSwapIntervalSGI(int);
int glXSwapIntervalEXT(void *, Window, int);
void glRasterPos2f(GLfloat, GLfloat);
void glListBase(GLuint);
void glCallLists(GLsizei, GLenum, const void *);
#define EOM_GL_PROC(f) {#f,(void *)f}
static const struct { const char *name; void *fn; } gl_procs[] = {
  EOM_GL_PROC(glBegin), EOM_GL_PROC(glCallList), EOM_GL_PROC(glClear),
  EOM_GL_PROC(glRasterPos2f), EOM_GL_PROC(glListBase), EOM_GL_PROC(glCallLists),
  EOM_GL_PROC(glColor3f), EOM_GL_PROC(glDeleteLists), EOM_GL_PROC(glDisable),
  EOM_GL_PROC(glDrawBuffer), EOM_GL_PROC(glEnable), EOM_GL_PROC(glEnd),
  EOM_GL_PROC(glEndList), EOM_GL_PROC(glFlush), EOM_GL_PROC(glFrustum),
  EOM_GL_PROC(glGenLists), EOM_GL_PROC(glGetIntegerv), EOM_GL_PROC(glGetString),
  EOM_GL_PROC(glLightfv), EOM_GL_PROC(glLoadIdentity), EOM_GL_PROC(glMaterialfv),
  EOM_GL_PROC(glMatrixMode), EOM_GL_PROC(glNewList), EOM_GL_PROC(glNormal3f),
  EOM_GL_PROC(glPopMatrix), EOM_GL_PROC(glPushMatrix), EOM_GL_PROC(glRotatef),
  EOM_GL_PROC(glShadeModel), EOM_GL_PROC(glTranslated), EOM_GL_PROC(glTranslatef),
  EOM_GL_PROC(glVertex3f), EOM_GL_PROC(glViewport),
  EOM_GL_PROC(glLoadMatrixf), EOM_GL_PROC(glMultMatrixf), EOM_GL_PROC(glClearColor),
  EOM_GL_PROC(glClearDepth), EOM_GL_PROC(glClearStencil), EOM_GL_PROC(glColor4ub),
  EOM_GL_PROC(glRectf), EOM_GL_PROC(glFrontFace), EOM_GL_PROC(glHint),
  EOM_GL_PROC(glAlphaFunc), EOM_GL_PROC(glFogf), EOM_GL_PROC(glFogfv),
  EOM_GL_PROC(glFogi), EOM_GL_PROC(glTexEnvf), EOM_GL_PROC(glTexEnvi),
  EOM_GL_PROC(glTexParameterf), EOM_GL_PROC(glTexParameteri),
  EOM_GL_PROC(glPixelStorei), EOM_GL_PROC(glGetError), EOM_GL_PROC(glGetFloatv),
  EOM_GL_PROC(glLineWidth), EOM_GL_PROC(glPointSize), EOM_GL_PROC(glPolygonMode),
  EOM_GL_PROC(glPolygonOffset), EOM_GL_PROC(glScissor), EOM_GL_PROC(glReadPixels),
  EOM_GL_PROC(glDrawArrays), EOM_GL_PROC(glDrawElements),
  EOM_GL_PROC(glVertexPointer), EOM_GL_PROC(glColorPointer),
  EOM_GL_PROC(glNormalPointer), EOM_GL_PROC(glTexCoordPointer),
  EOM_GL_PROC(glEnableClientState), EOM_GL_PROC(glDisableClientState),
  EOM_GL_PROC(glCopyTexSubImage2D), EOM_GL_PROC(glColor4f), EOM_GL_PROC(glColor3fv),
  EOM_GL_PROC(glColor4fv), EOM_GL_PROC(glVertex2f), EOM_GL_PROC(glVertex3fv),
  EOM_GL_PROC(glNormal3fv), EOM_GL_PROC(glTexCoord2f), EOM_GL_PROC(glTexCoord2fv),
  EOM_GL_PROC(glMaterialf), EOM_GL_PROC(glLightf), EOM_GL_PROC(glLightModelfv),
  EOM_GL_PROC(glColorMaterial), EOM_GL_PROC(glGenTextures), EOM_GL_PROC(glBindTexture),
  EOM_GL_PROC(glEGLImageTargetTexture2DOES), EOM_GL_PROC(glEGLImageTargetTexStorageEXT),
  EOM_GL_PROC(glEGLImageTargetRenderbufferStorageOES),
  EOM_GL_PROC(glDeleteTextures), EOM_GL_PROC(glTexImage2D), EOM_GL_PROC(glTexSubImage2D),
  EOM_GL_PROC(glCompressedTexSubImage2D), EOM_GL_PROC(glCompressedTexImage2D),
  EOM_GL_PROC(glGenerateMipmap),
  EOM_GL_PROC(glTexParameterfv), EOM_GL_PROC(glTexParameteriv), EOM_GL_PROC(glBlendFunc),
  EOM_GL_PROC(glDepthFunc), EOM_GL_PROC(glDepthMask), EOM_GL_PROC(glCullFace),
  EOM_GL_PROC(glStencilFunc), EOM_GL_PROC(glStencilOp), EOM_GL_PROC(glStencilMask),
  EOM_GL_PROC(glColorMask), EOM_GL_PROC(glFinish), EOM_GL_PROC(glReadBuffer),
  EOM_GL_PROC(glPushAttrib), EOM_GL_PROC(glPopAttrib), EOM_GL_PROC(glMultMatrixd),
  EOM_GL_PROC(glLoadMatrixd), EOM_GL_PROC(glOrtho),
  EOM_GL_PROC(glScalef), EOM_GL_PROC(glColor3d), EOM_GL_PROC(glColor3ub),
  EOM_GL_PROC(glColor4ubv), EOM_GL_PROC(glGetTexImage), EOM_GL_PROC(glTexCoord2i),
  EOM_GL_PROC(glTexEnvfv), EOM_GL_PROC(glVertex2d),
};
/* SDL/Irrlicht query even the GLX entry points through glXGetProcAddress. */
static const struct { const char *name; void *fn; } glx_procs[] = {
  EOM_GL_PROC(glXChooseVisual), EOM_GL_PROC(glXCreateContext),
  EOM_GL_PROC(glXDestroyContext), EOM_GL_PROC(glXMakeCurrent),
  EOM_GL_PROC(glXCreateWindow), EOM_GL_PROC(glXDestroyWindow), EOM_GL_PROC(glXMakeContextCurrent),
  EOM_GL_PROC(glXSwapBuffers), EOM_GL_PROC(glXWaitX), EOM_GL_PROC(glXWaitGL),
  EOM_GL_PROC(glXCreatePbuffer), EOM_GL_PROC(glXDestroyPbuffer),
  EOM_GL_PROC(glXCreatePixmap), EOM_GL_PROC(glXDestroyPixmap),
  EOM_GL_PROC(glXBindTexImageEXT), EOM_GL_PROC(glXReleaseTexImageEXT),
  EOM_GL_PROC(glXGetMscRateOML), EOM_GL_PROC(glXGetSyncValuesOML),
  EOM_GL_PROC(glXGetVideoSyncSGI), EOM_GL_PROC(glXWaitVideoSyncSGI),
  EOM_GL_PROC(glXGetScreenDriver),
  EOM_GL_PROC(glXQueryExtensionsString),
  EOM_GL_PROC(glXQueryDrawable), EOM_GL_PROC(glXQueryExtension),
  EOM_GL_PROC(glXGetCurrentContext), EOM_GL_PROC(glXGetCurrentDrawable),
  EOM_GL_PROC(glXGetCurrentReadDrawable), EOM_GL_PROC(glXQueryContext),
  EOM_GL_PROC(glXGetCurrentDisplay),
  EOM_GL_PROC(glXQueryVersion),
  EOM_GL_PROC(glXGetClientString), EOM_GL_PROC(glXQueryServerString),
  EOM_GL_PROC(glXGetConfig), EOM_GL_PROC(glXChooseFBConfig),
  EOM_GL_PROC(glXGetFBConfigs), EOM_GL_PROC(glXGetFBConfigAttrib),
  EOM_GL_PROC(glXGetVisualFromFBConfig), EOM_GL_PROC(glXCreateNewContext),
  EOM_GL_PROC(glXCreateContextAttribsARB),
  EOM_GL_PROC(glXIsDirect), EOM_GL_PROC(glXGetProcAddressARB),
  EOM_GL_PROC(glXGetProcAddress), EOM_GL_PROC(glXGetSwapIntervalMESA),
  EOM_GL_PROC(glXSwapIntervalMESA), EOM_GL_PROC(glXSwapIntervalSGI),
  EOM_GL_PROC(glXSwapIntervalEXT),
};
/* ---- universal GL forwarding ----------------------------------------
 * Apps load hundreds of GL entry points by name. Unknown gl* names get a
 * tiny stub that puts the name in x16 and jumps to eom_gl_trampoline; the
 * trampoline saves the full argument ABI (x0-x7, d0-d7), calls the host
 * with a pointer to that block, and restores the return registers. The host
 * resolves the name with dlsym and calls it with the same registers, so no
 * per-function binding is needed. */
#if defined(__aarch64__)
__attribute__((used, noinline)) void eom_gl_slow(u64 *blk) {
  mod_sys6(0x1000 + GENERIC, (s64)(u64)blk, 0, 0, 0, 0, 0);
}

__attribute__((naked)) void eom_gl_trampoline(void) {
  __asm__ volatile(
      "sub sp, sp, #256\n"
      "stp x0, x1, [sp, #0]\n"
      "stp x2, x3, [sp, #16]\n"
      "stp x4, x5, [sp, #32]\n"
      "stp x6, x7, [sp, #48]\n"
      "stp d0, d1, [sp, #64]\n"
      "stp d2, d3, [sp, #80]\n"
      "stp d4, d5, [sp, #96]\n"
      "stp d6, d7, [sp, #112]\n"
      "stp x30, x16, [sp, #128]\n"
      /* Integer args beyond x7 travel on the stack: keep four of them so
       * entry points such as glBlitFramebuffer/glTexImage3D see all args. */
      "ldp x8, x9, [sp, #256]\n"
      "stp x8, x9, [sp, #144]\n"
      "ldp x8, x9, [sp, #272]\n"
      "stp x8, x9, [sp, #160]\n"
      "ldp x8, x9, [sp, #288]\n"
      "stp x8, x9, [sp, #176]\n"
      "ldp x8, x9, [sp, #304]\n"
      "stp x8, x9, [sp, #192]\n"
      "mov x0, sp\n"
      "bl eom_gl_slow\n"
      "ldp x0, x1, [sp, #0]\n"
      "ldp d0, d1, [sp, #64]\n"
      "ldp x30, x16, [sp, #128]\n"
      "add sp, sp, #256\n"
      "ret\n");
}

/* The host owns the JIT arena and serializes creation and caching. */
static void *generic_stub(const char *name) {
  return (void *)(unsigned long)gl_call(
      GENERIC_STUB, (u64)(unsigned long)name,
      (u64)(unsigned long)eom_gl_trampoline, 0, 0, 0, 0);
}
#elif defined(__x86_64__)
/* Mach-O prefixes C symbols with an underscore; the raw asm reference does
 * not go through the C name mangling. */
#if defined(__APPLE__)
#define EOM_GL_SLOW_SYM "_eom_gl_slow"
#else
#define EOM_GL_SLOW_SYM "eom_gl_slow"
#endif
__attribute__((used, noinline)) void eom_gl_slow(u64 *blk) {
  mod_sys6(0x1000 + GENERIC, (s64)(u64)blk, 0, 0, 0, 0, 0);
}

/* Same block layout as the AArch64 trampoline: [0..7] integer args,
 * [8..15] SSE args, [17] entry-point name, [18..25] stack args. */
__attribute__((naked)) void eom_gl_trampoline(void) {
  __asm__ volatile(
      "sub $216, %rsp\n"
      "mov %rdi, 0(%rsp)\n"
      "mov %rsi, 8(%rsp)\n"
      "mov %rdx, 16(%rsp)\n"
      "mov %rcx, 24(%rsp)\n"
      "mov %r8, 32(%rsp)\n"
      "mov %r9, 40(%rsp)\n"
      "movsd %xmm0, 64(%rsp)\n"
      "movsd %xmm1, 72(%rsp)\n"
      "movsd %xmm2, 80(%rsp)\n"
      "movsd %xmm3, 88(%rsp)\n"
      "movsd %xmm4, 96(%rsp)\n"
      "movsd %xmm5, 104(%rsp)\n"
      "movsd %xmm6, 112(%rsp)\n"
      "movsd %xmm7, 120(%rsp)\n"
      "mov %r10, 136(%rsp)\n"
      /* Stack arguments (arg 7+) start above the return address. */
      "mov 224(%rsp), %rax\n"
      "mov %rax, 144(%rsp)\n"
      "mov 232(%rsp), %rax\n"
      "mov %rax, 152(%rsp)\n"
      "mov 240(%rsp), %rax\n"
      "mov %rax, 160(%rsp)\n"
      "mov 248(%rsp), %rax\n"
      "mov %rax, 168(%rsp)\n"
      "mov 256(%rsp), %rax\n"
      "mov %rax, 176(%rsp)\n"
      "mov 264(%rsp), %rax\n"
      "mov %rax, 184(%rsp)\n"
      "mov 272(%rsp), %rax\n"
      "mov %rax, 192(%rsp)\n"
      "mov 280(%rsp), %rax\n"
      "mov %rax, 200(%rsp)\n"
      "mov %rsp, %rdi\n"
      "call " EOM_GL_SLOW_SYM "\n"
      "mov 0(%rsp), %rax\n"
      "movsd 64(%rsp), %xmm0\n"
      "add $216, %rsp\n"
      "ret\n");
}

static void *generic_stub(const char *name) {
#if defined(EOM_GL_SHIM_HOST_TEST)
  /* Host ABI test: no guest syscall transport exists on macOS. */
  (void)name;
  return 0;
#else
  return (void *)(unsigned long)gl_call(
      GENERIC_STUB, (u64)(unsigned long)name,
      (u64)(unsigned long)eom_gl_trampoline, 0, 0, 0, 0);
#endif
}
#else
static void *generic_stub(const char *name) { (void)name; return 0; }
#endif

extern char *getenv(const char *);
extern int dprintf(int, const char *, ...);
void *glXGetProcAddressARB(const char *n){
  if(!n) return 0;
  for(unsigned i=0;i<sizeof(gl_procs)/sizeof(gl_procs[0]);i++){
    const char *a=n,*b=gl_procs[i].name;
    while(*a&&*a==*b){a++;b++;}
    if(*a==*b) { if(getenv("GLPROCDBG")) dprintf(2,"[GLPROC] hit %s\n",n); return gl_procs[i].fn; }
  }
  for(unsigned i=0;i<sizeof(glx_procs)/sizeof(glx_procs[0]);i++){
    const char *a=n,*b=glx_procs[i].name;
    while(*a&&*a==*b){a++;b++;}
    if(*a==*b) { if(getenv("GLPROCDBG")) dprintf(2,"[GLPROC] hit %s\n",n); return glx_procs[i].fn; }
  }
  /* Unknown GL entry point: forward it generically to the host. GLX names
   * are not forwarded -- the host's GLX talks to the guest X server. */
  if(n[0]=='g'&&n[1]=='l'&&n[2]>='A'&&n[2]<='Z'&&n[2]!='X'){
    void *stub=generic_stub(n);
    if(stub){
      if(getenv("GLPROCDBG")) dprintf(2,"[GL-PROC] stub %s\n",n);
      return stub;
    }
  }
  if(getenv("GLPROCDBG")) dprintf(2,"[GL-PROC] miss %s\n",n);
  return 0;
}
void *glXGetProcAddress(const char *n){ return glXGetProcAddressARB(n); }
int glXGetSwapIntervalMESA(void){return 1;}
int glXSwapIntervalMESA(int v){(void)v;return 0;}
int glXSwapIntervalSGI(int v){(void)v;return 0;}
int glXSwapIntervalEXT(void *d,Window w,int v){(void)d;(void)w;(void)v;return 0;}

/* ---- GLX 1.3/1.4 entry points (glxinfo, SDL, GTK...) -------------------
 * Rendering goes through the host CGL context, so a single TrueColor
 * window config describes every visual. */
typedef struct __GLXFBConfigRec *GLXFBConfig;
static int eom_fbconfig;

static int glx_attrib(int a) {
  switch (a) {
  case 1: return 1;        /* GLX_USE_GL */
  case 2: return 24;       /* GLX_BUFFER_SIZE */
  case 4: return 1;        /* GLX_RGBA */
  case 5: return 1;        /* GLX_DOUBLEBUFFER */
  case 8: case 9: case 10: case 11: return 8; /* RGBA sizes */
  case 12: return 24;      /* GLX_DEPTH_SIZE */
  case 13: return 8;       /* GLX_STENCIL_SIZE */
  case 0x20: return 0x8000; /* GLX_CONFIG_CAVEAT -> GLX_NONE */
  case 0x22: return 0x8002; /* GLX_X_VISUAL_TYPE -> GLX_TRUE_COLOR */
  case 0x800b: return 0x22; /* GLX_VISUAL_ID */
  case 0x800c: return 0;    /* GLX_SCREEN */
  case 0x8010: return 1 | 2; /* GLX_DRAWABLE_TYPE -> WINDOW|PIXMAP */
  case 0x8011: return 1;    /* GLX_RENDER_TYPE -> GLX_RGBA_BIT */
  case 0x8012: return 1;    /* GLX_X_RENDERABLE */
  case 0x8013: return 0x22; /* GLX_FBCONFIG_ID */
  case 0x20D0: return 1;    /* GLX_BIND_TO_TEXTURE_RGB_EXT */
  case 0x20D1: return 1;    /* GLX_BIND_TO_TEXTURE_RGBA_EXT */
  case 0x20D3: return 2;    /* GLX_BIND_TO_TEXTURE_TARGETS_EXT -> 2D */
  case 0x20D4: return 0;    /* GLX_Y_INVERTED_EXT */
  case 0x8016: case 0x8017: return 4096; /* GLX_MAX_PBUFFER_WIDTH/HEIGHT */
  case 0x8018: return 4096 * 4096;      /* GLX_MAX_PBUFFER_PIXELS */
  case 100000: return 0;   /* GLX_SAMPLE_BUFFERS */
  case 100001: return 0;   /* GLX_SAMPLES */
  default: return 0;
  }
}

int glXQueryVersion(void *d, int *major, int *minor) {
  glx_trace("glXQueryVersion", d ? 1 : 0, 0);
  if (!d) { if (major) *major = 0; if (minor) *minor = 0; return 0; }
  if (major) *major = 1;
  if (minor) *minor = 4;
  return 1;
}
const char *glXGetClientString(void *d, int name) {
  (void)d;
  switch (name) {
  case 1: return "ElfOnMac";        /* GLX_VENDOR */
  case 2: return "1.4 ElfOnMac";    /* GLX_VERSION */
  default: return "";              /* GLX_EXTENSIONS */
  }
}
const char *glXQueryServerString(void *d, int screen, int name) {
  (void)d; (void)screen;
  return glXGetClientString(0, name);
}
int glXGetConfig(void *d, XVisualInfo *vi, int attrib, int *value) {
  glx_trace("glXGetConfig", attrib, 0);
  (void)d; (void)vi;
  if (!value) return 1;
  *value = glx_attrib(attrib);
  return 0;
}
GLXFBConfig *glXChooseFBConfig(void *d, int screen, const int *attribs, int *nelements) {
  glx_trace("glXChooseFBConfig", screen, 0);
  (void)screen; (void)attribs;
  /* GLX requires a valid display; keep the ABI test's NULL probe honest
   * instead of handing back a config for a display we never talked to. */
  if (!d) { if (nelements) *nelements = 0; return 0; }
  GLXFBConfig *list = (GLXFBConfig *)malloc(sizeof(*list));
  if (!list) { if (nelements) *nelements = 0; return 0; }
  list[0] = (GLXFBConfig)&eom_fbconfig;
  if (nelements) *nelements = 1;
  return list;
}
GLXFBConfig *glXGetFBConfigs(void *d, int screen, int *nelements) {
  return glXChooseFBConfig(d, screen, 0, nelements);
}
int glXGetFBConfigAttrib(void *d, GLXFBConfig c, int attrib, int *value) {
  (void)d; (void)c;
  if (!value) return 1;
  *value = glx_attrib(attrib);
  return 0;
}
int glXQueryContext(void *display, GLXContext context, int attribute, int *value) {
  (void)display;
  if (context != (GLXContext)1 && context != EOM_CORE_CONTEXT)
    return 5; /* GLX_BAD_CONTEXT */
  if (!value)
    return 2; /* GLX_BAD_ATTRIBUTE */
  switch (attribute) {
  case 0x8011: *value = 0x8014; return 0; /* GLX_RENDER_TYPE -> GLX_RGBA_TYPE */
  case 0x8013: *value = glx_attrib(0x8013); return 0; /* GLX_FBCONFIG_ID */
  case 0x800c: *value = glx_attrib(0x800c); return 0; /* GLX_SCREEN */
  default: return 2;
  }
}
XVisualInfo *glXGetVisualFromFBConfig(void *d, GLXFBConfig c) {
  glx_trace("glXGetVisualFromFBConfig", (long)c, 0);
  (void)c;
  return glXChooseVisual(d, 0, 0);
}
GLXContext glXCreateNewContext(void *d, GLXFBConfig c, int renderType, GLXContext share, int direct) {
  glx_trace("glXCreateNewContext", renderType, direct);
  (void)c; (void)renderType; (void)share; (void)direct;
  if (!d) return 0;
  /* Same policy as glXCreateContext: prefer the core context, which is the
   * only one that can expose GL >= 3.2 on macOS. */
  int ok = (int)gl_call(CREATE_CONTEXT,0,0,0,0,0,0);
  if (!ok)
    return (GLXContext)1;
  return EOM_CORE_CONTEXT;
}
int glXIsDirect(void *d, GLXContext c) { (void)d; (void)c; return 1; }

/* ---- EGL subset ------------------------------------------------------
 * The same source builds libEGL.so.1. mpv/libplacebo create their desktop
 * OpenGL context through EGL; the host side provides a core-profile CGL
 * context and the generic GL forwarding above. */
typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLContext;
typedef void *EGLSurface;
typedef int EGLint;
typedef unsigned int EGLBoolean;
typedef unsigned int EGLenum;

#define EGL_OPENGL_API 0x30a2u
static unsigned long g_egl_window;
static void *g_egl_xdisplay;
static EGLint g_egl_error = 0x3000; /* EGL_SUCCESS */

/* libEGL.so.1 is the complete EGL shim; the GLX-oriented fallback below is
 * only for apps that never load it (it has no window/display bookkeeping).
 * When both objects are in the process the app's EGL symbols may bind to
 * this file first (libGL usually loads before libEGL), so delegate every
 * overlapping entry point to libEGL: mixing the two left eglQuerySurface
 * without the display/window and broke es2tri's geometry assert. */
static int eom_wayland_session(void) {
  return getenv("WAYLAND_DISPLAY") != 0 && getenv("DISPLAY") == 0;
}
static void *egl_real_lib;
static void *egl_real(const char *name) {
  if (!egl_real_lib)
    egl_real_lib = dlopen("libEGL.so.1", 2);
  return egl_real_lib ? dlsym(egl_real_lib, name) : 0;
}
#define EOM_EGL_FORWARD(name, ...) \
  do { \
    void *fn_ = egl_real(#name); \
    if (fn_ && fn_ != (void *)&name) \
      return ((__typeof__(&name))fn_)(__VA_ARGS__); \
  } while (0)

EGLint eglGetError(void) {
  EGLint e = g_egl_error;
  g_egl_error = 0x3000;
  return e;
}
EGLDisplay eglGetDisplay(void *native) {
  EOM_EGL_FORWARD(eglGetDisplay, native);
  if (native) g_egl_xdisplay = native;
  return (EGLDisplay)1;
}
EGLDisplay eglGetPlatformDisplay(unsigned platform, void *native, const long long *attribs) {
  EOM_EGL_FORWARD(eglGetPlatformDisplay, platform, native, attribs);
  (void)platform; (void)attribs;
  if (native) g_egl_xdisplay = native;
  return (EGLDisplay)1;
}
EGLDisplay eglGetPlatformDisplayEXT(unsigned platform, void *native, const EGLint *attribs) {
  EOM_EGL_FORWARD(eglGetPlatformDisplayEXT, platform, native, attribs);
  (void)platform; (void)attribs;
  if (native) g_egl_xdisplay = native;
  return (EGLDisplay)1;
}
EGLBoolean eglInitialize(EGLDisplay d, EGLint *major, EGLint *minor) {
  EOM_EGL_FORWARD(eglInitialize, d, major, minor);
  (void)d;
  if (major) *major = 1;
  if (minor) *minor = 5;
  return 1;
}
EGLBoolean eglTerminate(EGLDisplay d) { (void)d; return 1; }
const char *eglQueryString(EGLDisplay d, EGLint name) {
  EOM_EGL_FORWARD(eglQueryString, d, name);
  (void)d;
  const char *r = "";
  switch (name) {
  case 0x3053: r = "ElfOnMac"; break;       /* EGL_VENDOR */
  case 0x3054: r = "1.5 ElfOnMac"; break;   /* EGL_VERSION */
  case 0x308d: r = "OpenGL"; break;         /* EGL_CLIENT_APIS */
  case 0x3055: r = "EGL_KHR_create_context EGL_KHR_surfaceless_context "
                   "EGL_EXT_platform_base EGL_EXT_platform_x11"; break;
  default: break;                          /* EGL_EXTENSIONS */
  }
  if (getenv("GLPROCDBG")) dprintf(2, "[EGL-QUERY] %#x -> %s\n", name, r);
  return r;
}
EGLBoolean eglBindAPI(EGLenum api) { (void)api; return 1; }
EGLenum eglQueryAPI(void) { return EGL_OPENGL_API; }
EGLBoolean eglChooseConfig(EGLDisplay d, const EGLint *attrs, EGLConfig *cfgs,
                           EGLint size, EGLint *num) {
  EOM_EGL_FORWARD(eglChooseConfig, d, attrs, cfgs, size, num);
  (void)d; (void)attrs;
  if (cfgs && size > 0) cfgs[0] = (EGLConfig)&g_egl_window;
  if (num) *num = 1;
  return 1;
}
EGLBoolean eglGetConfigs(EGLDisplay d, EGLConfig *cfgs, EGLint size, EGLint *num) {
  return eglChooseConfig(d, 0, cfgs, size, num);
}
EGLBoolean eglGetConfigAttrib(EGLDisplay d, EGLConfig c, EGLint attr, EGLint *v) {
  EOM_EGL_FORWARD(eglGetConfigAttrib, d, c, attr, v);
  (void)d; (void)c;
  if (!v) return 0;
  switch (attr) {
  case 0x3020: *v = 32; break;      /* EGL_BUFFER_SIZE */
  case 0x3021: *v = 8; break;       /* EGL_ALPHA_SIZE */
  case 0x3022: *v = 8; break;       /* EGL_BLUE_SIZE */
  case 0x3023: *v = 8; break;       /* EGL_GREEN_SIZE */
  case 0x3024: *v = 8; break;       /* EGL_RED_SIZE */
  case 0x3025: *v = 24; break;      /* EGL_DEPTH_SIZE */
  case 0x3026: *v = 8; break;       /* EGL_STENCIL_SIZE */
  case 0x3027: *v = 0x3038; break;  /* EGL_CONFIG_CAVEAT = EGL_NONE */
  case 0x3028: *v = 1; break;       /* EGL_CONFIG_ID */
  case 0x3032: *v = 1; break;       /* EGL_DOUBLEBUFFER */
  case 0x302b: *v = 1; break;       /* EGL_NATIVE_RENDERABLE */
  /* 0x302e is EGL_MAX_PBUFFER_PIXELS in the spec, but the guest mpv build
   * asks for its visual ID with that value; answer both the same way. */
  case 0x302e:
  case 0x302f: {                   /* EGL_NATIVE_VISUAL_ID */
    /* Resolved at runtime: libEGL may be loaded before libX11 (Qt does
     * this), so a hard relocation to XOpenDisplay would fail at load time. */
    static void *own_display;
    XVisualInfo vi;
    void *dpy = g_egl_xdisplay;
    if (!dpy) {
      x_open_display_t open_display = load_x_open_display();
      if (!own_display && open_display)
        own_display = open_display(0);
      dpy = own_display;
    }
    *v = 0x22;
    if (dpy && load_x_match_visual() && load_x_match_visual()(dpy, 0, 24, 4, &vi))
      *v = (EGLint)vi.visualid;
    break;
  }
  case 0x3030: *v = 0; break;       /* EGL_NATIVE_VISUAL_TYPE */
  case 0x3033: *v = 0x4; break;     /* EGL_SURFACE_TYPE = WINDOW_BIT */
  case 0x3040: *v = 0x8; break;     /* EGL_RENDERABLE_TYPE = OPENGL_BIT */
  default: *v = 0; break;
  }
  if (getenv("GLPROCDBG")) dprintf(2,"[EGL-ATTR] %#x = %d\n", attr, *v);
  return 1;
}
EGLSurface eglCreateWindowSurface(EGLDisplay d, EGLConfig c, unsigned long win,
                                  const EGLint *attrs) {
  EOM_EGL_FORWARD(eglCreateWindowSurface, d, c, win, attrs);
  (void)d; (void)c; (void)attrs;
  g_egl_window = win;
  return (EGLSurface)2;
}
EGLSurface eglCreatePbufferSurface(EGLDisplay d, EGLConfig c, const EGLint *attrs) {
  EOM_EGL_FORWARD(eglCreatePbufferSurface, d, c, attrs);
  (void)d; (void)c; (void)attrs;
  return (EGLSurface)2;
}
EGLContext eglCreateContext(EGLDisplay d, EGLConfig c, EGLContext share,
                            const EGLint *attrs) {
  EOM_EGL_FORWARD(eglCreateContext, d, c, share, attrs);
  (void)d; (void)c; (void)share; (void)attrs;
  if (!gl_call(CREATE_CONTEXT, 0, 0, 0, 0, 0, 0))
    return 0;
  return (EGLContext)3;
}
EGLBoolean eglMakeCurrent(EGLDisplay d, EGLSurface draw, EGLSurface read, EGLContext ctx) {
  EOM_EGL_FORWARD(eglMakeCurrent, d, draw, read, ctx);
  (void)d; (void)read; (void)draw;
  if (!ctx)
    return 1;
  if (g_egl_xdisplay && (x_sync_fn || load_x_sync()))
    x_sync_fn(g_egl_xdisplay, 0);
  return (EGLBoolean)gl_call(EGL_MAKECURRENT, (u64)g_egl_window, 0, 0, 0, 0, 0);
}
EGLBoolean eglSwapBuffers(EGLDisplay d, EGLSurface s) {
  EOM_EGL_FORWARD(eglSwapBuffers, d, s);
  (void)d; (void)s;
  if (getenv("GLPROCDBG")) dprintf(2, "[EGL-SWAP] gl_shim fallback\n");
  return (EGLBoolean)gl_call(EGL_SWAP, 0, 0, 0, 0, 0, 0);
}
EGLBoolean eglQueryContext(EGLDisplay d, EGLContext c, EGLint attr, EGLint *value) {
  EOM_EGL_FORWARD(eglQueryContext, d, c, attr, value);
  (void)d; (void)c;
  if (!value) return 0;
  /* Qt checks EGL_CONTEXT_CLIENT_VERSION; report the desktop GL context. */
  *value = attr == 0x3098 ? 2 : 0;
  return 1;
}
EGLBoolean eglSwapInterval(EGLDisplay d, EGLint interval) { (void)d; (void)interval; return 1; }
EGLBoolean eglDestroySurface(EGLDisplay d, EGLSurface s) { (void)d; (void)s; return 1; }
EGLBoolean eglDestroyContext(EGLDisplay d, EGLContext c) { (void)d; (void)c; return 1; }
EGLBoolean eglReleaseThread(void) { return 1; }
EGLBoolean eglWaitGL(void) { return 1; }
EGLBoolean eglWaitClient(void) { return 1; }
EGLContext eglGetCurrentContext(void) {
  EOM_EGL_FORWARD(eglGetCurrentContext);
  return (EGLContext)3;
}
EGLDisplay eglGetCurrentDisplay(void) {
  EOM_EGL_FORWARD(eglGetCurrentDisplay);
  return (EGLDisplay)1;
}
EGLSurface eglGetCurrentSurface(EGLint which) {
  EOM_EGL_FORWARD(eglGetCurrentSurface, which);
  (void)which;
  return (EGLSurface)2;
}
static int eom_name_starts(const char *s, const char *p) {
  while (*p)
    if (*s++ != *p++)
      return 0;
  return 1;
}
static int eom_name_eq(const char *a, const char *b) {
  while (*a && *a == *b) { a++; b++; }
  return *a == *b;
}
void *eglGetProcAddress(const char *name) {
  void *r = 0;
  if (!name) return 0;
  if (eom_wayland_session()) {
    void *fn = egl_real("eglGetProcAddress");
    if (fn)
      return ((void *(*)(const char *))fn)(name);
  }
  if (name[0] == 'g' && name[1] == 'l')
    r = glXGetProcAddressARB(name);
  else if (eom_name_starts(name, "egl")) {
    static const struct { const char *name; void *fn; } table[] = {
      {"eglGetError", (void *)eglGetError},
      {"eglGetDisplay", (void *)eglGetDisplay},
      {"eglGetPlatformDisplay", (void *)eglGetPlatformDisplay},
      {"eglGetPlatformDisplayEXT", (void *)eglGetPlatformDisplayEXT},
      {"eglInitialize", (void *)eglInitialize},
      {"eglTerminate", (void *)eglTerminate},
      {"eglQueryString", (void *)eglQueryString},
      {"eglBindAPI", (void *)eglBindAPI},
      {"eglQueryAPI", (void *)eglQueryAPI},
      {"eglChooseConfig", (void *)eglChooseConfig},
      {"eglGetConfigs", (void *)eglGetConfigs},
      {"eglGetConfigAttrib", (void *)eglGetConfigAttrib},
      {"eglCreateWindowSurface", (void *)eglCreateWindowSurface},
      {"eglCreatePbufferSurface", (void *)eglCreatePbufferSurface},
      {"eglCreateContext", (void *)eglCreateContext},
      {"eglMakeCurrent", (void *)eglMakeCurrent},
      {"eglQueryContext", (void *)eglQueryContext},
      {"eglSwapBuffers", (void *)eglSwapBuffers},
      {"eglSwapInterval", (void *)eglSwapInterval},
      {"eglDestroySurface", (void *)eglDestroySurface},
      {"eglDestroyContext", (void *)eglDestroyContext},
      {"eglReleaseThread", (void *)eglReleaseThread},
      {"eglWaitGL", (void *)eglWaitGL},
      {"eglWaitClient", (void *)eglWaitClient},
      {"eglGetCurrentContext", (void *)eglGetCurrentContext},
      {"eglGetCurrentDisplay", (void *)eglGetCurrentDisplay},
      {"eglGetCurrentSurface", (void *)eglGetCurrentSurface},
      {"eglGetProcAddress", (void *)eglGetProcAddress},
    };
    for (unsigned i = 0; i < sizeof(table) / sizeof(table[0]); i++)
      if (eom_name_eq(name, table[i].name)) { r = table[i].fn; break; }
    if (!r) {
      /* Some EGL entry points (eglCreateImageKHR, ...) are implemented by
       * libEGL, which is a separate guest object; look them up at runtime
       * instead of failing the query. */
      extern void *dlsym(void *, const char *);
      r = dlsym((void *)0, name);
    }
  }
  if (getenv("GLPROCDBG")) dprintf(2, "[EGL-PROC] %s -> %p\n", name, r);
  return r;
}


/* GLES2/3 core entry points that are not part of the fixed-function surface:
 * each one forwards by name through the universal host bridge (the same JIT
 * stub mechanism used by glXGetProcAddress), so the guest can link against
 * libGLESv2.so.2 and reach the real macOS OpenGL implementation. */
#define GLES_RET(ret, name, params, types, args)                                              \
  ret name params {                                                                          \
    void *fn = generic_stub(#name);                                                           \
    return fn ? ((ret (*) types)fn) args : (ret)0;                                              \
  }
#define GLES_VOID(name, params, types, args)                                                  \
  void name params {                                                                         \
    void *fn = generic_stub(#name);                                                           \
    if (fn)                                                                                  \
      ((void (*) types)fn) args;                                                              \
  }

GLES_RET(GLuint, glCreateShader, (GLenum type), (GLenum), (type))
GLES_VOID(glShaderSource,
          (GLuint shader, GLsizei count, const char *const *strings, const GLint *lengths),
          (GLuint, GLsizei, const char *const *, const GLint *),
          (shader, count, strings, lengths))
GLES_VOID(glCompileShader, (GLuint shader), (GLuint), (shader))
GLES_RET(GLuint, glCreateProgram, (void), (void), ())
GLES_VOID(glAttachShader, (GLuint program, GLuint shader), (GLuint, GLuint), (program, shader))
GLES_VOID(glLinkProgram, (GLuint program), (GLuint), (program))
GLES_VOID(glUseProgram, (GLuint program), (GLuint), (program))
GLES_RET(GLint, glGetUniformLocation, (GLuint program, const char *name), (GLuint, const char *),
         (program, name))
GLES_VOID(glUniform1i, (GLint location, GLint value), (GLint, GLint), (location, value))
GLES_VOID(glGenBuffers, (GLsizei n, GLuint *buffers), (GLsizei, GLuint *), (n, buffers))
GLES_VOID(glBindBuffer, (GLenum target, GLuint buffer), (GLenum, GLuint), (target, buffer))
GLES_VOID(glBufferData, (GLenum target, long size, const void *data, GLenum usage),
          (GLenum, long, const void *, GLenum), (target, size, data, usage))
GLES_VOID(glVertexAttribPointer,
          (GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride,
           const void *pointer),
          (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *),
          (index, size, type, normalized, stride, pointer))
GLES_VOID(glEnableVertexAttribArray, (GLuint index), (GLuint), (index))
GLES_VOID(glGetShaderiv, (GLuint shader, GLenum pname, GLint *params),
          (GLuint, GLenum, GLint *), (shader, pname, params))
GLES_VOID(glGetProgramiv, (GLuint program, GLenum pname, GLint *params),
          (GLuint, GLenum, GLint *), (program, pname, params))
GLES_VOID(glGetShaderInfoLog,
          (GLuint shader, GLsizei buf_size, GLsizei *length, char *info_log),
          (GLuint, GLsizei, GLsizei *, char *), (shader, buf_size, length, info_log))
GLES_VOID(glGetProgramInfoLog,
          (GLuint program, GLsizei buf_size, GLsizei *length, char *info_log),
          (GLuint, GLsizei, GLsizei *, char *), (program, buf_size, length, info_log))
GLES_VOID(glBindAttribLocation, (GLuint program, GLuint index, const char *name),
          (GLuint, GLuint, const char *), (program, index, name))
GLES_RET(GLint, glGetAttribLocation, (GLuint program, const char *name), (GLuint, const char *),
         (program, name))
GLES_VOID(glUniformMatrix4fv,
          (GLint location, GLsizei count, GLboolean transpose, const GLfloat *value),
          (GLint, GLsizei, GLboolean, const GLfloat *), (location, count, transpose, value))
GLES_VOID(glUniform4fv, (GLint location, GLsizei count, const GLfloat *value),
          (GLint, GLsizei, const GLfloat *), (location, count, value))
GLES_VOID(glGenVertexArrays, (GLsizei n, GLuint *arrays), (GLsizei, GLuint *), (n, arrays))
GLES_VOID(glBindVertexArray, (GLuint array), (GLuint), (array))
GLES_VOID(glDeleteShader, (GLuint shader), (GLuint), (shader))
GLES_VOID(glDeleteProgram, (GLuint program), (GLuint), (program))
GLES_VOID(glDeleteBuffers, (GLsizei n, const GLuint *buffers), (GLsizei, const GLuint *),
          (n, buffers))
GLES_VOID(glDisableVertexAttribArray, (GLuint index), (GLuint), (index))
GLES_VOID(glActiveTexture, (GLenum texture), (GLenum), (texture))
GLES_VOID(glUniform1fv, (GLint location, GLsizei count, const GLfloat *value),
          (GLint, GLsizei, const GLfloat *), (location, count, value))
GLES_VOID(glUniform2fv, (GLint location, GLsizei count, const GLfloat *value),
          (GLint, GLsizei, const GLfloat *), (location, count, value))
GLES_VOID(glUniform3fv, (GLint location, GLsizei count, const GLfloat *value),
          (GLint, GLsizei, const GLfloat *), (location, count, value))
GLES_VOID(glUniformMatrix3fv,
          (GLint location, GLsizei count, GLboolean transpose, const GLfloat *value),
          (GLint, GLsizei, GLboolean, const GLfloat *), (location, count, transpose, value))

/* ES3 entry points not covered above. Integer and pointer arguments are
 * forwarded verbatim; the 9/10/11 argument forms exist because arguments
 * past the eighth travel on the stack and must keep the caller's layout. */
#define GLES_FWD8(name)                                                                     \
  u64 name(u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 a6, u64 a7) {                \
    void *fn = generic_stub(#name);                                                          \
    return fn ? ((u64(*)(u64, u64, u64, u64, u64, u64, u64, u64))fn)(a0, a1, a2, a3, a4, a5, \
                                                                    a6, a7)                 \
              : 0;                                                                          \
  }
#define GLES_FWD(name) GLES_FWD8(name)
#define GLES_FWD9(name)                                                                     \
  u64 name(u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 a6, u64 a7, u64 a8) {         \
    void *fn = generic_stub(#name);                                                          \
    return fn ? ((u64(*)(u64, u64, u64, u64, u64, u64, u64, u64, u64))fn)(                    \
                    a0, a1, a2, a3, a4, a5, a6, a7, a8)                                     \
              : 0;                                                                          \
  }
#define GLES_FWD10(name)                                                                    \
  u64 name(u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 a6, u64 a7, u64 a8,          \
           u64 a9) {                                                                        \
    void *fn = generic_stub(#name);                                                          \
    return fn ? ((u64(*)(u64, u64, u64, u64, u64, u64, u64, u64, u64, u64))fn)(              \
                    a0, a1, a2, a3, a4, a5, a6, a7, a8, a9)                                 \
              : 0;                                                                          \
  }
#define GLES_FWD11(name)                                                                    \
  u64 name(u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 a6, u64 a7, u64 a8,          \
           u64 a9, u64 a10) {                                                               \
    void *fn = generic_stub(#name);                                                          \
    return fn ? ((u64(*)(u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64))fn)(         \
                    a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10)                            \
              : 0;                                                                          \
  }

/* Legacy fixed-function entry points that the guest linkers still expect
 * from libGL.so.1 (xfont and old toolkits).  Forwarded like GLES_FWD. */
void glRasterPos2f(GLfloat x, GLfloat y) {
  void *fn = generic_stub("glRasterPos2f");
  if (fn) ((void (*)(GLfloat, GLfloat))fn)(x, y);
}
void glListBase(GLuint base) {
  void *fn = generic_stub("glListBase");
  if (fn) ((void (*)(GLuint))fn)(base);
}
void glCallLists(GLsizei n, GLenum type, const void *lists) {
  void *fn = generic_stub("glCallLists");
  if (fn) ((void (*)(GLsizei, GLenum, const void *))fn)(n, type, lists);
}
void glXUseXFont(u64 font, int first, int count, int listBase) {
  void *fn = generic_stub("glXUseXFont");
  if (fn) ((void (*)(u64, int, int, int))fn)(font, first, count, listBase);
}

GLES_FWD(glBeginQuery) GLES_FWD(glBeginTransformFeedback) GLES_FWD(glBindBufferBase)
GLES_FWD(glBindBufferRange) GLES_FWD(glBindFramebuffer) GLES_FWD(glBindRenderbuffer)
GLES_FWD(glBindSampler) GLES_FWD(glBindTransformFeedback) GLES_FWD(glBlendEquation)
GLES_FWD(glBlendEquationSeparate) GLES_FWD(glBlendFuncSeparate)
GLES_FWD(glBufferSubData) GLES_FWD(glCheckFramebufferStatus) GLES_FWD(glClearBufferfv)
GLES_FWD(glClearBufferiv) GLES_FWD(glClearBufferuiv) GLES_FWD(glClientWaitSync)
GLES_FWD9(glCompressedTexImage3D) GLES_FWD(glCopyBufferSubData)
GLES_FWD(glCopyTexImage2D) GLES_FWD9(glCopyTexSubImage3D) GLES_FWD(glDeleteFramebuffers)
GLES_FWD(glDeleteQueries) GLES_FWD(glDeleteRenderbuffers) GLES_FWD(glDeleteSamplers)
GLES_FWD(glDeleteSync) GLES_FWD(glDeleteTransformFeedbacks) GLES_FWD(glDeleteVertexArrays)
GLES_FWD(glDetachShader) GLES_FWD(glDrawArraysInstanced) GLES_FWD(glDrawBuffers)
GLES_FWD(glDrawElementsInstanced) GLES_FWD(glDrawRangeElements) GLES_FWD(glEndQuery)
GLES_FWD(glEndTransformFeedback) GLES_FWD(glFenceSync) GLES_FWD(glFlushMappedBufferRange)
GLES_FWD(glFramebufferRenderbuffer) GLES_FWD(glFramebufferTexture2D) GLES_FWD(glFramebufferTextureLayer)
GLES_FWD(glGenFramebuffers) GLES_FWD(glGenQueries) GLES_FWD(glGenRenderbuffers)
GLES_FWD(glGenSamplers) GLES_FWD(glGenTransformFeedbacks) GLES_FWD(glGetActiveAttrib)
GLES_FWD(glGetActiveUniform) GLES_FWD(glGetActiveUniformBlockiv) GLES_FWD(glGetActiveUniformBlockName)
GLES_FWD(glGetActiveUniformsiv) GLES_FWD(glGetAttachedShaders) GLES_FWD(glGetBooleanv)
GLES_FWD(glGetBufferParameteri64v) GLES_FWD(glGetBufferParameteriv) GLES_FWD(glGetBufferPointerv)
GLES_FWD(glGetFragDataLocation) GLES_FWD(glGetFramebufferAttachmentParameteriv) GLES_FWD(glGetInteger64i_v)
GLES_FWD(glGetInteger64v) GLES_FWD(glGetIntegeri_v) GLES_FWD(glGetInternalformativ)
GLES_FWD(glGetProgramBinary) GLES_FWD(glGetQueryiv) GLES_FWD(glGetQueryObjectuiv)
GLES_FWD(glGetRenderbufferParameteriv) GLES_FWD(glGetSamplerParameterfv) GLES_FWD(glGetSamplerParameteriv)
GLES_FWD(glGetShaderPrecisionFormat) GLES_FWD(glGetShaderSource) GLES_FWD(glGetStringi)
GLES_FWD(glGetSynciv) GLES_FWD(glGetTexParameterfv) GLES_FWD(glGetTexParameteriv) GLES_FWD(glTexBuffer)
GLES_FWD(glProgramEnvParameter4dARB) GLES_FWD(glProgramEnvParameter4dvARB)
GLES_FWD(glProgramEnvParameter4fARB) GLES_FWD(glProgramEnvParameter4fvARB)
GLES_FWD(glProgramLocalParameter4dARB) GLES_FWD(glProgramLocalParameter4dvARB)
GLES_FWD(glProgramLocalParameter4fARB) GLES_FWD(glProgramLocalParameter4fvARB)
GLES_FWD(glGetProgramEnvParameterdvARB) GLES_FWD(glGetProgramEnvParameterfvARB)
GLES_FWD(glGetProgramLocalParameterdvARB) GLES_FWD(glGetProgramLocalParameterfvARB)
GLES_FWD(glProgramStringARB) GLES_FWD(glBindProgramARB) GLES_FWD(glGenProgramsARB)
GLES_FWD(glDeleteProgramsARB) GLES_FWD(glGetProgramivARB) GLES_FWD(glGetProgramStringARB)
GLES_FWD(glIsProgramARB)
GLES_FWD(glGetTransformFeedbackVarying) GLES_FWD(glGetUniformBlockIndex) GLES_FWD(glGetUniformfv)
GLES_FWD(glGetUniformIndices) GLES_FWD(glGetUniformiv) GLES_FWD(glGetUniformuiv)
GLES_FWD(glGetVertexAttribfv) GLES_FWD(glGetVertexAttribIiv) GLES_FWD(glGetVertexAttribIuiv)
GLES_FWD(glGetVertexAttribiv) GLES_FWD(glGetVertexAttribPointerv) GLES_FWD(glInvalidateFramebuffer)
GLES_FWD(glInvalidateSubFramebuffer) GLES_FWD(glIsBuffer) GLES_FWD(glIsEnabled)
GLES_FWD(glIsFramebuffer) GLES_FWD(glIsProgram) GLES_FWD(glIsQuery)
GLES_FWD(glIsRenderbuffer) GLES_FWD(glIsSampler) GLES_FWD(glIsShader)
GLES_FWD(glIsSync) GLES_FWD(glIsTexture) GLES_FWD(glIsTransformFeedback)
GLES_FWD(glIsVertexArray) GLES_FWD(glMapBufferRange) GLES_FWD(glPauseTransformFeedback)
GLES_FWD(glProgramBinary) GLES_FWD(glProgramParameteri) GLES_FWD(glReleaseShaderCompiler)
GLES_FWD(glRenderbufferStorage) GLES_FWD(glRenderbufferStorageMultisample) GLES_FWD(glResumeTransformFeedback)
GLES_FWD(glSamplerParameterfv) GLES_FWD(glSamplerParameteri) GLES_FWD(glSamplerParameteriv)
GLES_FWD(glShaderBinary) GLES_FWD(glStencilFuncSeparate) GLES_FWD(glStencilMaskSeparate)
GLES_FWD(glStencilOpSeparate) GLES_FWD10(glTexImage3D) GLES_FWD(glTexStorage2D)
GLES_FWD(glTexStorage3D) GLES_FWD(glTransformFeedbackVaryings)
GLES_FWD(glUniform1iv) GLES_FWD(glUniform1ui) GLES_FWD(glUniform1uiv)
GLES_FWD(glUniform2i) GLES_FWD(glUniform2iv) GLES_FWD(glUniform2ui)
GLES_FWD(glUniform2uiv) GLES_FWD(glUniform3i) GLES_FWD(glUniform3iv)
GLES_FWD(glUniform3ui) GLES_FWD(glUniform3uiv) GLES_FWD(glUniform4i)
GLES_FWD(glUniform4iv) GLES_FWD(glUniform4ui) GLES_FWD(glUniform4uiv)
GLES_FWD(glUniformBlockBinding) GLES_FWD(glUniformMatrix2fv) GLES_FWD(glUniformMatrix2x3fv)
GLES_FWD(glUniformMatrix2x4fv) GLES_FWD(glUniformMatrix3x2fv) GLES_FWD(glUniformMatrix3x4fv)
GLES_FWD(glUniformMatrix4x2fv) GLES_FWD(glUniformMatrix4x3fv) GLES_FWD(glUnmapBuffer)
GLES_FWD(glValidateProgram) GLES_FWD(glVertexAttrib1fv) GLES_FWD(glVertexAttrib2fv)
GLES_FWD(glVertexAttrib3fv) GLES_FWD(glVertexAttrib4fv) GLES_FWD(glVertexAttribDivisor)
GLES_FWD(glVertexAttribI4i) GLES_FWD(glVertexAttribI4iv) GLES_FWD(glVertexAttribI4ui)
GLES_FWD(glVertexAttribI4uiv) GLES_FWD(glVertexAttribIPointer) GLES_FWD(glWaitSync)

/* Legacy fixed-function entry points that old GLUT/Mesa demos and toolkits
 * still resolve directly from libGL.so.1.  They are forwarded by name; the
 * host decides whether the call is supported in the current context. */
GLES_FWD(glAccum) GLES_FWD(glActiveTextureARB) GLES_FWD(glAreTexturesResident) GLES_FWD(glBitmap)
GLES_FWD(glCheckFramebufferStatusEXT) GLES_FWD(glClearAccum) GLES_FWD(glClearIndex) GLES_FWD(glColor3bv)
GLES_FWD(glColor3dv) GLES_FWD(glColor3iv) GLES_FWD(glColor3sv) GLES_FWD(glColor3ubv)
GLES_FWD(glColor3uiv) GLES_FWD(glColor3usv) GLES_FWD(glColor4bv) GLES_FWD(glColor4dv)
GLES_FWD(glColor4iv) GLES_FWD(glColor4sv) GLES_FWD(glColor4uiv) GLES_FWD(glColor4usv)
GLES_FWD(glColorSubTable) GLES_FWD(glColorTable) GLES_FWD(glColorTableParameterfv) GLES_FWD(glColorTableParameteriv)
GLES_FWD(glConvolutionFilter1D) GLES_FWD(glConvolutionFilter2D) GLES_FWD(glConvolutionParameterf) GLES_FWD(glConvolutionParameterfv)
GLES_FWD(glConvolutionParameteri) GLES_FWD(glConvolutionParameteriv) GLES_FWD(glCopyColorSubTable) GLES_FWD(glCopyColorTable)
GLES_FWD(glCopyConvolutionFilter1D) GLES_FWD(glCopyConvolutionFilter2D) GLES_FWD(glCopyPixels) GLES_FWD(glCopyTexImage1D)
GLES_FWD(glCopyTexSubImage1D) GLES_FWD(glDepthRange) GLES_FWD(glDrawPixels) GLES_FWD(glEdgeFlag)
GLES_FWD(glEdgeFlagPointer) GLES_FWD(glEdgeFlagv) GLES_FWD(glEvalCoord1dv) GLES_FWD(glEvalCoord1f)
GLES_FWD(glEvalCoord1fv) GLES_FWD(glEvalCoord2dv) GLES_FWD(glEvalCoord2f) GLES_FWD(glEvalCoord2fv)
GLES_FWD(glEvalMesh1) GLES_FWD(glEvalMesh2) GLES_FWD(glEvalPoint1) GLES_FWD(glEvalPoint2)
GLES_FWD(glFeedbackBuffer) GLES_FWD(glFogiv) GLES_FWD(glFramebufferRenderbufferEXT) GLES_FWD(glGetClipPlane)
GLES_FWD(glGetColorTable) GLES_FWD(glGetColorTableParameterfv) GLES_FWD(glGetColorTableParameteriv) GLES_FWD(glGetConvolutionFilter)
GLES_FWD(glGetConvolutionParameterfv) GLES_FWD(glGetConvolutionParameteriv) GLES_FWD(glGetDoublev) GLES_FWD(glGetHistogram)
GLES_FWD(glGetHistogramParameterfv) GLES_FWD(glGetHistogramParameteriv) GLES_FWD(glGetLightfv) GLES_FWD(glGetLightiv)
GLES_FWD(glGetMapdv) GLES_FWD(glGetMapfv) GLES_FWD(glGetMapiv) GLES_FWD(glGetMaterialfv)
GLES_FWD(glGetMaterialiv) GLES_FWD(glGetMinmax) GLES_FWD(glGetMinmaxParameterfv) GLES_FWD(glGetMinmaxParameteriv)
GLES_FWD(glGetPixelMapfv) GLES_FWD(glGetPixelMapuiv) GLES_FWD(glGetPixelMapusv) GLES_FWD(glGetPolygonStipple)
GLES_FWD(glGetSeparableFilter) GLES_FWD(glGetTexEnvfv) GLES_FWD(glGetTexEnviv) GLES_FWD(glGetTexGendv)
GLES_FWD(glGetTexGenfv) GLES_FWD(glGetTexGeniv) GLES_FWD(glGetTexLevelParameterfv) GLES_FWD(glGetTexLevelParameteriv)
GLES_FWD(glHistogram) GLES_FWD(glIndexMask) GLES_FWD(glIndexPointer) GLES_FWD(glIndexdv)
GLES_FWD(glIndexfv) GLES_FWD(glIndexi) GLES_FWD(glIndexiv) GLES_FWD(glIndexsv)
GLES_FWD(glIndexubv) GLES_FWD(glInitNames) GLES_FWD(glIsList) GLES_FWD(glLightModelf)
GLES_FWD(glLightModeliv) GLES_FWD(glLighti) GLES_FWD(glLightiv) GLES_FWD(glLineStipple)
GLES_FWD(glLoadName) GLES_FWD(glLogicOp) GLES_FWD(glMap1d) GLES_FWD(glMap1f)
GLES_FWD(glMap2d) GLES_FWD(glMap2f) GLES_FWD(glMapGrid1d) GLES_FWD(glMapGrid1f)
GLES_FWD(glMapGrid2d) GLES_FWD(glMapGrid2f) GLES_FWD(glMateriali) GLES_FWD(glMaterialiv)
GLES_FWD(glMinmax) GLES_FWD(glMultiTexCoord1dvARB) GLES_FWD(glMultiTexCoord1fvARB) GLES_FWD(glMultiTexCoord1ivARB)
GLES_FWD(glMultiTexCoord1svARB) GLES_FWD(glMultiTexCoord2dvARB) GLES_FWD(glMultiTexCoord2fvARB) GLES_FWD(glMultiTexCoord2ivARB)
GLES_FWD(glMultiTexCoord2svARB) GLES_FWD(glMultiTexCoord3dvARB) GLES_FWD(glMultiTexCoord3fvARB) GLES_FWD(glMultiTexCoord3ivARB)
GLES_FWD(glMultiTexCoord3svARB) GLES_FWD(glMultiTexCoord4dvARB) GLES_FWD(glMultiTexCoord4fvARB) GLES_FWD(glMultiTexCoord4ivARB)
GLES_FWD(glMultiTexCoord4svARB) GLES_FWD(glNormal3bv) GLES_FWD(glNormal3dv) GLES_FWD(glNormal3iv)
GLES_FWD(glNormal3sv) GLES_FWD(glPassThrough) GLES_FWD(glPixelMapfv) GLES_FWD(glPixelMapuiv)
GLES_FWD(glPixelMapusv) GLES_FWD(glPixelStoref) GLES_FWD(glPixelTransferf) GLES_FWD(glPixelTransferi)
GLES_FWD(glPixelZoom) GLES_FWD(glPolygonStipple) GLES_FWD(glPopClientAttrib) GLES_FWD(glPopName)
GLES_FWD(glPrioritizeTextures) GLES_FWD(glPushClientAttrib) GLES_FWD(glPushName) GLES_FWD(glRasterPos2dv)
GLES_FWD(glRasterPos2fv) GLES_FWD(glRasterPos2i) GLES_FWD(glRasterPos2iv) GLES_FWD(glRasterPos2sv)
GLES_FWD(glRasterPos3dv) GLES_FWD(glRasterPos3f) GLES_FWD(glRasterPos3fv) GLES_FWD(glRasterPos3iv)
GLES_FWD(glRasterPos3sv) GLES_FWD(glRasterPos4dv) GLES_FWD(glRasterPos4fv) GLES_FWD(glRasterPos4iv)
GLES_FWD(glRasterPos4sv) GLES_FWD(glRectdv) GLES_FWD(glRectfv) GLES_FWD(glRecti)
GLES_FWD(glRectiv) GLES_FWD(glRectsv) GLES_FWD(glRenderMode) GLES_FWD(glResetHistogram)
GLES_FWD(glResetMinmax) GLES_FWD(glRotated) GLES_FWD(glScaled) GLES_FWD(glSelectBuffer)
GLES_FWD(glSeparableFilter2D) GLES_FWD(glTexCoord1dv) GLES_FWD(glTexCoord1fv) GLES_FWD(glTexCoord1iv)
GLES_FWD(glTexCoord1sv) GLES_FWD(glTexCoord2d) GLES_FWD(glTexCoord2dv) GLES_FWD(glTexCoord2iv)
GLES_FWD(glTexCoord2sv) GLES_FWD(glTexCoord3dv) GLES_FWD(glTexCoord3fv) GLES_FWD(glTexCoord3iv)
GLES_FWD(glTexCoord3sv) GLES_FWD(glTexCoord4dv) GLES_FWD(glTexCoord4fv) GLES_FWD(glTexCoord4iv)
GLES_FWD(glTexCoord4sv) GLES_FWD(glTexEnviv) GLES_FWD(glTexGend) GLES_FWD(glTexGendv)
GLES_FWD(glTexGenf) GLES_FWD(glTexGenfv) GLES_FWD(glTexGeniv) GLES_FWD(glTexImage1D)
GLES_FWD(glTexSubImage1D) GLES_FWD(glVertex2dv) GLES_FWD(glVertex2fv) GLES_FWD(glVertex2i)
GLES_FWD(glVertex2iv) GLES_FWD(glVertex2sv) GLES_FWD(glVertex3dv) GLES_FWD(glVertex3i)
GLES_FWD(glVertex3iv) GLES_FWD(glVertex3sv) GLES_FWD(glVertex4dv) GLES_FWD(glVertex4fv)
GLES_FWD(glVertex4iv) GLES_FWD(glVertex4sv) GLES_FWD(glWindowPos2iARB)

/* Scalar float arguments cannot share the integer forwarding macros. */
GLES_VOID(glBlendColor, (GLfloat r, GLfloat g, GLfloat b, GLfloat a),
          (GLfloat, GLfloat, GLfloat, GLfloat), (r, g, b, a))
GLES_VOID(glClearBufferfi, (GLenum buffer, GLint drawbuffer, GLfloat depth, GLint stencil),
          (GLenum, GLint, GLfloat, GLint), (buffer, drawbuffer, depth, stencil))
void glClearDepthf(GLfloat d) { glClearDepth((GLdouble)d); }
void glDepthRangef(GLfloat n, GLfloat f) {
  void *fn = generic_stub("glDepthRange");
  if (fn)
    ((void (*)(GLdouble, GLdouble))fn)((GLdouble)n, (GLdouble)f);
}
GLES_VOID(glSampleCoverage, (GLfloat value, GLboolean invert),
          (GLfloat, GLboolean), (value, invert))
GLES_VOID(glSamplerParameterf, (GLuint sampler, GLenum pname, GLfloat param),
          (GLuint, GLenum, GLfloat), (sampler, pname, param))
GLES_VOID(glUniform1f, (GLint location, GLfloat v0), (GLint, GLfloat), (location, v0))
GLES_VOID(glUniform2f, (GLint location, GLfloat v0, GLfloat v1),
          (GLint, GLfloat, GLfloat), (location, v0, v1))
GLES_VOID(glUniform3f, (GLint location, GLfloat v0, GLfloat v1, GLfloat v2),
          (GLint, GLfloat, GLfloat, GLfloat), (location, v0, v1, v2))
GLES_VOID(glUniform4f, (GLint location, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3),
          (GLint, GLfloat, GLfloat, GLfloat, GLfloat), (location, v0, v1, v2, v3))
GLES_VOID(glVertexAttrib1f, (GLuint index, GLfloat x), (GLuint, GLfloat), (index, x))
GLES_VOID(glVertexAttrib2f, (GLuint index, GLfloat x, GLfloat y),
          (GLuint, GLfloat, GLfloat), (index, x, y))
GLES_VOID(glVertexAttrib3f, (GLuint index, GLfloat x, GLfloat y, GLfloat z),
          (GLuint, GLfloat, GLfloat, GLfloat), (index, x, y, z))
GLES_VOID(glVertexAttrib4f, (GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w),
          (GLuint, GLfloat, GLfloat, GLfloat, GLfloat), (index, x, y, z, w))

/* Stack arguments of 32-bit parameters. On Darwin arm64 the host packs two
 * 32-bit stack arguments into one 8-byte slot, while the AArch64 guest gives
 * each its own slot, so the pair is pre-packed. Darwin x86-64 (Rosetta build)
 * gives each 32-bit argument its own slot, exactly like the x86-64 guest, so
 * the arguments are forwarded separately there. */
#if defined(__aarch64__) || defined(__arm64__)
#define EOM_PACK_STACK2(a, b) ((u64)(a) | ((u64)(b) << 32))
#else
#define EOM_PACK_STACK2(a, b) (u64)(a), (u64)(b)
#endif
void glBlitFramebuffer(GLint src_x0, GLint src_y0, GLint src_x1, GLint src_y1,
                      GLint dst_x0, GLint dst_y0, GLint dst_x1, GLint dst_y1,
                      GLbitfield mask, GLenum filter) {
  void *fn = generic_stub("glBlitFramebuffer");
  if (!fn)
    return;
#if defined(__aarch64__) || defined(__arm64__)
  ((u64(*)(u64, u64, u64, u64, u64, u64, u64, u64, u64))fn)(
      (u64)src_x0, (u64)src_y0, (u64)src_x1, (u64)src_y1, (u64)dst_x0, (u64)dst_y0,
      (u64)dst_x1, (u64)dst_y1, EOM_PACK_STACK2(mask, filter));
#else
  ((u64(*)(u64, u64, u64, u64, u64, u64, u64, u64, u64, u64))fn)(
      (u64)src_x0, (u64)src_y0, (u64)src_x1, (u64)src_y1, (u64)dst_x0, (u64)dst_y0,
      (u64)dst_x1, (u64)dst_y1, (u64)mask, (u64)filter);
#endif
}
void glTexSubImage3D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset,
                     GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type,
                     const void *pixels) {
  void *fn = generic_stub("glTexSubImage3D");
  if (!fn)
    return;
#if defined(__aarch64__) || defined(__arm64__)
  ((u64(*)(u64, u64, u64, u64, u64, u64, u64, u64, u64, u64))fn)(
      (u64)target, (u64)level, (u64)xoffset, (u64)yoffset, (u64)zoffset, (u64)width,
      (u64)height, (u64)depth, EOM_PACK_STACK2(format, type), (u64)(unsigned long)pixels);
#else
  ((u64(*)(u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64))fn)(
      (u64)target, (u64)level, (u64)xoffset, (u64)yoffset, (u64)zoffset, (u64)width,
      (u64)height, (u64)depth, (u64)format, (u64)type, (u64)(unsigned long)pixels);
#endif
}
void glCompressedTexSubImage3D(GLenum target, GLint level, GLint xoffset, GLint yoffset,
                              GLint zoffset, GLsizei width, GLsizei height, GLsizei depth,
                              GLenum format, GLsizei image_size, const void *data) {
  void *fn = generic_stub("glCompressedTexSubImage3D");
  if (!fn)
    return;
#if defined(__aarch64__) || defined(__arm64__)
  ((u64(*)(u64, u64, u64, u64, u64, u64, u64, u64, u64, u64))fn)(
      (u64)target, (u64)level, (u64)xoffset, (u64)yoffset, (u64)zoffset, (u64)width,
      (u64)height, (u64)depth, EOM_PACK_STACK2(format, image_size), (u64)(unsigned long)data);
#else
  ((u64(*)(u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64))fn)(
      (u64)target, (u64)level, (u64)xoffset, (u64)yoffset, (u64)zoffset, (u64)width,
      (u64)height, (u64)depth, (u64)format, (u64)image_size, (u64)(unsigned long)data);
#endif
}

/* Legacy fixed-function entry points linked directly by Irrlicht/minetest. */
void glTexGeni(GLenum coord, GLenum pname, GLint param) {
  gl_call(TEXGENI, (u64)coord, (u64)pname, (u64)param, 0, 0, 0);
}
void glLightModeli(GLenum pname, GLint param) {
  gl_call(LIGHTMODELI, (u64)pname, (u64)param, 0, 0, 0, 0);
}
void glClipPlane(GLenum plane, const GLdouble *equation) {
  gl_call(CLIPPLANE, (u64)plane, (u64)(unsigned long)equation, 0, 0, 0, 0);
}
