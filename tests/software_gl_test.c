#include <assert.h>
#include <stdint.h>

extern void glsw_init(int width, int height);
extern void glsw_clear(void);
extern void glsw_begin(int mode);
extern void glsw_end(void);
extern void glsw_color(double red, double green, double blue);
extern void glsw_vertex(double x, double y, double z);
extern void glsw_genlist(int id);
extern void glsw_endlist(void);
extern void glsw_calllist(int id);
extern void glsw_deletelist(int id);
extern uint32_t *glsw_pixels(void);
extern int glsw_width(void);
extern int glsw_height(void);

int main(void) {
  glsw_init(32, 32);
  glsw_color(1.0, 0.0, 0.0);
  glsw_begin(4); /* GL_TRIANGLES */
  glsw_vertex(-0.8, -0.8, 0.0);
  glsw_vertex(0.8, -0.8, 0.0);
  glsw_vertex(0.0, 0.8, 0.0);
  glsw_end();

  assert(glsw_width() == 32 && glsw_height() == 32);
  assert(glsw_pixels()[16 * 32 + 16] != 0);

  glsw_clear();
  assert(glsw_pixels()[16 * 32 + 16] == 0);
  glsw_init(0, 32);
  glsw_init(16385, 16385);
  assert(glsw_width() == 32 && glsw_height() == 32);
  glsw_init(16, 16);
  assert(glsw_width() == 16 && glsw_height() == 16);

  glsw_genlist(1);
  glsw_begin(4);
  glsw_vertex(-0.8, -0.8, 0.0);
  glsw_vertex(0.8, -0.8, 0.0);
  glsw_vertex(0.0, 0.8, 0.0);
  glsw_end();
  glsw_endlist();
  glsw_calllist(1);
  assert(glsw_pixels()[8 * 16 + 8] != 0);

  glsw_clear();
  glsw_genlist(64);
  glsw_begin(4);
  glsw_vertex(-0.8, -0.8, 0.0);
  glsw_vertex(0.8, -0.8, 0.0);
  glsw_vertex(0.0, 0.8, 0.0);
  glsw_end();
  glsw_endlist();
  glsw_calllist(64);
  glsw_deletelist(-1);
  glsw_deletelist(64);
  assert(glsw_pixels()[8 * 16 + 8] == 0);
  return 0;
}
