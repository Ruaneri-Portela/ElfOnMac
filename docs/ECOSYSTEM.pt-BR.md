# Ecossistema do runtime: MacRuntimeCore, EOM e MOM

[English](ECOSYSTEM.md) · **Português (BR)** · [Documentação](README.pt-BR.md)

O objetivo é um runtime de compatibilidade binária com múltiplas
personalidades de sistema operacional:

```text
MacRuntimeCore (mrc)      compartilhado: address space, threads, sinais, thunks, motores
        |
        +-- ElfOnMac (EOM)   personalidade Linux  -> ELF64 ARM64 / x86-64
        +-- MachOnMac (MOM)  personalidade Darwin -> Mach-O ARM64 / x86-64 / i386
        |
        +-- motores: ARM64 nativo, AMD64 nativo, FEX, Hypervisor.framework
        +-- hardware: OpenGL/Metal/OpenCL/IOSurface/VideoToolbox/CoreAudio
```

## Matriz-alvo de execução

| Runtime/build | Aplicativo convidado | Motor pretendido | Estado atual |
| --- | --- | --- | --- |
| EOM em macOS ARM64 | Linux AArch64 ELF64 | ARM64 nativo | Caminho nativo existente; compatibilidade ampla com aplicativos ainda é parcial |
| Build x86-64 do EOM no Apple Silicon | Linux x86-64 ELF64 | Rosetta do macOS para o processo EOM; convidado x86-64 nativo | Caminho existente; não é execução cross-ISA dentro do processo EOM ARM64 |
| Build ARM64 do EOM | Linux x86-64 ELF64 | FEX | Objetivo; FEX ainda não está integrado ao EOM |
| Build ARM64 do EOM | Linux i386 ELF32 | FEX | Objetivo; atualmente o EOM tem loader ELF64 e não tem ABI de syscall Linux de 32 bits |
| EOM em macOS Intel | Linux x86-64 ELF64 | AMD64 nativo | Caminho de build nativo existente |
| Build ARM64 do MOM | macOS ARM64 Mach-O | ARM64 nativo | Parcial |
| Build ARM64 do MOM | macOS x86-64/i386 Mach-O | FEXCore-Darwin | Fixtures freestanding e casos selecionados de shim x86-64 passam; ainda não é compatibilidade geral de aplicativos |

Rosetta para Linux executa binários Linux x86-64 dentro de uma VM Linux ARM;
não é o caminho em processo e sem VM do EOM. Portanto, o objetivo do EOM
ARM64 exige um motor FEX que encaminhe syscalls Linux, enquanto o build EOM
x86-64 separado continua sendo a alternativa via Rosetta. O MOM é compilado
para hosts ARM64 e usa FEXCore-Darwin para convidados Mach-O Intel.

## Onde os projetos estão hoje

| Projeto | Local | Artefatos | Estado |
| --- | --- | --- | --- |
| ElfOnMac (EOM) | `src/lib/eom/`, `src/bin/eom/`, `include/eom/` | `libeom.dylib` + launcher `eom` | Camada Linux madura; comportamento inalterado é a prioridade |
| MacRuntimeCore (MRC) | `src/lib/mrc/`, `include/mrc/`, `cmake/RuntimeCore.cmake` | `libmrc.dylib` | Runtime incubado com API pública em C |
| MachOnMac (MOM) | `src/lib/mom/`, `src/bin/mom/`, `include/mom/`, `cmake/MachOnMac.cmake` | `libmom.dylib` + launcher `mom` | Loader Mach-O e personalidade Darwin incubados |

Os três formam uma incubação em monorepo, não a divisão final de repositórios.
Cada projeto compila sua própria shared library e os launchers ficam separados
das bibliotecas. O MRC não depende de nenhuma das personalidades; EOM e MOM
consomem o MRC.

## Tracker de fases

O status é baseado em evidência. `PARCIAL` significa que existe uma fatia real
e testada; não significa que a fase terminou.

| Fase | Status | Evidência |
| --- | --- | --- |
| 0. Auditoria e baseline do EOM | PARCIAL | Build completo e `ctest`: 138 aprovados, 1 teste dependente do ambiente ignorado no ARM64 (2026-12-23); donos de módulos documentados em `ARCHITECTURE.md`; script de benchmark de startup adicionado |
| 1. MacRuntimeCore | PARCIAL | API C: status, log, plataforma, hardware, memória guest v0, interfaces de motor/personalidade; EOM consome o MRC para deadlines; regressões do MRC passam |
| 2. FEX-Darwin | PARCIAL | FEXCore-Darwin do fork `momo5502/FEX` compila como `libFEXCore.dylib`; `libmomfex.dylib` o adapta à ABI `mom_fex_*` e executa um Mach-O x86-64 freestanding |
| 3. Memória | PARCIAL | `mrc_guest_as`: páginas guest de 4 KiB sobre hosts de 16 KiB com proteção rastreada por página host e rejeição explícita de protect/unmap parciais inseguros; invalidação JIT e checagens por fault são o próximo passo |
| 4. FEX no EOM | NÃO INICIADA | O adaptador FEX do MOM despacha syscalls Darwin; o EOM precisa da própria ponte de syscalls Linux. x86-64 Linux é o primeiro alvo; i386 também exige loader ELF32 e ABI Linux de syscalls de 32 bits |
| 5. MOM AMD64 | PARCIAL | Execução FEX em host ARM64 de Mach-O x86-64 freestanding, seleção explícita de slice com `mom run --cpu x86_64` e alguns binários reais de linha de comando com shim mínimo de libSystem; dyld/libSystem geral e frameworks continuam incompletos |
| 6. MOM i386 | PARCIAL | Parsing Mach-O de 32 bits, decodificação de entry i386 via `LC_UNIXTHREAD` e execução i386 freestanding pela janela de rebase de 4 GiB; ABI i386 completa com dyld/libSystem ainda incompleta |
| 7. Dynamic linking | PARCIAL | dyld mínimo liga dylibs shim fornecidas explicitamente, resolve indirect symbol pointers e percorre fixups DYLD_CHAINED_PTR_64/64_OFFSET; descoberta geral de dependências, libSystem real e lazy binding faltam |
| 8. Frameworks | NÃO INICIADA | ABIs de personalidade existem; sem ponte Objective-C/CoreFoundation |
| 9. Hardware | NÃO INICIADA | Backends compartilhados ainda vivem apenas no código gráfico/áudio do EOM |
| 10. Legado | NÃO INICIADA | Sem perfis Carbon/QuickTime |
| 11. Estabilização | PARCIAL | Suíte de regressão verde; fuzzing, concorrência e benchmarks comparativos pendentes |

## Classificação de módulos (fase 0)

| Tipo | Módulos do EOM | Destino |
| --- | --- | --- |
| Runtime genérico | aritmética de deadline (`host_compat.c`), diagnóstico, sondas de plataforma/página | MRC |
| Adaptadores do host Darwin | diagnóstico libproc/Mach, pontes CoreFoundation/AppKit/IOKit, CHAOS | permanecem no EOM ou na camada de plataforma do MRC |
| Personalidade Linux | dispatch de syscall, VFS/rootfs guest, `/proc` `/sys`, cred/process/exec Linux | EOM |
| Motores de ISA | trampolines ARM64, emissor JIT AMD64 | implementações de motor no MRC |
| Shims para o convidado | ponte libc, shims X11/GL/Vulkan/OpenAL/VA | EOM (MOM precisa dos seus próprios shims Darwin) |
| Mach-O / Darwin | parser Mach-O e loader de imagem | MOM |

## Baseline de validação

```sh
cmake -S . -B build && cmake --build build -j4
ctest --test-dir build --output-on-failure          # 138 aprovados, 1 ignorado no ARM64
sh scripts/runtime_baseline.sh                       # sementes do runtime + smoke + tempos
```

Startup medido neste host Apple Silicon (melhor de 7, apenas ilustrativo):

| Comando | Tempo |
| --- | --- |
| `mom version` | ~2,4 ms |
| `mom run <Mach-O freestanding>` | ~2,9 ms |
| `eom busybox.elf true` | ~34,5 ms |

## Prioridades

1. Preservar o EOM: toda extração mantém a suíte completa de regressão verde.
2. Avançar proteção de memória guest e invalidação JIT no MRC sem alterar o
   comportamento estabelecido do EOM.
3. Expandir o dyld do MOM além de uma dylib e implementar as partes ausentes de
   libSystem e commpage; manter o suporte i386 explicitamente experimental.
4. Estabilizar as interfaces de motor/personalidade do MRC antes de mover os
   backends de gráficos e áudio do EOM para infraestrutura compartilhada.
5. Ampliar testes nativos, fuzzing, concorrência e desempenho comparativo para
   cada backend novo.
