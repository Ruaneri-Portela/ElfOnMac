#include <assert.h>
#include <GL/glx.h>

int main(void) {
  const char *names[]={"glXGetProcAddress","glXGetConfig",
    "glXGetVisualFromFBConfig","glXQueryServerString","glXGetFBConfigAttrib",
    "glXIsDirect","glXGetFBConfigs","glXGetClientString","glXChooseFBConfig",
    "glXQueryVersion","glXCreateNewContext","glClear"};
  for(unsigned i=0;i<sizeof(names)/sizeof(names[0]);i++) {
    GLXProc p=glXGetProcAddress((const GLubyte*)names[i]);
    assert(p && p==glXGetProcAddressARB((const GLubyte*)names[i]));
  }
  assert(!glXGetProcAddress((const GLubyte*)"glCreateShader"));
  assert(!glXGetProcAddress(0));
  int n=99, major=99, minor=99;
  assert(!glXGetFBConfigs(0,0,&n) && n==0);
  n=99; assert(!glXChooseFBConfig(0,0,0,&n) && n==0);
  assert(!glXQueryVersion(0,&major,&minor) && major==0 && minor==0);
  assert(!glXCreateNewContext(0,0,0,0,0));
  assert(!glXMakeCurrent(0,1,0));
  const GLfloat shininess=32;
  glMaterialfv(0,0x1601,&shininess); /* must not read a color or issue syscall */
  return 0;
}
