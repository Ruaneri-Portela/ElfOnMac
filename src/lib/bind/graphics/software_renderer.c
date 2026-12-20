/*
 * glsw.c — rasterizador de software minimalista para o modulo OpenGL.
 * Interpreta os comandos GL do convidado (subset usado pelo glxgears) e
 * produz uma imagem RGBA que e apresentada na janela X via XPutImage.
 */
#include "opengl.h"
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

typedef struct { double v[4][4]; } mat4;
typedef struct { double x,y,z; unsigned char r,g,b; } vert;

#define MAXV 200000
#define MAX_PIXELS (16u * 1024u * 1024u)
#define MAX_LISTS 64
static mat4 mv, proj;
static mat4 mvstack[32];
static int mvsp;
static vert lists[MAX_LISTS][MAXV];
static int listn[MAX_LISTS], listcur = -1;
static unsigned char cur[3] = {255,255,255};
static unsigned char mat[3] = {200,200,200};
static int prim;
static int w = 640, h = 480;
static int force; static unsigned char frc[3];
static uint32_t *fb;
static float *zb;

static mat4 ident(void) { mat4 m; memset(&m,0,sizeof(m));
  m.v[0][0]=m.v[1][1]=m.v[2][2]=m.v[3][3]=1; return m; }
static void mul(mat4 *a, mat4 b) {
  mat4 r; memset(&r,0,sizeof(r));
  for(int i=0;i<4;i++) for(int j=0;j<4;j++)
    for(int k=0;k<4;k++) r.v[i][j]+=a->v[i][k]*b.v[k][j];
  *a=r;
}
static void trans(mat4 *m,double x,double y,double z) {
  mat4 t=ident(); t.v[0][3]=x;t.v[1][3]=y;t.v[2][3]=z; mul(m,t);
}
static void rotz(mat4 *m,double a) {
  mat4 t=ident(); double c=cos(a*M_PI/180),s=sin(a*M_PI/180);
  t.v[0][0]=c;t.v[0][1]=-s;t.v[1][0]=s;t.v[1][1]=c; mul(m,t);
}
static void rotx(mat4 *m,double a) {
  mat4 t=ident(); double c=cos(a*M_PI/180),s=sin(a*M_PI/180);
  t.v[1][1]=c;t.v[1][2]=-s;t.v[2][1]=s;t.v[2][2]=c; mul(m,t);
}
static void roty(mat4 *m,double a) {
  mat4 t=ident(); double c=cos(a*M_PI/180),s=sin(a*M_PI/180);
  t.v[0][0]=c;t.v[0][2]=s;t.v[2][0]=-s;t.v[2][2]=c; mul(m,t);
}
static void frustum(double l,double r,double b,double t,double n,double f) {
  proj=ident();
  proj.v[0][0]=2*n/(r-l); proj.v[0][2]=(r+l)/(r-l);
  proj.v[1][1]=2*n/(t-b); proj.v[1][2]=(t+b)/(t-b);
  proj.v[2][2]=-(f+n)/(f-n); proj.v[2][3]=-2*f*n/(f-n);
  proj.v[3][2]=-1;
}
static void point(double x,double y,double z,double *o) {
  double a[4]={x,y,z,1}, b[4];
  for(int i=0;i<4;i++){b[i]=0;for(int k=0;k<4;k++)b[i]+=mv.v[i][k]*a[k];}
  for(int i=0;i<4;i++){o[i]=0;for(int k=0;k<4;k++)o[i]+=proj.v[i][k]*b[k];}
}
static void tri(vert *a,vert *b,vert *c) {
  double pa[4],pb[4],pc[4];
  point(a->x,a->y,a->z,pa); point(b->x,b->y,b->z,pb); point(c->x,c->y,c->z,pc);
  if(pa[3]<=0||pb[3]<=0||pc[3]<=0) return;
  double ax=(pa[0]/pa[3]*0.5+0.5)*w, ay=(1-(pa[1]/pa[3]*0.5+0.5))*h;
  double bx=(pb[0]/pb[3]*0.5+0.5)*w, by=(1-(pb[1]/pb[3]*0.5+0.5))*h;
  double cx=(pc[0]/pc[3]*0.5+0.5)*w, cy=(1-(pc[1]/pc[3]*0.5+0.5))*h;
  double area=(bx-ax)*(cy-ay)-(by-ay)*(cx-ax);
  if(fabs(area)<1e-9) return;
  int x0=(int)(ax<bx?ax:cx), x1=(int)(ax>bx?ax:cx);
  if(bx<x0)x0=(int)bx; if(bx>x1)x1=(int)bx;
  if(cx<x0)x0=(int)cx; if(cx>x1)x1=(int)cx;
  int y0=(int)(ay<by?ay:cy), y1=(int)(ay>by?ay:cy);
  if(by<y0)y0=(int)by; if(by>y1)y1=(int)by;
  if(cy<y0)y0=(int)cy; if(cy>y1)y1=(int)cy;
  if(x0<0)x0=0; if(y0<0)y0=0; if(x1>=w)x1=w-1; if(y1>=h)y1=h-1;
  /* luz simples */
  double lx=-0.4,ly=0.5,lz=0.75, nl=sqrt(lx*lx+ly*ly+lz*lz);
  lx/=nl;ly/=nl;lz/=nl;
  double nx=(by-ay)*(cy-ay)-(bx-ax)*(cx-ax);
  double ny=(bx-ax)*(cy-ay)-(by-ay)*(cx-ax);
  double nz=1;
  double d=fabs((nx*lx+ny*ly+nz*lz)/(sqrt(nx*nx+ny*ny+1)*nl));
  double sh=0.25+0.75*d;
  unsigned char cr=force?frc[0]:a->r, cg=force?frc[1]:a->g,
                cb=force?frc[2]:a->b;
  unsigned char r=(unsigned char)(cr*sh),g=(unsigned char)(cg*sh),
                b2=(unsigned char)(cb*sh);
  double z=(pa[2]/pa[3]+pb[2]/pb[3]+pc[2]/pc[3])/3;
  for(int y=y0;y<=y1;y++) for(int x=x0;x<=x1;x++) {
    double w1=((bx-ax)*(y-ay)-(by-ay)*(x-ax))/area;
    double w2=((cx-bx)*(y-by)-(cy-by)*(x-bx))/area;
    double w0=1-w1-w2;
    if(w0<0||w1<0||w2<0) continue;
    int idx=y*w+x;
    if(z<zb[idx]) { zb[idx]=(float)z;
      fb[idx]=0xff000000u|((uint32_t)r<<16)|((uint32_t)g<<8)|b2; }
  }
}
static void drawlist(int id) {
  if(id<0||id>=MAX_LISTS)return;
  vert *v=lists[id]; int n=listn[id];
  for(int i=0;i+2<n;i+=3) tri(&v[i],&v[i+1],&v[i+2]);
}
void glsw_init(int ww,int hh) {
  if(ww<=0||hh<=0)return;
  size_t sw=(size_t)ww, sh=(size_t)hh;
  if(sw>SIZE_MAX/sh)return;
  size_t pixels=sw*sh;
  if(pixels>MAX_PIXELS||pixels>SIZE_MAX/sizeof(*fb)||
     pixels>SIZE_MAX/sizeof(*zb))return;
  if(ww!=w||hh!=h||!fb||!zb) {
    uint32_t *new_fb=malloc(pixels*sizeof(*new_fb));
    float *new_zb=malloc(pixels*sizeof(*new_zb));
    if(!new_fb||!new_zb) {
      free(new_fb);
      free(new_zb);
      return;
    }
    free(fb);
    free(zb);
    fb=new_fb;
    zb=new_zb;
    w=ww;
    h=hh;
  }
  memset(fb,0,pixels*sizeof(*fb));
  for(size_t i=0;i<pixels;i++)zb[i]=1e9f;
  mv=ident(); proj=ident(); mvsp=0;
}
void glsw_clear(void) {
  if(!fb||!zb)return;
  memset(fb,0,(size_t)w*h*4);
  for(int i=0;i<w*h;i++) zb[i]=1e9f;
}
void glsw_viewport(int x,int y,int ww,int hh) { if(ww>0&&hh>0)glsw_init(ww,hh); }
void glsw_matrix(int mode) { (void)mode; }
void glsw_identity(void) { mv=ident(); }
void glsw_push(void) { if(mvsp<32)mvstack[mvsp++]=mv; }
void glsw_pop(void) { if(mvsp>0)mv=mvstack[--mvsp]; }
void glsw_rotate(int axis,double a) {
  if(axis==0)rotx(&mv,a); else if(axis==1)roty(&mv,a); else rotz(&mv,a);
}
void glsw_translate(double x,double y,double z) { trans(&mv,x,y,z); }
void glsw_frustum(double a,double b,double c,double d,double e,double f) {
  frustum(a,b,c,d,e,f);
}
static vert quad[4]; static int qn;
static void emit(vert a,vert b,vert c) {
  if(listcur==-1) {
    tri(&a,&b,&c);
    return;
  }
  if(listcur<0||listcur>=MAX_LISTS)return;
  if(listn[listcur]+3>=MAXV)return;
  lists[listcur][listn[listcur]++]=a;
  lists[listcur][listn[listcur]++]=b;
  lists[listcur][listn[listcur]++]=c;
}
void glsw_begin(int mode) { prim=mode; qn=0; }
void glsw_end(void) { prim=0; qn=0; }
void glsw_vertex(double x,double y,double z) {
  if(prim==0||qn>=4)return;
  vert *v=&quad[qn++];
  v->x=x;v->y=y;v->z=z;v->r=mat[0];v->g=mat[1];v->b=mat[2];
  if(prim==8 && qn==4) { emit(quad[0],quad[1],quad[2]); emit(quad[1],quad[2],quad[3]); quad[0]=quad[2];quad[1]=quad[3];qn=2; }
  else if(prim==7 && qn==4) { emit(quad[0],quad[1],quad[2]); emit(quad[0],quad[2],quad[3]); qn=0; }
  else if(prim==4 && qn==3) { emit(quad[0],quad[1],quad[2]); qn=0; }
}
void glsw_color(double r,double g,double b) {
  cur[0]=(unsigned char)(r*255);cur[1]=(unsigned char)(g*255);
  cur[2]=(unsigned char)(b*255); mat[0]=cur[0];mat[1]=cur[1];mat[2]=cur[2];
}
void glsw_material3(double r,double g,double b) {
  mat[0]=(unsigned char)(r*255);
  mat[1]=(unsigned char)(g*255);
  mat[2]=(unsigned char)(b*255);
}
void glsw_genlist(int n) {
  if(n<0||n>=MAX_LISTS) {
    listcur=-2;
    return;
  }
  listcur=n;
  listn[n]=0;
}
void glsw_endlist(void) { listcur=-1; }
void glsw_calllist(int n) { drawlist(n); }
void glsw_deletelist(int n) {
  if(n>=0&&n<MAX_LISTS)listn[n]=0;
}
void glsw_force(int on,double r,double g,double b) {
  force=on; frc[0]=(unsigned char)(r*255); frc[1]=(unsigned char)(g*255);
  frc[2]=(unsigned char)(b*255);
}
uint32_t *glsw_pixels(void) { return fb; }
int glsw_width(void){return w;}
int glsw_height(void){return h;}
