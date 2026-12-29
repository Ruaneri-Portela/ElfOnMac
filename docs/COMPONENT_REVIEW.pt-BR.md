# Revisão de componentes e prioridades de consolidação

[English](COMPONENT_REVIEW.md) · **Português (BR)** · [Motores](ENGINES.pt-BR.md)

Base: `5efbabad13cb6456eb4dd5ce0549832fa5d6e105`.

Inventário por subsistema, usando árvore de fontes, implementações representativas, definições de regressão e relatórios históricos. Não é auditoria exaustiva linha a linha nem validação integral de aplicações. A maturidade é relativa ao projeto.

| Subsistema | Maturidade relativa / evidência | Consolidação ou próximo critério |
| --- | --- | --- |
| MRC plataforma, status, logs, hardware | Interfaces compartilhadas e testes portáveis | Manter implementação única e ABI estável |
| MRC memória | Mapeamentos verificados e proteção por página host | Recorte/divisão/desmapeamento alinhados implementados; proteção software de 4 KiB em host de 16 KiB ainda pendente |
| Startup / loader ELF | ELF64 maduro relativamente; caminhos estáticos duplicados | Construtor de pilha compartilhado no MRC para largura e endianness do guest |
| EOM nativo ARM64/x64, x18 e JIT | Evidências históricas de execução | Preservar fast paths; validar TLS, threads, sinais e relocação de instruções |
| FEX | Tradução Intel no ARM64; evidências x64 EOM/MOM | Preservar x64; validar i386 Linux e contratos de memória/syscall |
| Unicorn | i386 MOM histórico sob Rosetta; PPC experimental | Compartilhar inicialização/ABI, validar ambos hosts e evoluir linking/serviços |
| HVF | Runner experimental ARM64, smokes históricos | Isolar caminho vCPU; testar fork, threads, rede e VM |
| EOM syscalls, VFS, root/binds, credenciais | Subconjunto amplo, fixtures históricas | Reaproveitar operações com tradução segura de estruturas; integrar rootfs/FD |
| EOM memória, threads, futex, sinais | Muitas regressões; integração incompleta | Preservar accounting e validar páginas mistas, espera entre processos |
| EOM rede | Evidências loopback e UNIX abstrato; netlink parcial | Reutilizar tradução/política após codecs de estruturas |
| EOM gráficos, apresentação, áudio, dispositivos | OpenGL/EGL, X11/Wayland, Vulkan, OpenCL, VAAPI, OpenAL, USB/HID/serial parciais | Preservar adaptadores host; thunks conforme largura/endianness; validar hardware |
| EOM linker dinâmico / libc | Relocação, GNU hash, RELR, TLS e IFUNC parciais | Reusar padrões de validação; relocations ELF32/PPC |
| MOM Mach-O e dyld | Loader e imports x86 existentes | Relocations PPC, dyld e startup de bibliotecas |
| MOM personalidade BSD/Mach | Descritores e portas virtuais; IPC parcial | Reaproveitar dispatch escalar/bytes; codecs de estruturas PPC |
| MOM bridges de frameworks | Evidência histórica Portal/Halo/HL2 i386; Cocoa/Carbon/SDL/OpenGL/áudio parciais | Preservar thunks; generalizar ABI PPC após linker e callbacks |
| CI e documentação | Regressões definidas, evidência histórica; nova validação nativa indisponível | Testar núcleo portável, ambos hosts macOS e FEX condicional |

## Melhorias desta revisão

- MRC: construtor compartilhado de pilha 32/64 bits LE/BE com validação de limites, alinhamento e callback de escrita.
- EOM estático Unicorn/FEX i386: inicialização comum e auxv básico Linux.
- EOM: readv/writev com tradução de iovec, uname virtual, relógios/tempo e IDs. Não equivale a filesystem geral nem libc dinâmica.
- MOM Unicorn i386/PPC32/PPC64: pilha compartilhada; FEX/Unicorn não anunciam invalidação de código enquanto for stub.
- Memória MRC: trim/split/desmapeamento de páginas host completas com metadados preservados; cortes de subpágina rejeitados.
- Regressões: pilha width/endian, memória split/proteção, fixtures writev e ambiente de teste FEX i386.

## Validação e ordem de trabalho

Cópias isoladas do teste de pilha e do algoritmo de unmap foram executadas localmente em Linux com ASan/UBSan. Quatro combinações de largura/endianness e dez casos de desmapeamento contíguo passaram. Isso não valida o build completo nem motores macOS. Executar CTest e a matriz nativa antes de declarar suporte.

1. Validar ABI comum nos dois hosts macOS.
2. Integrar memória, FD/VFS e codecs ABI dos guests EOM traduzidos com a personalidade existente.
3. Implementar linker dinâmico, relocations e TLS ELF32/PPC e Mach-O PPC.
4. Conectar bridges existentes de rede, threads, gráficos e frameworks com thunks validados.
5. Testar aplicações reais e desempenho, depois atualizar evidências.

Preservar fast paths nativos e comportamento histórico de aplicativos. Não declarar sandbox, paridade total ou desempenho medido sem evidência.

## Consolidação subsequente dos executores

- EOM estático Unicorn: mapa compartilhado de intervalos, VM anônima, brk, permissões guest, remoção/remapeamento verificados, posse de descritores e syscalls escalares adicionais. FEX estático compartilha descritores, mas não VM dinâmica.
- MOM: decodificação de pilha BSD i386 no Unicorn e FEX (convenções privadas/classificadas preservadas); permissões PPC guest independentes da união de páginas host.
- Testes isolados portáveis do mapa de intervalos e do decoder de pilha i386 passaram com ASan/UBSan em Linux. As fixtures VM e Mach-O foram geradas; a execução i386 nativa Linux no ambiente de desenvolvimento foi bloqueada por `Exec format error`. Resultados CTest integrados macOS/FEX/Unicorn seguem pendentes. Sem alegações de desempenho ou ABI completa.

## Evolução do bootstrap dinâmico traduzido

Parser ELF/PIE compartilhado, seleção PT_INTERP do rootfs e auxv, resolução de caminhos somente leitura, serialização stat do guest, mapeamento privado de arquivos, TLS GDT i386 e traps Mach de identidade PPC. FEX i386 permanece estático; libc dinâmica completa, alterações VM/invalidação, threads e Mach IPC pendentes. Três testes C portáveis passaram em Linux com ASan/UBSan (parser ELF, formatos stat e codificação de descritores TLS). As fixtures sintéticas das três ISAs foram geradas; headers ELF/program headers e bytes de instrução foram conferidos contra objetos Clang; a execução no macOS segue sem validação. O container não possui SDK Unicorn nem toolchain macOS.
