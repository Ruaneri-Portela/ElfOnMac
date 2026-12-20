#include <assert.h>
#include <stdint.h>
#include <stddef.h>
extern int glsw_init(int,int);
extern int glsw_width(void),glsw_height(void);
extern uint32_t *glsw_pixels(void);
extern int glsw_alloclists(int);
extern void glsw_genlist(int),glsw_endlist(void),glsw_calllist(int),glsw_deletelist(int);
extern void glsw_begin(int),glsw_end(void),glsw_vertex(double,double,double);
extern void glsw_clear(void),glsw_matrix(int),glsw_identity(void);
extern void glsw_color(double,double,double),glsw_translate(double,double,double);
extern void glsw_frustum(double,double,double,double,double,double);

int main(void) {
  assert(!glsw_init(-1,64));
  assert(!glsw_init(8192,8192));
  assert(glsw_init(64,64));
  uint32_t *p=glsw_pixels();
  assert(p && glsw_init(64,64) && p==glsw_pixels());
  assert(!glsw_init(0,10) && p==glsw_pixels());
  assert(glsw_init(128,64) && glsw_width()==128 && glsw_height()==64);
  glsw_matrix(0x1701); glsw_identity();
  glsw_frustum(-1,1,-1,1,1,10);
  glsw_matrix(0x1700); glsw_identity(); glsw_translate(0,0,-2);
  glsw_color(1,0,0);
  glsw_begin(4);
  glsw_vertex(-0.8,-0.8,0); glsw_vertex(0.8,-0.8,0); glsw_vertex(0,0.8,0);
  glsw_end();
  int drawn=0;
  for(size_t i=0;i<128u*64;i++)if(glsw_pixels()[i])drawn=1;
  assert(drawn);
  glsw_clear();
  for(size_t i=0;i<128u*64;i++)assert(!glsw_pixels()[i]);
  assert(!glsw_alloclists(0) && !glsw_alloclists(64));
  int first=glsw_alloclists(63); assert(first==1 && !glsw_alloclists(1));
  glsw_deletelist(2); glsw_deletelist(3); assert(glsw_alloclists(2)==2);
  glsw_calllist(-1); glsw_calllist(64); glsw_deletelist(999);
  glsw_genlist(1); glsw_begin(4);
  glsw_vertex(-0.8,-0.8,0); glsw_vertex(0.8,-0.8,0); glsw_vertex(0,0.8,0);
  glsw_end(); glsw_endlist(); glsw_calllist(1);
  drawn=0;
  for(size_t i=0;i<128u*64;i++)if(glsw_pixels()[i])drawn=1;
  assert(drawn);
  for(int i=1;i<64;i++)glsw_deletelist(i);
  return 0;
}
