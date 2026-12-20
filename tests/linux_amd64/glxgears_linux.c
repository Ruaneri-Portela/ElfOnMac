/* glxgears Linux — geometria real do Mesa (mesa-demos 9.0.0) */
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <GL/gl.h>
#include <GL/glx.h>
#include <GL/glxext.h>

typedef long long i64;
static i64 sc6(i64 n,i64 a0,i64 a1,i64 a2){i64 r=n;__asm__ volatile("syscall":"+a"(r):"D"(a0),"S"(a1),"d"(a2):"rcx","r11","memory");return r;}
static void wr(const char*s){int n=0;while(s[n])n++;sc6(1,1,(i64)s,n);}
static void prnum(i64 v){char b[24];int n=0;if(v<0){wr("-");v=-v;}do{b[n++]='0'+v%10;v/=10;}while(v);while(n)sc6(1,1,(i64)(b+--n),1);}
static void printf(const char*fmt,...) { wr(fmt); }
static void fflush(void*x){(void)x;}
static double dcos(double x){double r=1,t=1;for(int i=1;i<12;i++){t*=-x*x/((2*i-1)*(2*i));r+=t;}return r;}
static double dsin(double x){double r=x,t=x;for(int i=1;i<12;i++){t*=-x*x/((2*i)*(2*i+1));r+=t;}return r;}
#define cos dcos
#define sin dsin
__attribute__((noreturn)) static void exit(int c){sc6(231,c,0,0);for(;;){}}

#define NULL 0
static double dsqrt(double x){double g=x;for(int i=0;i<30;i++)g=(g+x/g)*0.5;return g;}
#define sqrt dsqrt
#ifndef M_PI
#define M_PI 3.14159265
#endif
static GLfloat view_rotx=20.0, view_roty=30.0, view_rotz=0.0;
static GLint gear1,gear2,gear3;
static GLfloat angle=0.0;

static void
gear(GLfloat inner_radius, GLfloat outer_radius, GLfloat width,
     GLint teeth, GLfloat tooth_depth)
{
   GLint i;
   GLfloat r0, r1, r2;
   GLfloat angle, da;
   GLfloat u, v, len;

   r0 = inner_radius;
   r1 = outer_radius - tooth_depth / 2.0;
   r2 = outer_radius + tooth_depth / 2.0;

   da = 2.0 * M_PI / teeth / 4.0;

   glShadeModel(GL_FLAT);

   glNormal3f(0.0, 0.0, 1.0);

   /* draw front face */
   glBegin(GL_QUAD_STRIP);
   for (i = 0; i <= teeth; i++) {
      angle = i * 2.0 * M_PI / teeth;
      glVertex3f(r0 * cos(angle), r0 * sin(angle), width * 0.5);
      glVertex3f(r1 * cos(angle), r1 * sin(angle), width * 0.5);
      if (i < teeth) {
	 glVertex3f(r0 * cos(angle), r0 * sin(angle), width * 0.5);
	 glVertex3f(r1 * cos(angle + 3 * da), r1 * sin(angle + 3 * da),
		    width * 0.5);
      }
   }
   glEnd();

   /* draw front sides of teeth */
   glBegin(GL_QUADS);
   da = 2.0 * M_PI / teeth / 4.0;
   for (i = 0; i < teeth; i++) {
      angle = i * 2.0 * M_PI / teeth;

      glVertex3f(r1 * cos(angle), r1 * sin(angle), width * 0.5);
      glVertex3f(r2 * cos(angle + da), r2 * sin(angle + da), width * 0.5);
      glVertex3f(r2 * cos(angle + 2 * da), r2 * sin(angle + 2 * da),
		 width * 0.5);
      glVertex3f(r1 * cos(angle + 3 * da), r1 * sin(angle + 3 * da),
		 width * 0.5);
   }
   glEnd();

   glNormal3f(0.0, 0.0, -1.0);

   /* draw back face */
   glBegin(GL_QUAD_STRIP);
   for (i = 0; i <= teeth; i++) {
      angle = i * 2.0 * M_PI / teeth;
      glVertex3f(r1 * cos(angle), r1 * sin(angle), -width * 0.5);
      glVertex3f(r0 * cos(angle), r0 * sin(angle), -width * 0.5);
      if (i < teeth) {
	 glVertex3f(r1 * cos(angle + 3 * da), r1 * sin(angle + 3 * da),
		    -width * 0.5);
	 glVertex3f(r0 * cos(angle), r0 * sin(angle), -width * 0.5);
      }
   }
   glEnd();

   /* draw back sides of teeth */
   glBegin(GL_QUADS);
   da = 2.0 * M_PI / teeth / 4.0;
   for (i = 0; i < teeth; i++) {
      angle = i * 2.0 * M_PI / teeth;

      glVertex3f(r1 * cos(angle + 3 * da), r1 * sin(angle + 3 * da),
		 -width * 0.5);
      glVertex3f(r2 * cos(angle + 2 * da), r2 * sin(angle + 2 * da),
		 -width * 0.5);
      glVertex3f(r2 * cos(angle + da), r2 * sin(angle + da), -width * 0.5);
      glVertex3f(r1 * cos(angle), r1 * sin(angle), -width * 0.5);
   }
   glEnd();

   /* draw outward faces of teeth */
   glBegin(GL_QUAD_STRIP);
   for (i = 0; i < teeth; i++) {
      angle = i * 2.0 * M_PI / teeth;

      glVertex3f(r1 * cos(angle), r1 * sin(angle), width * 0.5);
      glVertex3f(r1 * cos(angle), r1 * sin(angle), -width * 0.5);
      u = r2 * cos(angle + da) - r1 * cos(angle);
      v = r2 * sin(angle + da) - r1 * sin(angle);
      len = sqrt(u * u + v * v);
      u /= len;
      v /= len;
      glNormal3f(v, -u, 0.0);
      glVertex3f(r2 * cos(angle + da), r2 * sin(angle + da), width * 0.5);
      glVertex3f(r2 * cos(angle + da), r2 * sin(angle + da), -width * 0.5);
      glNormal3f(cos(angle), sin(angle), 0.0);
      glVertex3f(r2 * cos(angle + 2 * da), r2 * sin(angle + 2 * da),
		 width * 0.5);
      glVertex3f(r2 * cos(angle + 2 * da), r2 * sin(angle + 2 * da),
		 -width * 0.5);
      u = r1 * cos(angle + 3 * da) - r2 * cos(angle + 2 * da);
      v = r1 * sin(angle + 3 * da) - r2 * sin(angle + 2 * da);
      glNormal3f(v, -u, 0.0);
      glVertex3f(r1 * cos(angle + 3 * da), r1 * sin(angle + 3 * da),
		 width * 0.5);
      glVertex3f(r1 * cos(angle + 3 * da), r1 * sin(angle + 3 * da),
		 -width * 0.5);
      glNormal3f(cos(angle), sin(angle), 0.0);
   }

   glVertex3f(r1 * cos(0), r1 * sin(0), width * 0.5);
   glVertex3f(r1 * cos(0), r1 * sin(0), -width * 0.5);

   glEnd();

   glShadeModel(GL_SMOOTH);

   /* draw inside radius cylinder */
   glBegin(GL_QUAD_STRIP);
   for (i = 0; i <= teeth; i++) {
      angle = i * 2.0 * M_PI / teeth;
      glNormal3f(-cos(angle), -sin(angle), 0.0);
      glVertex3f(r0 * cos(angle), r0 * sin(angle), -width * 0.5);
      glVertex3f(r0 * cos(angle), r0 * sin(angle), width * 0.5);
   }
   glEnd();
}


static void draw(void) {
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
  glPushMatrix();
  glRotatef(view_rotx,1,0,0); glRotatef(view_roty,0,1,0); glRotatef(view_rotz,0,0,1);
  glPushMatrix(); glTranslatef(-3.0,-2.0,0.0); glRotatef(angle,0,0,1); glCallList(gear1); glPopMatrix();
  glPushMatrix(); glTranslatef(3.1,-2.0,0.0); glRotatef(-2.0*angle-9.0,0,0,1); glCallList(gear2); glPopMatrix();
  glPushMatrix(); glTranslatef(-3.1,4.2,0.0); glRotatef(-2.0*angle-25.0,0,0,1); glCallList(gear3); glPopMatrix();
  glPopMatrix();
}
static void init(void) {
  static const GLfloat pos[4]={-3,4,9,0};
  static const GLfloat red[4]={0.8,0.1,0,1};
  static const GLfloat green[4]={0,0.8,0.2,1};
  static const GLfloat blue[4]={0.2,0.2,1.0,1};
  glLightfv(GL_LIGHT0,GL_POSITION,pos);
  glEnable(GL_LIGHTING); glEnable(GL_LIGHT0);
  glEnable(GL_DEPTH_TEST); glEnable(GL_NORMALIZE); glEnable(GL_CULL_FACE);
  gear1=glGenLists(1); glNewList(gear1,GL_COMPILE);
  glColor3f(0.85f,0.15f,0.10f); gear(1.0,4.0,1.0,20,0.7); glEndList();
  gear2=glGenLists(1); glNewList(gear2,GL_COMPILE);
  glColor3f(0.15f,0.85f,0.25f); gear(0.5,2.0,2.0,10,0.7); glEndList();
  gear3=glGenLists(1); glNewList(gear3,GL_COMPILE);
  glColor3f(0.20f,0.30f,1.00f); gear(1.3,2.0,0.5,10,0.7); glEndList();
  glEnable(GL_NORMALIZE);
}
static void reshape(int w,int h) {
  glViewport(0,0,w,h); glMatrixMode(GL_PROJECTION); glLoadIdentity();
  glFrustum(-1.0,1.0,-1.0,1.0,5.0,60.0);
  glMatrixMode(GL_MODELVIEW); glLoadIdentity(); glTranslatef(0,0,-40);
}
static void delay(void) {
  i64 r = sc6(0x2001,80,0,0);
  (void)r;
}



int main(void) {
  Display *dpy=XOpenDisplay(NULL);
  if (!dpy) { wr("GLX: XOpenDisplay failed\n"); return 2; }
  Window win=XCreateWindow(dpy,0,100,80,640,480,0,24,InputOutput,0x22,0,0);
  if (!win) { wr("GLX: XCreateWindow failed\n"); return 3; }
  XMapWindow(dpy,win);
  if (!glXMakeCurrent(dpy,win,(GLXContext)1)) {
    wr("GLX: glXMakeCurrent failed\n");
    return 4;
  }
  init(); reshape(640,480);
  wr("GLX: rodando glxgears Linux no XQuartz\n");
  for (int i=0;i<120;i++) {
    draw(); glXSwapBuffers(dpy,win);
    angle+=3.0; delay();
    XEvent ev;
    if (XPending(dpy)) { XNextEvent(dpy,&ev); if(ev.type==KeyPress) break; }
  }
  glDeleteLists(gear1,1); glDeleteLists(gear2,1); glDeleteLists(gear3,1);
  glXDestroyContext(dpy,(GLXContext)1); XDestroyWindow(dpy,win); XCloseDisplay(dpy);
  wr("GLX: glxgears terminou\n");
  return 0;
}
__attribute__((noreturn)) void _start(void) { exit(main()); }
