# Arquitetura dos fontes

[English](README.md) · **Português (BR)**

A árvore é dividida entre a biblioteca de emulação e a entrada do executável:

| Diretório | Responsabilidade |
| --- | --- |
| `bin/` | Entrada do executável (`main.c` só encaminha para a API pública `eom_main`) |
| `lib/` | Todo o resto, compilado como `ElfOnMacCore` |
| `lib/core/` | Loader ELF, linkagem dinâmica, relocações, stack, JIT, trampolins e reescrita ASM (`../engine/native/arm64`, `../engine/native/amd64`) |
| `lib/engine/` | Engines de execução nativas: JIT ARM64/x86-64 e o runner HVF experimental |
| `lib/bind/` | Pontes ABI de bibliotecas Linux, libc substituta, shims X11/GL e gráficos do host |
| `lib/syscall/` | Tradução compartilhada de syscalls Linux para Darwin |
| `lib/fs/` | Filesystem virtual, resolução de caminhos e flags de descritores |
| `lib/net/` | Netlink e auxiliares de rede |
| `lib/sys/` | Memória, limites de recursos e serviços Mach |
| `lib/proc/` | Credenciais, processos, threads e futex |

Headers compartilhados ficam em `../include/`; a API pública do launcher (`eom_main`) é declarada em `../include/elfonmac.h`. Os privados ficam junto da implementação. Use nomes descritivos em inglês no padrão `snake_case`. Preserve símbolos ABI e SONAMEs.

Use `.clang-format` e `.editorconfig` da raiz. Formate os arquivos C alterados ou trechos selecionados; evite misturar reformatação ampla com mudanças funcionais. Não reformate indiscriminadamente definições ELF importadas ou assembly. `lib/syscall/linux_dispatch.c` e `lib/fs/virtual_fs.c` ainda são unidades extensas: extraia os subsistemas incrementalmente, com testes e preservação do estado compartilhado. Esta organização não implica substituição completa do kernel Linux ou ld.so; o loader dinâmico existente fica em `lib/core/elf/`.
