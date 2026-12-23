#ifndef ELFONMAC_OPENGL_H
#define ELFONMAC_OPENGL_H

#include <stdint.h>

/* Numero da syscall usada pelo shim GL do convidado para chamar o modulo
 * OpenGL do host. */
#define ELF_GL_SYSCALL 0x1000

typedef struct {
  uint32_t op;      /* codigo da operacao (enum abaixo) */
  uint32_t n;       /* quantidade de doubles usados */
  double d[12];     /* argumentos de ponto flutuante */
  int64_t i[8];     /* argumentos inteiros / ponteiros */
} elf_gl_call_t;

enum {
  GL_OP_CLEAR = 1, GL_OP_VIEWPORT, GL_OP_MATRIXMODE, GL_OP_LOADIDENTITY,
  GL_OP_PUSHMATRIX, GL_OP_POPMATRIX, GL_OP_ROTATEF, GL_OP_TRANSLATEF,
  GL_OP_TRANSLATED, GL_OP_FRUSTUM, GL_OP_BEGIN, GL_OP_END, GL_OP_VERTEX3F,
  GL_OP_NORMAL3F, GL_OP_COLOR3F, GL_OP_SHADMODEL, GL_OP_GENLISTS,
  GL_OP_NEWLIST, GL_OP_ENDLIST, GL_OP_CALLLIST, GL_OP_DELETELISTS,
  GL_OP_ENABLE, GL_OP_DISABLE, GL_OP_LIGHTFV, GL_OP_MATERIALFV,
  GL_OP_GETSTRING, GL_OP_DRAWBUFFER, GL_OP_FLUSH, GL_OP_GETINTEGERV,
  GL_OP_MAKECURRENT, GL_OP_SWAPBUFFERS,
  /* Fixed-function surface used by GL 1.x apps (Irrlicht/luanti). */
  GL_OP_LOADMATRIXF, GL_OP_MULTMATRIXF, GL_OP_CLEARCOLOR, GL_OP_CLEARDEPTH,
  GL_OP_CLEARSTENCIL, GL_OP_COLOR4UB, GL_OP_RECTF, GL_OP_FRONTFACE, GL_OP_HINT,
  GL_OP_ALPHAFUNC, GL_OP_FOGF, GL_OP_FOGFV, GL_OP_FOGI, GL_OP_TEXENVF,
  GL_OP_TEXENVI, GL_OP_TEXPARAMETERF, GL_OP_TEXPARAMETERI, GL_OP_PIXELSTOREI,
  GL_OP_GETERROR, GL_OP_GETFLOATV, GL_OP_LINEWIDTH, GL_OP_POINTSIZE,
  GL_OP_POLYGONMODE, GL_OP_POLYGONOFFSET, GL_OP_SCISSOR, GL_OP_READPIXELS,
  GL_OP_DRAWARRAYS, GL_OP_DRAWELEMENTS, GL_OP_VERTEXPOINTER, GL_OP_COLORPOINTER,
  GL_OP_NORMALPOINTER, GL_OP_TEXCOORDPOINTER, GL_OP_ENABLECLIENTSTATE,
  GL_OP_DISABLECLIENTSTATE, GL_OP_COPYTEXSUBIMAGE2D,
  /* GL 1.1 surface used by Irrlicht (luanti). */
  GL_OP_COLOR4F, GL_OP_COLOR3FV, GL_OP_COLOR4FV, GL_OP_VERTEX2F, GL_OP_VERTEX3FV,
  GL_OP_NORMAL3FV, GL_OP_TEXCOORD2F, GL_OP_TEXCOORD2FV, GL_OP_MATERIALF,
  GL_OP_LIGHTF, GL_OP_LIGHTMODELFV, GL_OP_COLORMATERIAL, GL_OP_GENTEXTURES,
  GL_OP_BINDTEXTURE, GL_OP_DELETETEXTURES, GL_OP_TEXIMAGE2D, GL_OP_TEXSUBIMAGE2D,
  GL_OP_COMPRESSEDTEXSUBIMAGE2D, GL_OP_COMPRESSEDTEXIMAGE2D, GL_OP_GENERATEMIPMAP,
  GL_OP_TEXPARAMETERFV, GL_OP_TEXPARAMETERIV, GL_OP_BLENDFUNC, GL_OP_DEPTHFUNC,
  GL_OP_DEPTHMASK, GL_OP_CULLFACE, GL_OP_STENCILFUNC, GL_OP_STENCILOP,
  GL_OP_STENCILMASK, GL_OP_COLORMASK, GL_OP_FINISH, GL_OP_READBUFFER,
  GL_OP_PUSHATTRIB, GL_OP_POPATTRIB, GL_OP_MULTMATRIXD, GL_OP_LOADMATRIXD,
  GL_OP_ORTHO,
  /* Appended: more GL 1.x entry points AssaultCube/Irrlicht import. */
  GL_OP_SCALEF, GL_OP_COLOR3D, GL_OP_COLOR3UB, GL_OP_COLOR4UBV,
  GL_OP_GETTEXIMAGE, GL_OP_TEXCOORD2I, GL_OP_TEXENVFV, GL_OP_VERTEX2D,
  /* Universal forwarding: i[0] points to a saved register block
   * (x0-x7, d0-d7, lr, name). The host resolves and calls the entry point.
   * Fixed values to stay clear of the appended per-function ops. */
  GL_OP_GENERIC = 250,
  /* i[0]=name, i[1]=shim trampoline; returns an executable stub address. */
  GL_OP_GENERIC_STUB = 251,
  /* Core-profile CGL context used by the EGL shim. */
  GL_OP_CREATE_CONTEXT = 252,
  GL_OP_EGL_MAKECURRENT = 253,
  GL_OP_EGL_SWAP = 254,
  GL_OP_GLX_CURRENT = 255,
  GL_OP_GLX_BIND = 256,
  /* Bind an eom_egl_image (from the EGL DMA-BUF import) to a texture. */
  GL_OP_EGL_IMAGE_TEXTURE = 257,
  /* Apply the EGL swap interval to the active backend (GLX or CGL). */
  GL_OP_EGL_SWAP_INTERVAL = 258,
  /* Age of the EGL back buffer (EGL_KHR_buffer_age). */
  GL_OP_EGL_BUFFER_AGE = 259,
  /* Per-EGL-context host state: create (handle, share) / destroy (handle). */
  GL_OP_EGL_CREATE_CONTEXT = 260,
  GL_OP_EGL_DESTROY_CONTEXT = 261,
  /* Read the current EGL drawable into guest memory: i[0]=dst, i[1]=w,
   * i[2]=h. Used by the Wayland presenter (wl_shm). */
  GL_OP_EGL_READ_PIXELS = 262,
  /* Legacy fixed-function entry points linked directly by Irrlicht. */
  GL_OP_TEXGENI = 263,
  GL_OP_LIGHTMODELI = 264,
  GL_OP_CLIPPLANE = 265
};

/* Inicializa o modulo (contexto OpenGL + conexao X11). */
void elf_gl_init(void);
/* 1 depois que este processo criou um contexto CGL (fork+exec deixa de ser
 * seguro a partir daí). */
int eom_host_gl_active(void);
/* Dispatch de uma chamada GL. Retorna valor inteiro quando aplicavel. */
int64_t elf_gl_dispatch(elf_gl_call_t *c);

#endif
