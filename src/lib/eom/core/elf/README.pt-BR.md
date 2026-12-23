# Carregamento ELF (estático e dinâmico)

[English](README.md)

Esta pasta concentra o código relacionado a **abrir binários ELF**, sejam
executáveis estáticos ou dinâmicos. O loader principal fica em
`../loader.c`; esta pasta contém as peças de carregamento dinâmico.

## `dynamic_loader.c` / `dynload.h`

Loader dinâmico mínimo usado para carregar os **módulos shim** do
ElfOnMac dentro de um convidado:

- lê `PT_DYNAMIC` e `DT_NEEDED` do convidado;
- carrega cada `.so` da pasta apontada por `ELFONMAC_LIB_PATH`
  (padrão: `modules/gpu` ao lado do launcher);
- mapeia `PT_LOAD` de `ET_DYN`, aplica relocações `R_X86_64_RELATIVE`,
  `GLOB_DAT`, `JUMP_SLOT` e `R_X86_64_64`;
- `elf_dyn_resolve()` é o **conector de linkagem**: quando o convidado
  pede um símbolo (por exemplo `glClear` ou `XOpenDisplay`), ele é
  resolvido para a implementação no módulo correspondente;
- chama `arch_patch_module()` para transformar os `syscall` dos módulos
  em trampolines JIT (os shims usam syscalls do Linux).

### Módulos (`../../bind/`)

| Arquivo | Biblioteca | Função |
|---|---|---|
| `src/lib/eom/bind/x11_shim.c` | `libX11.so.6` | Xlib mínima sobre protocolo X11 cru |
| `src/lib/eom/bind/gl_shim.c` | `libGL.so.1` | GL/GLX → módulo OpenGL do host (`src/lib/eom/bind/graphics/opengl.c`) |

O OpenGL do host fica em `../../bind/graphics/opengl.c` e usa o OpenGL.framework do macOS
(contexto CGL) com apresentação via `XPutImage` no XQuartz; veja também o
rasterizador de software em `../../bind/graphics/software_renderer.c`.

## Fluxo

```
src/lib/eom/core/loader.c  → lê o ELF, mapeia PT_LOAD, aplica o bias
        → src/lib/eom/core/elf/dynamic_loader.c carrega libGL.so.1 e libX11.so.6 (DT_NEEDED)
        → o conector resolve símbolos GL/X para os shims
        → a syscall 0x1000 encaminha GL ao módulo OpenGL do host
        → arch_enter() entra no entry point do convidado
```

Build dos módulos: `cmake --build build --target modules`
(saída: `build/modules/{gpu,va,libc}`).

## Convidados estáticos

Convidados estaticamente linkados (o caso comum hoje — p. ex. os binários
BusyBox musl) não passam pelo `dynamic_loader.c`: `src/lib/eom/core/loader.c` mapeia seus segmentos
`PT_LOAD`, aplica relocações, faz patch dos pontos de syscall via
`arch_patch_segment()` e entra no convidado. Veja o checklist completo em
[`docs/PROCESS_STARTUP.pt-BR.md`](../../../../../docs/PROCESS_STARTUP.pt-BR.md).

O loader dos shims valida cabeçalhos ELF, limites dos segmentos, strings de
símbolos e tabelas de relocação, resolve entradas RELA regulares e PLT, rejeita
relocações não suportadas e restaura permissões de página após o patch.
Suporta apenas shims x86-64; o interpretador dinâmico do convidado ARM64 cuida
das próprias dependências. Shims sem seções e apenas com GNU hash não são
suportados por este loader mínimo.

O fallback de libc integrado fica em `libc_stub.c`, `libc_stub_link.c` e
`libc_stub_start.S`. É separado do loader dos shims X11/GL e selecionado
quando faltam arquivos do runtime Linux; veja os limites no README principal.
