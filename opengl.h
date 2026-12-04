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
  GL_OP_MAKECURRENT, GL_OP_SWAPBUFFERS
};

/* Inicializa o modulo (contexto OpenGL + conexao X11). */
void elf_gl_init(void);
/* Dispatch de uma chamada GL. Retorna valor inteiro quando aplicavel. */
int64_t elf_gl_dispatch(elf_gl_call_t *c);

#endif
