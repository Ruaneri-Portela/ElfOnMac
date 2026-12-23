/* Generated from the GL entry points used in opengl.c. Do not edit by hand.
 *
 * Each alias is a function pointer. OpenGL.framework and the XQuartz libGL do
 * not share dispatch for a GLX context, so the pointer set is refreshed from
 * the active backend on every context switch (gl_dispatch_aliases_refresh).
 * The call sites stay unchanged: the macro maps the GL name onto the pointer.
 */
#ifndef EOM_GL_DISPATCH_ALIASES_H
#define EOM_GL_DISPATCH_ALIASES_H

#define EOM_GL_ALIASES(X) \
  X(glAlphaFunc) \
  X(glBegin) \
  X(glBindFramebufferEXT) \
  X(glBindRenderbufferEXT) \
  X(glBindTexture) \
  X(glBlendFunc) \
  X(glCallList) \
  X(glCheckFramebufferStatusEXT) \
  X(glClear) \
  X(glClearColor) \
  X(glClearDepth) \
  X(glClearStencil) \
  X(glColor3d) \
  X(glColor3f) \
  X(glColor3fv) \
  X(glColor3ub) \
  X(glColor4f) \
  X(glColor4fv) \
  X(glColor4ub) \
  X(glColor4ubv) \
  X(glColorMask) \
  X(glColorMaterial) \
  X(glColorPointer) \
  X(glCompressedTexImage2D) \
  X(glCompressedTexSubImage2D) \
  X(glCopyTexSubImage2D) \
  X(glCullFace) \
  X(glDeleteFramebuffersEXT) \
  X(glDeleteLists) \
  X(glDeleteRenderbuffersEXT) \
  X(glDeleteTextures) \
  X(glDepthFunc) \
  X(glDepthMask) \
  X(glDisable) \
  X(glDisableClientState) \
  X(glDrawArrays) \
  X(glDrawBuffer) \
  X(glDrawElements) \
  X(glEnable) \
  X(glEnableClientState) \
  X(glEnd) \
  X(glEndList) \
  X(glFinish) \
  X(glFlush) \
  X(glFogf) \
  X(glFogfv) \
  X(glFogi) \
  X(glFramebufferRenderbufferEXT) \
  X(glFramebufferTexture2DEXT) \
  X(glFrontFace) \
  X(glFrustum) \
  X(glGenFramebuffersEXT) \
  X(glGenLists) \
  X(glGenRenderbuffersEXT) \
  X(glGenTextures) \
  X(glGenerateMipmap) \
  X(glGetDoublev) \
  X(glGetError) \
  X(glGetFloatv) \
  X(glGetIntegerv) \
  X(glGetString) \
  X(glGetTexEnviv) \
  X(glGetTexImage) \
  X(glGetTexLevelParameteriv) \
  X(glGetTexParameteriv) \
  X(glHint) \
  X(glIsEnabled) \
  X(glIsList) \
  X(glLightModelfv) \
  X(glLightf) \
  X(glLightfv) \
  X(glLineWidth) \
  X(glLoadIdentity) \
  X(glLoadMatrixd) \
  X(glLoadMatrixf) \
  X(glMaterialf) \
  X(glMaterialfv) \
  X(glMatrixMode) \
  X(glMultMatrixd) \
  X(glMultMatrixf) \
  X(glNewList) \
  X(glNormal3f) \
  X(glNormal3fv) \
  X(glNormalPointer) \
  X(glOrtho) \
  X(glPixelStorei) \
  X(glPointSize) \
  X(glPolygonMode) \
  X(glPolygonOffset) \
  X(glPopAttrib) \
  X(glPopMatrix) \
  X(glPushAttrib) \
  X(glPushMatrix) \
  X(glReadBuffer) \
  X(glReadPixels) \
  X(glRectf) \
  X(glRenderbufferStorageEXT) \
  X(glRotatef) \
  X(glScalef) \
  X(glScissor) \
  X(glShadeModel) \
  X(glStencilFunc) \
  X(glStencilMask) \
  X(glStencilOp) \
  X(glTexCoord2f) \
  X(glTexCoord2fv) \
  X(glTexCoord2i) \
  X(glTexCoordPointer) \
  X(glTexEnvf) \
  X(glTexEnvfv) \
  X(glTexEnvi) \
  X(glTexImage2D) \
  X(glTexParameterf) \
  X(glTexParameterfv) \
  X(glTexParameteri) \
  X(glTexParameteriv) \
  X(glTexSubImage2D) \
  X(glTranslated) \
  X(glTranslatef) \
  X(glVertex2d) \
  X(glVertex2f) \
  X(glVertex3f) \
  X(glVertex3fv) \
  X(glVertexPointer) \
  X(glViewport)

static __typeof__(&glAlphaFunc) eom_glAlphaFunc;
#define glAlphaFunc (*eom_glAlphaFunc)
static __typeof__(&glBegin) eom_glBegin;
#define glBegin (*eom_glBegin)
static __typeof__(&glBindFramebufferEXT) eom_glBindFramebufferEXT;
#define glBindFramebufferEXT (*eom_glBindFramebufferEXT)
static __typeof__(&glBindRenderbufferEXT) eom_glBindRenderbufferEXT;
#define glBindRenderbufferEXT (*eom_glBindRenderbufferEXT)
static __typeof__(&glBindTexture) eom_glBindTexture;
#define glBindTexture (*eom_glBindTexture)
static __typeof__(&glBlendFunc) eom_glBlendFunc;
#define glBlendFunc (*eom_glBlendFunc)
static __typeof__(&glCallList) eom_glCallList;
#define glCallList (*eom_glCallList)
static __typeof__(&glCheckFramebufferStatusEXT) eom_glCheckFramebufferStatusEXT;
#define glCheckFramebufferStatusEXT (*eom_glCheckFramebufferStatusEXT)
static __typeof__(&glClear) eom_glClear;
#define glClear (*eom_glClear)
static __typeof__(&glClearColor) eom_glClearColor;
#define glClearColor (*eom_glClearColor)
static __typeof__(&glClearDepth) eom_glClearDepth;
#define glClearDepth (*eom_glClearDepth)
static __typeof__(&glClearStencil) eom_glClearStencil;
#define glClearStencil (*eom_glClearStencil)
static __typeof__(&glColor3d) eom_glColor3d;
#define glColor3d (*eom_glColor3d)
static __typeof__(&glColor3f) eom_glColor3f;
#define glColor3f (*eom_glColor3f)
static __typeof__(&glColor3fv) eom_glColor3fv;
#define glColor3fv (*eom_glColor3fv)
static __typeof__(&glColor3ub) eom_glColor3ub;
#define glColor3ub (*eom_glColor3ub)
static __typeof__(&glColor4f) eom_glColor4f;
#define glColor4f (*eom_glColor4f)
static __typeof__(&glColor4fv) eom_glColor4fv;
#define glColor4fv (*eom_glColor4fv)
static __typeof__(&glColor4ub) eom_glColor4ub;
#define glColor4ub (*eom_glColor4ub)
static __typeof__(&glColor4ubv) eom_glColor4ubv;
#define glColor4ubv (*eom_glColor4ubv)
static __typeof__(&glColorMask) eom_glColorMask;
#define glColorMask (*eom_glColorMask)
static __typeof__(&glColorMaterial) eom_glColorMaterial;
#define glColorMaterial (*eom_glColorMaterial)
static __typeof__(&glColorPointer) eom_glColorPointer;
#define glColorPointer (*eom_glColorPointer)
static __typeof__(&glCompressedTexImage2D) eom_glCompressedTexImage2D;
#define glCompressedTexImage2D (*eom_glCompressedTexImage2D)
static __typeof__(&glCompressedTexSubImage2D) eom_glCompressedTexSubImage2D;
#define glCompressedTexSubImage2D (*eom_glCompressedTexSubImage2D)
static __typeof__(&glCopyTexSubImage2D) eom_glCopyTexSubImage2D;
#define glCopyTexSubImage2D (*eom_glCopyTexSubImage2D)
static __typeof__(&glCullFace) eom_glCullFace;
#define glCullFace (*eom_glCullFace)
static __typeof__(&glDeleteFramebuffersEXT) eom_glDeleteFramebuffersEXT;
#define glDeleteFramebuffersEXT (*eom_glDeleteFramebuffersEXT)
static __typeof__(&glDeleteLists) eom_glDeleteLists;
#define glDeleteLists (*eom_glDeleteLists)
static __typeof__(&glDeleteRenderbuffersEXT) eom_glDeleteRenderbuffersEXT;
#define glDeleteRenderbuffersEXT (*eom_glDeleteRenderbuffersEXT)
static __typeof__(&glDeleteTextures) eom_glDeleteTextures;
#define glDeleteTextures (*eom_glDeleteTextures)
static __typeof__(&glDepthFunc) eom_glDepthFunc;
#define glDepthFunc (*eom_glDepthFunc)
static __typeof__(&glDepthMask) eom_glDepthMask;
#define glDepthMask (*eom_glDepthMask)
static __typeof__(&glDisable) eom_glDisable;
#define glDisable (*eom_glDisable)
static __typeof__(&glDisableClientState) eom_glDisableClientState;
#define glDisableClientState (*eom_glDisableClientState)
static __typeof__(&glDrawArrays) eom_glDrawArrays;
#define glDrawArrays (*eom_glDrawArrays)
static __typeof__(&glDrawBuffer) eom_glDrawBuffer;
#define glDrawBuffer (*eom_glDrawBuffer)
static __typeof__(&glDrawElements) eom_glDrawElements;
#define glDrawElements (*eom_glDrawElements)
static __typeof__(&glEnable) eom_glEnable;
#define glEnable (*eom_glEnable)
static __typeof__(&glEnableClientState) eom_glEnableClientState;
#define glEnableClientState (*eom_glEnableClientState)
static __typeof__(&glEnd) eom_glEnd;
#define glEnd (*eom_glEnd)
static __typeof__(&glEndList) eom_glEndList;
#define glEndList (*eom_glEndList)
static __typeof__(&glFinish) eom_glFinish;
#define glFinish (*eom_glFinish)
static __typeof__(&glFlush) eom_glFlush;
#define glFlush (*eom_glFlush)
static __typeof__(&glFogf) eom_glFogf;
#define glFogf (*eom_glFogf)
static __typeof__(&glFogfv) eom_glFogfv;
#define glFogfv (*eom_glFogfv)
static __typeof__(&glFogi) eom_glFogi;
#define glFogi (*eom_glFogi)
static __typeof__(&glFramebufferRenderbufferEXT) eom_glFramebufferRenderbufferEXT;
#define glFramebufferRenderbufferEXT (*eom_glFramebufferRenderbufferEXT)
static __typeof__(&glFramebufferTexture2DEXT) eom_glFramebufferTexture2DEXT;
#define glFramebufferTexture2DEXT (*eom_glFramebufferTexture2DEXT)
static __typeof__(&glFrontFace) eom_glFrontFace;
#define glFrontFace (*eom_glFrontFace)
static __typeof__(&glFrustum) eom_glFrustum;
#define glFrustum (*eom_glFrustum)
static __typeof__(&glGenFramebuffersEXT) eom_glGenFramebuffersEXT;
#define glGenFramebuffersEXT (*eom_glGenFramebuffersEXT)
static __typeof__(&glGenLists) eom_glGenLists;
#define glGenLists (*eom_glGenLists)
static __typeof__(&glGenRenderbuffersEXT) eom_glGenRenderbuffersEXT;
#define glGenRenderbuffersEXT (*eom_glGenRenderbuffersEXT)
static __typeof__(&glGenTextures) eom_glGenTextures;
#define glGenTextures (*eom_glGenTextures)
static __typeof__(&glGenerateMipmap) eom_glGenerateMipmap;
#define glGenerateMipmap (*eom_glGenerateMipmap)
static __typeof__(&glGetDoublev) eom_glGetDoublev;
#define glGetDoublev (*eom_glGetDoublev)
static __typeof__(&glGetError) eom_glGetError;
#define glGetError (*eom_glGetError)
static __typeof__(&glGetFloatv) eom_glGetFloatv;
#define glGetFloatv (*eom_glGetFloatv)
static __typeof__(&glGetIntegerv) eom_glGetIntegerv;
#define glGetIntegerv (*eom_glGetIntegerv)
static __typeof__(&glGetString) eom_glGetString;
#define glGetString (*eom_glGetString)
static __typeof__(&glGetTexEnviv) eom_glGetTexEnviv;
#define glGetTexEnviv (*eom_glGetTexEnviv)
static __typeof__(&glGetTexImage) eom_glGetTexImage;
#define glGetTexImage (*eom_glGetTexImage)
static __typeof__(&glGetTexLevelParameteriv) eom_glGetTexLevelParameteriv;
#define glGetTexLevelParameteriv (*eom_glGetTexLevelParameteriv)
static __typeof__(&glGetTexParameteriv) eom_glGetTexParameteriv;
#define glGetTexParameteriv (*eom_glGetTexParameteriv)
static __typeof__(&glHint) eom_glHint;
#define glHint (*eom_glHint)
static __typeof__(&glIsEnabled) eom_glIsEnabled;
#define glIsEnabled (*eom_glIsEnabled)
static __typeof__(&glIsList) eom_glIsList;
#define glIsList (*eom_glIsList)
static __typeof__(&glLightModelfv) eom_glLightModelfv;
#define glLightModelfv (*eom_glLightModelfv)
static __typeof__(&glLightf) eom_glLightf;
#define glLightf (*eom_glLightf)
static __typeof__(&glLightfv) eom_glLightfv;
#define glLightfv (*eom_glLightfv)
static __typeof__(&glLineWidth) eom_glLineWidth;
#define glLineWidth (*eom_glLineWidth)
static __typeof__(&glLoadIdentity) eom_glLoadIdentity;
#define glLoadIdentity (*eom_glLoadIdentity)
static __typeof__(&glLoadMatrixd) eom_glLoadMatrixd;
#define glLoadMatrixd (*eom_glLoadMatrixd)
static __typeof__(&glLoadMatrixf) eom_glLoadMatrixf;
#define glLoadMatrixf (*eom_glLoadMatrixf)
static __typeof__(&glMaterialf) eom_glMaterialf;
#define glMaterialf (*eom_glMaterialf)
static __typeof__(&glMaterialfv) eom_glMaterialfv;
#define glMaterialfv (*eom_glMaterialfv)
static __typeof__(&glMatrixMode) eom_glMatrixMode;
#define glMatrixMode (*eom_glMatrixMode)
static __typeof__(&glMultMatrixd) eom_glMultMatrixd;
#define glMultMatrixd (*eom_glMultMatrixd)
static __typeof__(&glMultMatrixf) eom_glMultMatrixf;
#define glMultMatrixf (*eom_glMultMatrixf)
static __typeof__(&glNewList) eom_glNewList;
#define glNewList (*eom_glNewList)
static __typeof__(&glNormal3f) eom_glNormal3f;
#define glNormal3f (*eom_glNormal3f)
static __typeof__(&glNormal3fv) eom_glNormal3fv;
#define glNormal3fv (*eom_glNormal3fv)
static __typeof__(&glNormalPointer) eom_glNormalPointer;
#define glNormalPointer (*eom_glNormalPointer)
static __typeof__(&glOrtho) eom_glOrtho;
#define glOrtho (*eom_glOrtho)
static __typeof__(&glPixelStorei) eom_glPixelStorei;
#define glPixelStorei (*eom_glPixelStorei)
static __typeof__(&glPointSize) eom_glPointSize;
#define glPointSize (*eom_glPointSize)
static __typeof__(&glPolygonMode) eom_glPolygonMode;
#define glPolygonMode (*eom_glPolygonMode)
static __typeof__(&glPolygonOffset) eom_glPolygonOffset;
#define glPolygonOffset (*eom_glPolygonOffset)
static __typeof__(&glPopAttrib) eom_glPopAttrib;
#define glPopAttrib (*eom_glPopAttrib)
static __typeof__(&glPopMatrix) eom_glPopMatrix;
#define glPopMatrix (*eom_glPopMatrix)
static __typeof__(&glPushAttrib) eom_glPushAttrib;
#define glPushAttrib (*eom_glPushAttrib)
static __typeof__(&glPushMatrix) eom_glPushMatrix;
#define glPushMatrix (*eom_glPushMatrix)
static __typeof__(&glReadBuffer) eom_glReadBuffer;
#define glReadBuffer (*eom_glReadBuffer)
static __typeof__(&glReadPixels) eom_glReadPixels;
#define glReadPixels (*eom_glReadPixels)
static __typeof__(&glRectf) eom_glRectf;
#define glRectf (*eom_glRectf)
static __typeof__(&glRenderbufferStorageEXT) eom_glRenderbufferStorageEXT;
#define glRenderbufferStorageEXT (*eom_glRenderbufferStorageEXT)
static __typeof__(&glRotatef) eom_glRotatef;
#define glRotatef (*eom_glRotatef)
static __typeof__(&glScalef) eom_glScalef;
#define glScalef (*eom_glScalef)
static __typeof__(&glScissor) eom_glScissor;
#define glScissor (*eom_glScissor)
static __typeof__(&glShadeModel) eom_glShadeModel;
#define glShadeModel (*eom_glShadeModel)
static __typeof__(&glStencilFunc) eom_glStencilFunc;
#define glStencilFunc (*eom_glStencilFunc)
static __typeof__(&glStencilMask) eom_glStencilMask;
#define glStencilMask (*eom_glStencilMask)
static __typeof__(&glStencilOp) eom_glStencilOp;
#define glStencilOp (*eom_glStencilOp)
static __typeof__(&glTexCoord2f) eom_glTexCoord2f;
#define glTexCoord2f (*eom_glTexCoord2f)
static __typeof__(&glTexCoord2fv) eom_glTexCoord2fv;
#define glTexCoord2fv (*eom_glTexCoord2fv)
static __typeof__(&glTexCoord2i) eom_glTexCoord2i;
#define glTexCoord2i (*eom_glTexCoord2i)
static __typeof__(&glTexCoordPointer) eom_glTexCoordPointer;
#define glTexCoordPointer (*eom_glTexCoordPointer)
static __typeof__(&glTexEnvf) eom_glTexEnvf;
#define glTexEnvf (*eom_glTexEnvf)
static __typeof__(&glTexEnvfv) eom_glTexEnvfv;
#define glTexEnvfv (*eom_glTexEnvfv)
static __typeof__(&glTexEnvi) eom_glTexEnvi;
#define glTexEnvi (*eom_glTexEnvi)
static __typeof__(&glTexImage2D) eom_glTexImage2D;
#define glTexImage2D (*eom_glTexImage2D)
static __typeof__(&glTexParameterf) eom_glTexParameterf;
#define glTexParameterf (*eom_glTexParameterf)
static __typeof__(&glTexParameterfv) eom_glTexParameterfv;
#define glTexParameterfv (*eom_glTexParameterfv)
static __typeof__(&glTexParameteri) eom_glTexParameteri;
#define glTexParameteri (*eom_glTexParameteri)
static __typeof__(&glTexParameteriv) eom_glTexParameteriv;
#define glTexParameteriv (*eom_glTexParameteriv)
static __typeof__(&glTexSubImage2D) eom_glTexSubImage2D;
#define glTexSubImage2D (*eom_glTexSubImage2D)
static __typeof__(&glTranslated) eom_glTranslated;
#define glTranslated (*eom_glTranslated)
static __typeof__(&glTranslatef) eom_glTranslatef;
#define glTranslatef (*eom_glTranslatef)
static __typeof__(&glVertex2d) eom_glVertex2d;
#define glVertex2d (*eom_glVertex2d)
static __typeof__(&glVertex2f) eom_glVertex2f;
#define glVertex2f (*eom_glVertex2f)
static __typeof__(&glVertex3f) eom_glVertex3f;
#define glVertex3f (*eom_glVertex3f)
static __typeof__(&glVertex3fv) eom_glVertex3fv;
#define glVertex3fv (*eom_glVertex3fv)
static __typeof__(&glVertexPointer) eom_glVertexPointer;
#define glVertexPointer (*eom_glVertexPointer)
static __typeof__(&glViewport) eom_glViewport;
#define glViewport (*eom_glViewport)

#endif
