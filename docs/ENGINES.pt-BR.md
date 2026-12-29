# Motores de execução e suporte a arquiteturas

[English](ENGINES.md) · **Português (BR)** · [Documentação](README.pt-BR.md)

Matriz canônica de seleção de motores do ElfOnMac (EOM) e MachOnMac (MOM). A [Compatibilidade](COMPATIBILITY.pt-BR.md) detalha a ABI. Executar instruções da CPU não significa suportar as bibliotecas, gráficos, threads e serviços de um aplicativo.

## Matriz host/convidado

| Runtime | Convidado | Host macOS ARM64 | Host macOS x86-64 | Evidência |
| --- | --- | --- | --- | --- |
| EOM | Linux AArch64 ELF64 | Nativo; HVF experimental | — | Existente, parcial |
| EOM | Linux x86-64 ELF64 | FEX; Rosetta opcional | Nativo | Existente, parcial |
| EOM | Linux i386 ELF32 | Unicorn ou FEX | Unicorn | Unicorn PIE/PT_INTERP; FEX estático; validação pendente |
| EOM | Linux PPC32 ELF32 BE | Unicorn | Unicorn | PIE/PT_INTERP; validação pendente |
| EOM | Linux PPC64 ELF64 BE | Unicorn | Unicorn | PIE/PT_INTERP limitado; validação pendente |
| MOM | ARM64 Mach-O | Nativo | — | Existente, parcial |
| MOM | x86-64 Mach-O | FEX ou Rosetta | Nativo | Existente, parcial |
| MOM | i386 Mach-O | FEX ou Unicorn | Unicorn | FEX e Rosetta/Unicorn demonstrados historicamente; novos testes |
| MOM | PPC32 Mach-O BE | Unicorn | Unicorn | Novo caminho estático; validação pendente |
| MOM | PPC64 Mach-O BE | Unicorn | Unicorn | Novo caminho estático limitado; validação pendente |

FEXCore-Darwin é exclusivo do host ARM64. Unicorn usa um SDK correspondente à arquitetura de cada host e não depende do Rosetta. No MOM, o modo automático preserva o FEX para i386 em ARM64 e seleciona Unicorn para PPC ou i386 em x86-64. No EOM, o caminho traduzido requer seleção explícita de backend.

## Compilação

Instale as dependências descritas em [Uso](USAGE.pt-BR.md) e Unicorn 2 (com targets X86 e PPC). Em cada host macOS correspondente:

```sh
brew install cmake capstone libx11 xorgproto unicorn
arch=$(uname -m)
uc=$(brew --prefix unicorn)
cmake -S . -B "build-$arch" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES="$arch" \
  -DMOM_UNICORN_ROOT="$uc" -DEOM_UNICORN_ROOT="$uc"
cmake --build "build-$arch" --parallel 4
```

Para cross-compilar, utilize SDK e dependências do target. Compile ARM64 e x86-64 separadamente. No ARM64, configure opcionalmente os adaptadores FEX:

```sh
cmake -S . -B build-arm64 \
  -DMOM_FEXCORE_ROOT=/caminho/FEX-darwin \
  -DMOM_FEXCORE_BUILD=/caminho/FEX-build
cmake --build build-arm64 --parallel 4
```

A configuração compila adaptadores de EOM e MOM quando seus targets existem. A ABI do adaptador EOM FEX passou para versão 4; recompile o adaptador antigo.

## Execução

```sh
build-arm64/eom --backend fex ./linux-x86_64.elf
build-arm64/eom --backend fex ./linux-i386-static.elf
build-arm64/eom --backend unicorn ./linux-i386-static.elf
build-arm64/eom --backend unicorn ./linux-ppc-static.elf
build-arm64/eom --backend unicorn ./linux-ppc64-static.elf
build-arm64/mom run --engine fex --cpu x86_64 ./intel64
build-arm64/mom run --engine fex --cpu i386 ./legacy32
build-arm64/mom run --engine unicorn --cpu i386 ./legacy32
build-arm64/mom run --engine unicorn --cpu ppc ./powerpc-static
build-arm64/mom run --engine unicorn --cpu ppc64 ./powerpc64-static
```

No Intel utilize `build-x86_64`, sem os comandos FEX. Inspecione Mach-O com `mom inspect --cpu ppc` ou `--cpu ppc64`, incluindo imagens universais. A seleção automática de slice Mach-O prioriza x86-64, ISA host, i386, PPC64, PPC32 e então a primeira slice.

## Pipeline

**EOM ELF64 existente:** CLI/root/binds → loader do executável e interpretador → inicialização Linux da stack/auxv/TLS → motor nativo ou FEX → dispatch Linux → serviços Darwin. HVF possui runner de vCPU próprio.

**EOM traduzido experimental:** classe e endianness ELF → validação de headers e segmentos PT_LOAD → janela rebaseada → cópia dos segmentos e BSS zerada → stack na largura e endianness do guest → Unicorn i386/PPC ou FEX i386 → syscalls Linux por registradores → retorno ou exit. Unicorn também mapeia o interpretador do rootfs e páginas privadas de arquivos; libc dinâmica completa, VFS normal do EOM, threading e gráficos seguem incompletos. FEX i386 permanece estático.

**MOM:** escolha de slice Mach-O → load commands e entry → espaço de endereços → personalidade Darwin e imports quando suportados → motor nativo, FEX ou Unicorn → syscalls e frameworks → exit. PPC utiliza parsing big-endian, LC_UNIXTHREAD, loop Unicorn conforme largura e retorno de syscall Darwin PPC conforme o PC. Os bridges i386 existentes não são automaticamente bridges PPC.

## Limitações e testes

- PPC é inicialmente estático/freestanding: sem dyld completo, relocations, Mach IPC, libSystem, Cocoa/Carbon, signals e TLS.
- PPC64 usa janela limitada de 32 GiB, com stack reservada, não endereçamento virtual de 64 bits arbitrário. EOM aceita PPC64 big-endian; descritores ELFv1 são preliminares, entry estático ELFv2 é alvo do smoke.
- EOM i386/PPC possui bootstrap PIE/interpretador limitado, rootfs somente leitura e codecs de estruturas Linux selecionados; libc real, binds, VFS completo, threads e Steam seguem pendentes.
- O header do Unicorn marca PPC64 como não suportado, embora exista implementação no 2.1.4. É necessário passar testes de execução antes de declarar validação.
- Resultados históricos de jogos i386 do MOM não validam frameworks do Unicorn nativo ARM64.
- FEX não está disponível em hosts x86-64. Nenhum caminho é sandbox.

```sh
ctest --test-dir "build-$(uname -m)" -R 'mom_ppc|mom_unicorn|eom_unicorn|eom_fex_i386|mom_engine|mom_fex_backend' --output-on-failure
```

Fixtures geram Mach-O e ELF sem SDK legado, verificam saída e exit, ramificações de sucesso/erro PPC Darwin e endereços PPC64 acima de 4 GiB. O workflow macOS configura Unicorn nas duas arquiteturas. Testes FEX dependem da compilação do adaptador. Testes adicionados não equivalem a resultados; não há nova validação nativa macOS registrada aqui. Veja [Testes](TESTING.pt-BR.md).

### Núcleo compartilhado

EOM estático e MOM Unicorn utilizam `mrc_initial_stack_build` para vetores de 32/64 bits e endianness do guest. EOM inclui auxv básico (AT_PHDR quando disponível, AT_PAGESZ, AT_ENTRY, IDs e AT_RANDOM), `readv/writev` stdio com conversão de iovec, uname virtual, relógios e IDs. Estes são subconjuntos experimentais, não uma ABI libc completa.

### Evolução da VM e ABI legada

O Unicorn estático do EOM oferece `brk`, `mmap/mmap2` anônimo privado, `mprotect`, `munmap` dentro da área de mmap e `MAP_FIXED_NOREPLACE`. Limite agregado de 256 MiB para heap/mmap, reserva de endereço limitada e até 256 intervalos coalescidos. Memória remapeada é zerada; as permissões de 4 KiB são aplicadas pelo Unicorn, independentemente das páginas host. Mudanças de mapeamento acontecem fora do loop ativo do emulador. FEX i386 ainda não suporta alterações de VM (brk apenas retorna o atual); invalidação de código e integração de memória FEX são pendências.

Ambos executores traduzidos EOM possuem tabela privada de até 64 descritores; com root explícito, arquivos regulares e diretórios podem ser abertos para leitura, além do stdio herdado. VFS mutável geral ainda não existe.

MOM i386 aceita um subconjunto de traps BSD legados com argumentos na pilha e syscall indireta, preservando a ABI de registradores dos traps classificados e privados existentes; lseek converte off_t de 64 bits. PPC aplica permissões derivadas de segmentos por página guest, em vez da união de páginas host. Mach IPC, linking dinâmico PPC, sysenter e traps i386 com estruturas complexas continuam incompletos.

### Bootstrap dinâmico traduzido (experimental)

`eom --backend unicorn --root /caminho/rootfs /bin/app` mapeia ET_EXEC/ET_DYN e o PT_INTERP da mesma ISA, sem fallback a um interpretador host. O interpretador recebe a pilha Linux com AT_BASE, AT_PHDR, AT_ENTRY e AT_EXECFN; o linker guest aplica suas próprias relocations. PPC64 ELFv1 usa descritor e TOC rebaseados; ELFv2 recebe r12. O rootfs é somente leitura, com open/openat, stat/stat64/statx, pread64, readlink, access e fcntl selecionados. mmap privado respaldado por arquivo é uma cópia de páginas; o EOF é zerado, não há SIGBUS além do EOF nem MAP_SHARED/writeback. MAP_FIXED só substitui regiões do próprio mmap, nunca o programa, interpretador, heap ou stack. TLS i386 Unicorn oferece três slots de descritor GDT e set/get_thread_area; threads e futex completos não foram implementados. FEX i386 continua restrito a ELF estático e sem alterações de VM. MOM PPC encaminha apenas traps Mach históricos de identidade (-26 a -29); chamadas VM identity-mapped são rejeitadas nos guests rebaseados enquanto não houver alocador compatível.

As fixtures sintéticas de bootstrap i386/PPC32/PPC64 verificam AT_BASE/AT_ENTRY, symlink absoluto do rootfs, openat, stat, mmap de arquivo, saída e falha sem interpretador; i386 verifica GS/TLS. Testes de parsing/serialização/GDT passaram isoladamente em Linux com ASan/UBSan. Execução Unicorn/FEX e build macOS não foram realizados neste ambiente. Isso não demonstra execução de glibc, musl ou aplicativos dinâmicos reais.
