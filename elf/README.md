# Carregamento ELF (estático e dinâmico)

Esta pasta concentra o código relacionado a **abrir binários ELF**, sejam
executáveis estáticos ou dinâmicos.

## `dynload.c` / `dynload.h`

Loader dinâmico mínimo usado para carregar os **módulos shim** do ElfOnMac:

- lê `PT_DYNAMIC` e `DT_NEEDED` do convidado;
- carrega cada `.so` da pasta apontada por `ELFONMAC_LIB_PATH`
  (padrão: `/tmp/elfonmac_lib`);
- mapeia `PT_LOAD` de `ET_DYN`, aplica relocações `R_X86_64_RELATIVE`,
  `GLOB_DAT`, `JUMP_SLOT` e `R_X86_64_64`;
- `elf_dyn_resolve()` é o **conector de linkagem**: quando o convidado pede um
  símbolo (por exemplo `glClear` ou `XOpenDisplay`), ele é resolvido para a
  implementação no módulo correspondente;
- chama `arch_patch_module()` para transformar os `syscall` dos módulos em
  trampolines JIT (os shims usam syscalls do Linux).

### Módulos (`../modules/`)

| Arquivo | Biblioteca | Função |
|---|---|---|
| `modules/x11shim.c` | `libX11.so.6` | Xlib mínima sobre protocolo X11 cru |
| `modules/glshim.c` | `libGL.so.1` | GL/GLX → módulo OpenGL do host (`opengl.c`) |

OOpenGL do host fica em `../opengl.c` e usa o OpenGL.framework do macOS
(contexto CGL) com apresentação via `XPutImage` no XQuartz.

## Fluxo

```
main.c  → lê ELF, mapeia PT_LOAD, aplica bias
        → elf/dynload.c carrega libGL.so.1 e libX11.so.6 (DT_NEEDED)
        → conector resolve símbolos GL/X para os shims
        → syscall 0x1000 encaminha GL ao módulo OpenGL do host
        → arch_enter() entra no entry point
```

Build dos módulos: `sh modules/build.sh`.
