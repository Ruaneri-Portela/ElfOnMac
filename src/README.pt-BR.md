# Arquitetura dos fontes

Os backends nativo, FEX e Unicorn são organizados por personalidade. Veja [Motores](../docs/ENGINES.pt-BR.md) para a matriz e [Arquitetura](../docs/ARCHITECTURE.pt-BR.md) para o pipeline. `lib/eom/engine/unicorn_guest.c` implementa o runner ELF estático experimental; `lib/mom/unicorn_ppc.c` e `lib/mom/rosetta_i386.c` implementam os caminhos Unicorn do MOM.

[English](README.md) · **Português (BR)**

A árvore é dividida em três bibliotecas e dois launchers:

| Diretório | Responsabilidade |
| --- | --- |
| `lib/mrc/` | MacRuntimeCore: plataforma compartilhada, diagnóstico, espaço de endereçamento guest, ABIs de motor e personalidade (shared library `libmrc.dylib`) |
| `lib/eom/` | Personalidade Linux do ElfOnMac (shared library `libeom.dylib`) |
| `lib/mom/` | Personalidade Darwin do MachOnMac (shared library `libmom.dylib`) |
| `bin/eom/main.c` | Launcher do ElfOnMac (`eom`) |
| `bin/mom/main.c` | Launcher do MachOnMac (`mom`) |
| `../include/mrc/`, `../include/eom/`, `../include/mom/` | Headers públicos das três bibliotecas |

Dentro de `lib/eom/`:

| Diretório | Responsabilidade |
| --- | --- |
| `core/` | Loader ELF, linkagem dinâmica, relocações, stack inicial, patch JIT e crash handler |
| `engine/` | Backends nativos ARM64/x86-64 e o runner HVF experimental |
| `bind/` | Pontes ABI de bibliotecas Linux, libc substituta, shims X11/GL e gráficos do host |
| `syscall/` | Tradução compartilhada de syscalls Linux para Darwin |
| `fs/` | Filesystem virtual, resolução de caminhos e flags de descritores |
| `net/` | Netlink e auxiliares de rede |
| `sys/` | Memória, limites de recursos e serviços Mach |
| `proc/` | Credenciais, processos, threads e futex |

Headers ficam somente em `../include/`: `include/mrc`, `include/eom` e
`include/mom`. `include/eom/bind/include` guarda os headers-sombra do convidado
(`GL/`, `X11/`, `unistd.h`, ...). A API do launcher (`eom_main`) é declarada em
`../include/eom/elfonmac.h`.

Módulos do convidado (`modules/gpu`, `modules/va`, `modules/libc`) são objetos
compartilhados separados, compilados a partir de `lib/eom/bind`; eles são
carregados pelo launcher do ElfOnMac, não ligados em `libeom`.

Nomes descritivos em inglês no padrão `snake_case` são obrigatórios para novos
arquivos do runtime. Preserve símbolos ABI e SONAMEs exportados.

Use `.clang-format` e `.editorconfig` da raiz. Formate os arquivos C alterados ou
trechos selecionados; evite misturar reformatação ampla com mudanças
funcionais. Não reformate indiscriminadamente definições ELF importadas ou
assembly. `lib/eom/syscall/linux_dispatch.c` e `lib/eom/fs/virtual_fs.c` ainda
são unidades extensas: extraia os subsistemas incrementalmente, com testes e
preservação do estado compartilhado. Esta organização não implica substituição
completa do kernel Linux ou ld.so; o loader dinâmico existente fica em
`lib/eom/core/elf/`.
