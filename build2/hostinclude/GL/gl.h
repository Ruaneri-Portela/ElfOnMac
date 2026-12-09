#ifndef FAKE_GL_H
#define FAKE_GL_H
typedef float GLfloat; typedef double GLdouble; typedef int GLint;
typedef unsigned int GLuint; typedef unsigned char GLboolean;
typedef unsigned int GLenum; typedef unsigned int GLbitfield;
typedef int GLsizei; typedef float GLclampf; typedef unsigned char GLubyte;
#define GL_FALSE 0
#define GL_TRUE 1
#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_DEPTH_BUFFER_BIT 0x00000100
#define GL_PROJECTION 0x1701
#define GL_MODELVIEW 0x1700
#define GL_QUAD_STRIP 0x0008
#define GL_QUADS 0x0007
#define GL_TRIANGLES 0x0004
#define GL_FLAT 0x1D00
#define GL_SMOOTH 0x1D01
#define GL_COMPILE 0x1300
#define GL_LIGHTING 0x0B50
#define GL_LIGHT0 0x4000
#define GL_NORMALIZE 0x0BA1
#define GL_DEPTH_TEST 0x0B71
#define GL_CULL_FACE 0x0B44
#define GL_FRONT 0x0404
#define GL_POSITION 0x1208
#define GL_DIFFUSE 0x1201
#define GL_SPECULAR 0x1203
#define GL_AMBIENT_AND_DIFFUSE 0x1602
#define GL_SHININESS 0x1603
#define GL_VENDOR 0x1F00
#define GL_RENDERER 0x1F01
#define GL_VERSION 0x1F02
#define GL_EXTENSIONS 0x1F03
#define GL_BACK_LEFT 0x0402
#define GL_BACK_RIGHT 0x0403
void glClear(GLbitfield); void glViewport(GLint,GLint,GLsizei,GLsizei);
void glMatrixMode(GLenum); void glLoadIdentity(void);
void glPushMatrix(void); void glPopMatrix(void);
void glRotatef(GLfloat,GLfloat,GLfloat,GLfloat);
void glTranslatef(GLfloat,GLfloat,GLfloat); void glTranslated(GLdouble,GLdouble,GLdouble);
void glFrustum(GLdouble,GLdouble,GLdouble,GLdouble,GLdouble,GLdouble);
void glBegin(GLenum); void glEnd(void);
void glVertex3f(GLfloat,GLfloat,GLfloat); void glNormal3f(GLfloat,GLfloat,GLfloat);
void glColor3f(GLfloat,GLfloat,GLfloat); void glShadeModel(GLenum);
GLuint glGenLists(GLsizei); void glNewList(GLuint,GLenum); void glEndList(void);
void glCallList(GLuint); void glDeleteLists(GLuint,GLsizei);
void glEnable(GLenum); void glDisable(GLenum);
void glLightfv(GLenum,GLenum,const GLfloat*); void glMaterialfv(GLenum,GLenum,const GLfloat*);
const unsigned char *glGetString(GLenum); void glDrawBuffer(GLenum); void glFlush(void);
void glGetIntegerv(GLenum,GLint*);
#endif
