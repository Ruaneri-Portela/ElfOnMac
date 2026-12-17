# Arquitetura dos fontes

[English](README.md) · **Português (BR)**

| Diretório | Responsabilidade |
| --- | --- |
| `core/` | Loader ELF, linkagem dinâmica, relocações, stack, JIT, trampolins e reescrita ASM (`arch/arm64`, `arch/amd64`) |
| `bind/` | Pontes ABI de bibliotecas Linux, libc substituta, shims X11/GL e gráficos do host |
| `syscall/` | Tradução compartilhada de syscalls Linux para Darwin |
| `fs/` | Filesystem virtual, resolução de caminhos e flags de descritores |
| `net/` | Netlink e auxiliares de rede |
| `sys/` | Memória, limites de recursos e serviços Mach |
| `proc/` | Credenciais, processos, threads e futex |

Headers compartilhados ficam em `../include/`; os privados, junto da implementação. Use nomes descritivos em inglês no padrão `snake_case`. Preserve símbolos ABI e SONAMEs.

Use `.clang-format` e `.editorconfig` da raiz. Formate os arquivos C alterados ou trechos selecionados; evite misturar reformatação ampla com mudanças funcionais. Não reformate indiscriminadamente definições ELF importadas ou assembly. `syscall/linux_dispatch.c` e `fs/virtual_fs.c` ainda são unidades extensas: extraia os subsistemas incrementalmente, com testes e preservação do estado compartilhado. Esta organização não implica substituição completa do kernel Linux ou ld.so; o loader dinâmico existente fica em `core/elf/`.
