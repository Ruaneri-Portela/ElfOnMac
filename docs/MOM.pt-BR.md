# MachOnMac (MOM)

[English](MOM.md) · **Português (BR)** · [Documentação](README.pt-BR.md)

O MachOnMac é a personalidade de compatibilidade com o macOS Intel. Seu núcleo
independente de kernel é a shared library `libmom.dylib` (incubada em
`src/lib/mom/`) e o executável `mom` é um launcher separado. O MOM carrega
imagens Mach-O e as executa em um motor de execução fornecido pelo
MacRuntimeCore. Hosts ARM64 podem executar instruções convidadas x86_64 e i386
pelo backend opcional FEXCore-Darwin. Um build x86_64 do MOM pode executar
instruções convidadas x86_64 nativamente, inclusive quando o próprio processo
MOM roda sob Rosetta em Apple Silicon. No Apple Silicon, o launcher também
pode rodar apps i386 pelo runtime separado mac32 sob Rosetta.

## O que funciona hoje

| Área | Estado |
| --- | --- |
| Parsing Mach-O thin | 32 e 64 bits, little endian, com checagem de limites e overflow |
| Binários universais | `FAT_MAGIC` e `FAT_MAGIC_64`, seleção de slice por tipo de CPU |
| Load commands | Segmentos/seções, dylibs, dylinker, `LC_MAIN`, `LC_UNIXTHREAD` (x86-64, i386, ARM64), `LC_BUILD_VERSION` |
| Mapeamento da imagem | Reserva da imagem inteira, cópia dos segmentos, proteção unida por página host |
| Execução | ARM64 nativo; x86_64/i386 via FEXCore-Darwin opcional em ARM64; x86_64 nativo em hosts x86_64, inclusive um processo MOM sob Rosetta. Isso não implica suporte completo a apps |
| Stack do convidado | Stack dedicada de 1 MiB com layout inicial Darwin e handoff em assembly |
| Tabela de fds do convidado | Posse de descritores host, menor fd guest livre, dup/dup2, flags, stdio |
| Dispatch de syscalls BSD | `read`, `write`, `open`, `close`, `lseek`, `access`, `mkdir`, `unlink`, `chdir`, `rmdir`, `getpid`, `getppid`, `getuid`, `geteuid`, `sysctl` (`HW_MACHINE` e `KERN_USRSTACK64` são virtualizados; os demais MIBs consultam o host), `exit`; syscalls sem suporte falham com `ENOSYS` |
| Portas e mensagens Mach | Namespace virtual de portas com direitos contados (send/receive/send-once/dead name), pool limitado de mensagens, traps de porta (-16..-32) e `mach_msg` não bloqueante; portas Mach do host nunca são expostas |
| Ponte de syscalls | Sites ARM64 `svc #0x80` são reescritos para `BRK`; o handler de SIGTRAP despacha e restaura a convenção de carry do BSD |
| Motores de execução | ABI `mrc/engine.h`: o motor nativo executa imagens da mesma ISA; o motor `fex-darwin` carrega `libmomfex.dylib` em runtime, que liga o FEXCore-Darwin |
| ABI do backend FEX | `include/mom/fex_backend.h`: contrato versionado com callbacks de memória e syscall do convidado; adaptador real quando `MOM_FEXCORE_ROOT` é configurado, coberto por mock nos demais casos. Em ARM64, habilita o caminho AVX/AVX2 traduzido pelo FEX (incluindo operações YMM divididas sem SVE256), coberto pelo fixture x86-64 |
| TLS do convidado | Bloco FS por thread com alocador bump; shims carregados recebem descritores TLV alocados, dados iniciais de `__thread_data` e thunk resolvido para `__tls_get_addr`. O bootstrap TLV da própria libSystem ainda está incompleto |
| Ambiente dyld | `dyld_all_image_infos` (versão 18) publicado para todas as imagens mapeadas do cache, com tabela de imagens e base do shared cache |
| Execução x86-64/i386 | Em ARM64 com FEX: x86-64 freestanding/folhas sem imports (`/usr/bin/true`), `/bin/echo` com shim libSystem e convidados i386 com `LC_UNIXTHREAD` ou `LC_MAIN`, com imports numa janela compartilhada de 4 GiB. Ainda faltam dyld/libSystem completos e Cocoa i386 no FEX. Apple Silicon com mac32: apps i386 suportados por esse runtime |
| dyld, dylibs, libSystem | dyld mínimo: carrega múltiplas dylibs guest, suporta rebases i386 de 32 bits e indirect symbol pointers numa janela guest compartilhada, redireciona imports legados `$UNIX2003` para exports sem sufixo quando existem, e percorre chained fixups x86-64 (`PTR_64`/`PTR_64_OFFSET`); um shim freestanding de libSystem x86-64 cobre imports comuns. libSystem real, shims i386 do sistema e lazy binding não implementados |
| Commpage | Layout da página de dados x86-64 (assinatura, versão 14, CPU/memória/tamanho de página, base de tempo monotônica) implementado e testado; o endereço ABI `0x7fffffe00000` é reservado pelo macOS arm64, então o MOM mapeia uma janela em endereço alto e reescreve referências absolutas do convidado para ela (verificado com fixture). Bootstrap da libSystem real não implementado |
| dyld shared cache | Endereçamento somente-leitura do cache x86_64 da Rosetta (arquivo principal + subcaches, tabela de imagens, leitura entre mapeamentos). Um processo MOM x86_64 sob Rosetta reutiliza o cache já mapeado pelo sistema. Extração de imagens e carregamento da libSystem real não implementados |
| Proteção de página host | Proteção guest de 4 KiB rastreada por página host de 16 KiB; conflitos RWX são mapeados executáveis e temporariamente graváveis durante o binding |

## Uso

```sh
./build/mom inspect /usr/bin/true          # resumo de um Mach-O real
./build/mom inspect --cpu i386 <file>      # escolhe um slice universal
./build/mom run --dry-run <file>           # mapeia, mostra entry/engine
./build/mom run <macho-freestanding>       # executa em host de ISA compatível
./build/mom run --cpu i386 /Applications/Example.app
./build/mom run --engine rosetta /Applications/IntelApp.app
```

`--engine fex` é o padrão. Em Apple Silicon, `--engine rosetta` prefere um
slice x86_64 e o executa com `/usr/bin/arch -x86_64`. Para um slice i386, o
MOM usa o loader e a ponte de frameworks do [mac32](https://github.com/Shagulka/mac32),
cujo motor x86_64 roda sob Rosetta. Se o comando não estiver em `PATH` ou
em `/Applications/Mac32.app`, aponte `MOM_MAC32` para a CLI do mac32.
Coloque `--` antes do destino para repassar os argumentos seguintes ao convidado.

```sh
./build/mom run --engine rosetta --cpu x86_64 /Applications/IntelApp.app
./build/mom run --engine rosetta --cpu i386 -- /Applications/Legacy.app
./build/mom run --engine rosetta --cpu i386 -- \
  "$HOME/Library/Application Support/Steam/steamapps/common/Portal"
```

Para jogos Source com o launcher `hl2_osx` na biblioteca padrão da Steam, o
MOM aceita o diretório do jogo. O mac32 usa o cliente Steam em execução.
Portal ainda não roda via FEX: o carregamento de `launcher.dylib` continua
falhando em imports do SDL2 como `_NSApp`, `_objc_msgSend` e `_pthread_create`.
A ponte i386 do FEX cobre algumas constantes de AppKit e CoreFoundation,
consultas básicas de strings e tipos CF, `NSPointInRect` e sincronização
Objective-C para as constantes da ponte. Objetos do host usam referências do
convidado; envio geral de mensagens e callbacks ainda não são suportados.

Um build x86_64 do MOM também pode rodar sob o Rosetta:

```sh
cmake -S . -B build-mom-x86_64 -DCMAKE_OSX_ARCHITECTURES=x86_64
cmake --build build-mom-x86_64 --target mom_cli
arch -x86_64 ./build-mom-x86_64/mom run --cpu x86_64 <x86_64-macho>
```

Esse é um processo MOM x86_64 separado, não FEX dentro do processo ARM64.
Isso não habilita execução i386.

`inspect` e o loader não precisam de motor de execução. `run` executa imagens
freestanding, executáveis dinâmicos sem imports e, quando `MOM_LIBSYSTEM_SHIM`
aponta para uma dylib guest de libSystem, binários Intel ligados dinamicamente
como `/bin/echo` (ARM64 nativo, x86-64 pelo FEXCore-Darwin). Imagens com imports
fora da ponte integrada precisam de um shim guest ou shared cache compatível.
Para um caminho `.app`, o MOM lê `Contents/Info.plist` e executa
`CFBundleExecutable`; isso resolve apenas o ponto de entrada do bundle e ainda
não fornece dyld, busca de
frameworks ou runtime de aplicativos Cocoa no FEX. A entrada i386 via FEX
aceita tanto a pilha Darwin de `LC_UNIXTHREAD` quanto `LC_MAIN` via cdecl.

Para entradas FEX do convidado, `MOM_GUEST_ENV` adiciona variáveis separadas
por ponto e vírgula; cada item usa o formato usual `NOME=valor`:

```sh
MOM_GUEST_ENV='LANG=C;FEATURE_FLAG=1' ./build/mom run --engine fex <macho>
```

## Compilando o backend FEXCore-Darwin

O FEX é um projeto MIT separado e não é vendorizado aqui. Seu adaptador MOM
destina-se a hosts ARM64. Com um checkout FEX-Darwin e sua árvore de build:

```sh
git clone --depth 1 https://github.com/momo5502/FEX.git /caminho/FEX
git -C /caminho/FEX submodule update --init --depth 1
cmake -S /caminho/FEX -B /caminho/FEX-build -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DBUILD_FEXCONFIG=OFF -DBUILD_THUNKS=OFF -DBUILD_FEX_LINUX_TESTS=OFF \
  -DBUILD_TESTING=OFF -DENABLE_OFFLINE_TELEMETRY=OFF \
  -DCMAKE_DISABLE_FIND_PACKAGE_fmt=ON \
  -DENABLE_FEX_ALLOCATOR=OFF -DENABLE_JEMALLOC_GLIBC_ALLOC=OFF
cmake --build /caminho/FEX-build --target FEXCore_shared

cmake -S . -B build \
  -DMOM_FEXCORE_ROOT=/caminho/FEX \
  -DMOM_FEXCORE_BUILD=/caminho/FEX-build
cmake --build build --target momfex mom_cli
```

## Notas de projeto

- O loader achata a imagem em uma reserva que cobre todo o intervalo de
  endereços guest. Em hosts de 16 KiB, segmentos guest de 4 KiB que
  compartilham uma página host recebem a união das proteções em vez de um
  segmento ganhar silenciosamente.
- O espaço de endereçamento é mapeado de forma identidade no processo, em um
  slide escolhido para evitar a imagem do host, o cache compartilhado do dyld e
  as bibliotecas.
- As ABIs de motor e de personalidade são separadas. O adaptador FEX opcional
  executa código convidado x86_64/i386 em ARM64, enquanto o motor nativo trata
  imagens da mesma ISA; nenhum dos caminhos fornece ainda toda a ABI gráfica
  do macOS.
- O dyld atual carrega dylibs guest e faz binding dos indirect symbol
  pointers e dos chained fixups da imagem principal (`DYLD_CHAINED_PTR_64` e
  `DYLD_CHAINED_PTR_64_OFFSET`, import formats 1-3, símbolos não comprimidos).
  Imagens i386 agora compartilham a janela guest principal de 4 GiB e
  suportam rebases de 32 bits e binding de indirect symbols. Lazy binding,
  um shim i386 de libSystem e a libSystem real ainda faltam.
- A página de dados do commpage é montada com os offsets reais do XNU, mas o
  endereço ABI x86-64 fica numa região reservada pelo macOS arm64; neste host
  ela só é testável em um endereço alternativo.
- A personalidade Darwin agora é um dispatcher real: fds do convidado são
  virtualizados, chamadas BSD são traduzidas com semântica de errno/carry e
  Mach traps passam por uma tabela nomeada. Operações sem suporte retornam
  erro; nada é encaminhado cegamente ao host.
- A ponte de syscalls reescreve instruções do convidado e trata o trap síncrono
  em uma stack de sinal alternativa. É um primeiro mecanismo, não uma
  fronteira endurecida: o convidado ainda compartilha o espaço de endereçamento.
- A personalidade Darwin ainda precisa de dyld/libSystem, commpage e
  compatibilidade de ABI de pthread/sinais, além de um namespace de portas
  multi-thread, antes de rodar aplicações macOS Intel reais.
- O FEXCore-Darwin vem do fork `momo5502/FEX` (MIT) e é compilado como
  `libFEXCore.dylib`; `libmomfex.dylib` é o nosso adaptador que exporta a ABI
  `mom_fex_*`. Configure com
  `-DMOM_FEXCORE_ROOT=<fonte FEX> -DMOM_FEXCORE_BUILD=<build FEX>`.
  O alocador JIT, o tratamento de x18, o adaptador de sinais e o TSO/atomics
  ficam nesse fork, não no MOM.
- Aviso conhecido do FEX-Darwin em hosts de 16 KiB: `Failed to mprotect last
  page of code buffer`. A execução não é afetada, mas a página de guarda do JIT
  deve ser corrigida no upstream.

## Referências externas

| Projeto | Relevância e limite |
| --- | --- |
| [mac32](https://github.com/Shagulka/mac32) | Loader i386 e ponte de frameworks externos usados por `mom run --engine rosetta` em Apple Silicon. |
| [elftrans](https://github.com/PureDarwin/PureDarwin/tree/main/src/Tools/elftrans) | Referência para usar FEXCore com convidados Linux x86-64 e manter a tradução das syscalls Linux no embedder. Não fornece a ABI Darwin de aplicativos necessária ao MOM. |
| [elfuse](https://github.com/sysprog21/elfuse) e [alvm](https://github.com/mathetake/alvm) | Referências de runtime para convidados Linux: elfuse combina Hypervisor.framework, Rosetta e tratamento de syscalls Linux em user-space; alvm é um experimento menor de ARM64/HVF. Nenhum implementa compatibilidade com apps macOS. |
| [daisy](https://github.com/nullmoth/daisy) | Referência de conversão e reempacotamento de aplicativos legados, não de emulação interativa de CPU nem substituto para o runtime Darwin do MOM. |

## Testes

```sh
ctest --test-dir build -R 'mom_' --output-on-failure
```

Defina `MOM_MAC32` ao configurar o CMake para registrar o teste opcional
`mom_exec_i386_app_rosetta`. Ele executa o mesmo `.app` i386 de
`mom_exec_i386_app_fex`; o fixture verifica a passagem de argumentos, chama
`write` importado e retorna de `LC_MAIN`.
`mom_exec_i386_frameworks` verifica via FEX os globais importados, cópias de
strings, geometria AppKit e sincronização Objective-C.

- `mom_macho_regression`: faz parsing do próprio binário de teste, de um
  wrapper universal sintético, de um slice exigido inexistente e de entradas
  malformadas.
- `mom_process_regression`: mapeia um Mach-O real e confere entry e engine.
- `mom_fd_table_regression`: posse de fds guest, dup/dup2, flags e stdio.
- `mom_darwin_regression`: tradução de read/write/erros BSD, normalização de
  classes x86-64, tabela de Mach traps, exit e nomes.
- `mom_mach_regression`: direitos de porta, filas limitadas, send/receive,
  mensagens grandes demais e movimentação de receive right.
- `mom_engine_regression`: capacidades do motor nativo e o slot FEX explícito.
- `mom_fex_backend_regression`: carrega um `libFEXCore.dylib` mock, confere a
  ABI versionada e exercita memória e syscalls do convidado pelo motor FEX;
  também confere o caminho `unsupported` quando não há backend.
- `mom_exec_x86_64`: compila um Mach-O x86-64 freestanding e executa pelo
  FEXCore-Darwin (registrado apenas quando o adaptador FEX é compilado);
  confere a saída (`MOM-X86`).
- `mom_exec_true`: executa o `/usr/bin/true` Intel real pelo loader, FEX e
  personalidade Darwin; registrado quando o adaptador FEX é compilado.
- `mom_exec_shim`: resolve um símbolo importado do shim freestanding de
  libSystem e executa o fixture x86-64 (`SHIM-OK`).
- `mom_exec_echo`: executa o `/bin/echo hello-from-mom` Intel real pelo loader,
  dyld mínimo, shim e FEX.
- `mom_exec_i386`: compila e executa pelo FEX um Mach-O i386 freestanding que
  chama uma função importada entre imagens na janela guest compartilhada de
  4 GiB; não é um teste de app completo.
- `mom_i386_shared_window_regression`: verifica placement de imagem auxiliar
  i386, detecção de colisões por página, rebase de 32 bits e binding de símbolo
  importado.
- `mom_exec_x86_64_native`: em um build host x86_64, executa nativamente um
  fixture x86-64 focado em syscalls; no Apple Silicon o processo MOM pode
  rodar sob Rosetta. Não cobre TLS guest nem frameworks dinâmicos.
- `mom_exec_true_native`: em um build host x86_64, executa o `/usr/bin/true`
  real do host pelo MOM.
- `mom_exec_hello`: compila um Mach-O ARM64 freestanding que exercita open,
  close, um double close que deve falhar, Mach traps, write e exit pela
  personalidade, e confere a saída (`MOM-OK`).
- `mom_exec_hello_app`: executa o fixture ARM64 em um bundle `.app` mínimo,
  verificando a resolução de `CFBundleExecutable` pela CLI; não é um teste de
  aplicativo gráfico.
