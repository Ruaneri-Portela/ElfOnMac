# MachOnMac (MOM)

[English](MOM.md) · **Português (BR)** · [Documentação](README.pt-BR.md)

O MachOnMac é a personalidade de compatibilidade Mach-O/Darwin. Seu núcleo
independente de kernel é a shared library `libmom.dylib` (incubada em
`src/lib/mom/`) e o executável `mom` é um launcher separado. O MOM carrega
imagens Mach-O e as executa em um motor de execução fornecido pelo
MacRuntimeCore. Hosts ARM64 podem executar instruções convidadas x86_64 e i386
pelo backend opcional FEXCore-Darwin. Um build x86_64 do MOM pode executar
instruções convidadas x86_64 nativamente, inclusive quando o próprio processo
MOM roda sob Rosetta em Apple Silicon. Unicorn é opcional em hosts ARM64 e x86-64 para i386 e execução PPC32/PPC64 experimental. O caminho Rosetta/Unicorn continua disponível. Veja [Motores](ENGINES.pt-BR.md).

## Escopo implementado e evidências históricas

Novos caminhos PPC são estáticos e sem validação macOS; resultados de aplicativos abaixo descrevem i386, não PPC. A [matriz de motores](ENGINES.pt-BR.md) é a referência de CPU/backend.

| Área | Estado |
| --- | --- |
| Parsing Mach-O thin | 32 e 64 bits, little-endian Intel/ARM e big-endian PPC, com checagem de limites e overflow |
| Binários universais | `FAT_MAGIC` e `FAT_MAGIC_64`, seleção de slice por tipo de CPU |
| Load commands | Segmentos/seções, dylibs, dylinker, `LC_MAIN`, `LC_UNIXTHREAD` (x86-64, i386, ARM64, PPC32/PPC64), `LC_BUILD_VERSION` |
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
| Execução x86-64/i386 | ARM64 com FEX: `/usr/bin/true`, `/bin/echo` com shim de libSystem e convidados i386 `LC_UNIXTHREAD` e `LC_MAIN` numa janela compartilhada de 4 GiB. A ponte i386 de frameworks/libc tem suporte parcial a Cocoa. |
| dyld, dylibs, libSystem | Múltiplas dylibs do convidado, rebases i386 de 32 bits, ponteiros indiretos de símbolos, resolução tardia parcial, aliases `$UNIX2003` e chained fixups x86-64 (`PTR_64`/`PTR_64_OFFSET`). Um shim x86-64 cobre imports comuns; a libSystem completa não está disponível. |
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

`--engine auto` é o padrão; FEX é o caminho Intel no host ARM64 e Unicorn para PPC ou i386 no host Intel. Em Apple Silicon, `--engine rosetta` prefere um
slice x86_64 e o executa com `/usr/bin/arch -x86_64`. Para um slice i386, o
MOM inicia o `mom-x86_64` do mesmo diretório sob Rosetta. Defina
`MOM_X86_64_PATH` para usar outro caminho. Compile esse auxiliar com
`-DMOM_UNICORN_ROOT=/caminho/do/unicorn-x86_64` (headers e biblioteca do Unicorn 2).
Coloque `--` antes do destino para repassar os argumentos seguintes ao convidado.

```sh
./build/mom run --engine rosetta --cpu x86_64 /Applications/IntelApp.app
./build/mom run --engine rosetta --cpu i386 -- /Applications/Legacy.app
./build/mom run --engine fex --cpu i386 -- \
  "$HOME/Library/Application Support/Steam/steamapps/common/Portal" \
  -novid -windowed -nobreakpad -nominidumps -nojoy
```

Para jogos Source com o launcher `hl2_osx` na biblioteca padrão da Steam, o
MOM aceita o diretório do jogo. Seleciona `-game portal`, `-game hl2` ou `-game tf`
se `-game` ainda não estiver presente. Com o Steam aberto, o MOM usa chamadas
selecionadas do SDK Steamworks nativo do jogo, assinado pela Valve. Tanto
com FEX quanto com o MOM x86_64 sob Rosetta, o Portal criou uma janela SDL
e um contexto OpenGL, trocou buffers, carregou `server.dylib`, chegou a
`Spawn Server: testchmb_a_00` e `Game started` e respondeu a `getpos`.
As amostras do buffer gráfico mudaram após o carregamento do mapa. Nos dois
motores, o jogador se moveu com o comando de console `+forward` e o jogo
encerrou normalmente com `quit`. Isso não comprova
resposta ao teclado físico, renderização do menu nem correção visual.
As definições de partículas DMX carregam, mas alguns materiais de depuração
e de pupila ainda relatam shaders desconhecidos, e chamadas posteriores de
inicialização da API da Steam podem falhar.

A ponte i386 procura fontes do Source em `hl2`, `platform` e `hl2_complete`
e as registra via CoreText apenas no processo atual. Para a versão
identificada da fábrica de fontes i386 do Source, o MOM redireciona a cópia
em memória ao CoreText para calcular métricas e desenhar caracteres,
incluindo a GorDIN carregada da instalação do Half-Life 2. O áudio fica
ativo salvo com `-nosound`: os buffers PCM tocam via AudioQueue, e as
notificações de conclusão executam na thread principal do convidado,
consultadas a partir de `mach_absolute_time`. Amostras não silenciosas e
caracteres desenhados foram verificados no Portal e no Half-Life 2 via FEX.

Com o Steam aberto, execute um teste manual de integração por vez:

```sh
python3 tests/mom_portal_smoke.py --engine fex --audio
python3 tests/mom_portal_smoke.py --engine rosetta --audio --timeout 900
```

O teste solicita o primeiro mapa, aguarda a abertura, compara `getpos`
antes e depois de `+forward` e solicita `quit`. Exige encerramento normal
e, com `--audio`, caracteres desenhados, reprodução PCM não silenciosa e
zero erros de definição de partículas. `MOM_GL_TRACE_FRAMES=1`
com `MRC_LOG_LEVEL=debug` amostra 16 pixels antes de cada troca de buffers
SDL. As leituras extras da GPU servem apenas para diagnóstico.

### Ponte i386

A ponte reserva um heap de 2256 MiB no convidado, com até 1280 MiB adicionais
sob demanda se a faixa inferior estiver livre. Ela representa objetos, arquivos
e contextos gráficos do host com handles de 32 bits. Suporta chamadas de libc,
AppKit e CoreFoundation, imports legados `$UNIX2003`, retornos de ponto flutuante
via x87 e resultados de 64 bits em `edx:eax`. As pthreads do convidado cooperam
em uma CPU. O suporte a mensagens Objective-C, callbacks e funções variádicas
é parcial. Tabelas de salto legadas `__IMPORT` preenchidas com `0xf4` são
sintetizadas como saltos diretos na carga; imports de stub não resolvidos
caem para um thunk determinístico de `noErr` (registrado como
`lazy fallback`), e a ligação lazy também consulta a tabela da ponte.
RIPEMD160 é delegado à libcrypto do host. O suporte a Carbon/HIToolbox/AGL
é mínimo (janelas SDL, eventos traduzidos, contextos AGL via SDL-GL).
`./build/mom run --engine fex --cpu i386 -- "$HOME/Downloads/Halo.app"`
executa os 36 inicializadores legados de `__mod_init_func` e chega à
licença. O MOM lê o recurso `TEXT` original do resource fork ou do arquivo
AppleDouble e envia a escolha do usuário ao jogo. `MOM_SDL_CONSOLE=1`
recusa o diálogo. O Halo 2.0.0 verifica o CD físico; montar o DMG do
instalador não atende a essa verificação. Com a atualização Universal
2.0.4 US da MacSoft, o comando
`./build/mom run --engine fex --cpu i386 -- "$HOME/Downloads/Halo 2.0.4.app"`
abre o jogo. Na primeira execução, digite a chave da edição Mac no campo
nativo. O MOM aceita as configurações gráficas padrão. A lista de modos do
Carbon oferece 16 modos (640x480 até 2560x1440 a 60 Hz), então resolução e
taxa de atualização no Video Setup listam valores reais e a escolha vale:
o jogo renderiza num alvo fora da tela no tamanho em pixels escolhido e o
MOM o escala para a janela, cabendo inteiro mesmo acima da tela; no Retina
a janela usa pontos dentro da área útil, renderizando em pixels cheios.
Comece em tela cheia com `MOM_FULLSCREEN=1`, alterne com F11 e limite os
quadros com `MOM_FPS=<n>` (o limite Framerate do jogo também vai para o
intervalo de troca do GL). Com FEX, foram
testados a criação de perfil, o menu principal e a movimentação na sala de
criogenia de The Pillar of Autumn (`a10.map`). Use as setas e Return ou
Enter para selecionar as opções. Olhe ao redor com o mouse, pressione E
quando o jogo pedir para sair da cápsula e use WASD para andar. Alguns
personagens aparecem escuros demais. Os perfis ficam em `~/Documents/Halo/i386/savegames`.
A ponte do Sound Manager mistura PCM de 16 bits via SDL e executa os
callbacks na CPU convidada. Os vídeos QuickTime estão indisponíveis.

Para testar a entrada, `MOM_CARBON_KEYS=120:88:5` pressiona o scancode SDL
88 por cinco trocas de buffer a partir da troca 120. `MOM_CARBON_MOUSE=950:10:0:65`
adiciona um deslocamento relativo de (+10, 0) por 65 trocas. Ambos aceitam
sequências separadas por vírgulas. Com `MOM_GL_TRACE_FRAMES=1`, a opção
`MOM_GL_CAPTURE_BMP=/tmp/mom.bmp` substitui a captura a cada 60 quadros.
Os testes usam o perfil ativo e podem alterar o progresso salvo.

Em ARM64, o CMake ativa a ponte SDL2 quando encontra os headers e a biblioteca.
Com o `sdl2-compat` do Homebrew, também é preciso instalar SDL3: o build copia
`libSDL3.dylib` para junto da SDL2 porque a biblioteca de compatibilidade a abre
na inicialização. Mantenha as duas bibliotecas juntas ao mover o build.
Para testes automáticos, `MOM_SDL_CONSOLE=1` imprime os diálogos SDL em
stderr e retorna erro de diálogo em vez de esperar um clique.

Para compilar o caminho Rosetta, aponte `MOM_UNICORN_ROOT` para um SDK
Unicorn 2 x86_64 com `include/unicorn/unicorn.h` e `lib/libunicorn.a` ou a
dylib correspondente. A Rosetta traduz o processo x86_64 do MOM. O Unicorn
executa as instruções i386 usando a memória e os serviços Darwin do MOM.

```sh
cmake -S . -B build-mom-x86_64 -DCMAKE_OSX_ARCHITECTURES=x86_64 \
  -DMOM_UNICORN_ROOT=/caminho/do/unicorn-x86_64
cmake --build build-mom-x86_64 --target mom_cli
export MOM_X86_64_PATH="$PWD/build-mom-x86_64/mom"
./build/mom run --engine rosetta --cpu i386 -- /Applications/Legacy.app
arch -x86_64 ./build-mom-x86_64/mom run --cpu x86_64 <x86_64-macho>
```

O build x86_64 continua executando convidados x86_64 sem Unicorn. Para gráficos
i386 sob Rosetta, passe também `-DMOM_SDL2_LIBRARY=/caminho/x86_64/libSDL2.dylib`
e `-DMOM_SDL2_INCLUDE=/caminho/include/SDL2`. A biblioteca do host precisa
conter uma fatia x86_64.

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
git clone https://github.com/momo5502/FEX.git /caminho/FEX
git -C /caminho/FEX checkout 47f0d1e7895f64eb30137b4016a0507775448f78
git -C /caminho/FEX apply "$PWD/patches/fex-darwin-jit-rollover.patch"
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

Nessa revisão do FEX, um escopo interno de escrita termina quando o cache JIT
cresce. O patch restaura a escrita para a cópia do bloco até o fim do escopo
externo. Sem ele, o Portal falha no FEXCore ao carregar `server.dylib`.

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
  suportam rebases de 32 bits e binding de indirect symbols. Alguns imports
  não resolvidos de dylibs i386 são adiados até o primeiro uso. Ainda faltam
  um shim i386 de libSystem e a libSystem real.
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

Consulte [Aplicativos no MOM](MOM_APPS.pt-BR.md) para resultados, configuração e testes por aplicativo.

| Projeto | Relevância e limite |
| --- | --- |
| [32Silicon](https://github.com/JacksonDam/32Silicon/tree/71eb56bd7112f1667dd49b9bf41bebb669963a55) | Compatibilidade de janela, fontes e shaders do Source. O mapeamento de shaders do TF2 adapta `src/fixes/source_shaders.c` sob a [licença MIT](licenses/32Silicon.md). |
| [mac32](https://github.com/Shagulka/mac32/tree/759b2c9c15f975f70b0388a74119ecee43547973) | GPL-3.0 ou posterior. Apenas referência para versões, escalonamento de threads e comparação de compatibilidade. Os resultados dele não são testes do MOM. |
| [Unicorn](https://www.unicorn-engine.org/) | Motor opcional i386 e PPC32/PPC64 experimental nos dois hosts; Rosetta opcional. |
| [elftrans](https://github.com/PureDarwin/PureDarwin/tree/main/src/Tools/elftrans) | Referência para usar FEXCore com convidados Linux x86-64 e manter a tradução das syscalls Linux no embedder. Não fornece a ABI Darwin de aplicativos necessária ao MOM. |
| [elfuse](https://github.com/sysprog21/elfuse) e [alvm](https://github.com/mathetake/alvm) | Referências de runtime para convidados Linux: elfuse combina Hypervisor.framework, Rosetta e tratamento de syscalls Linux em user-space; alvm é um experimento menor de ARM64/HVF. Nenhum implementa compatibilidade com apps macOS. |
| [daisy](https://github.com/nullmoth/daisy) | Referência de conversão e reempacotamento de aplicativos legados, não de emulação interativa de CPU nem substituto para o runtime Darwin do MOM. |

## Testes

```sh
ctest --test-dir build -R 'mom_' --output-on-failure
```

Defina `MOM_X86_64_PATH` no ambiente ao configurar o CMake para registrar o teste opcional
`mom_exec_i386_app_rosetta`. Ele executa o mesmo `.app` i386 de
`mom_exec_i386_app_fex`; o fixture verifica a passagem de argumentos, chama
`write` importado e retorna de `LC_MAIN`.
`mom_exec_i386_frameworks` verifica via FEX os globais importados, cópias de
strings, geometria AppKit e sincronização Objective-C.
`mom_exec_i386_bridge` executa outro fixture i386 pelo FEX cobrindo libc da
ponte, heap, ambiente/errno/tempo, handles CF e consultas de dicionário,
retornos x87 de math double/float, helpers de divisão 64 bits, atômicos,
scheduling, sysctl, mkdir e operações de FILE, além de rejeição de tokens de
handle forjados, liberados e desalinhados. Também verifica pthreads cooperativas
e valores locais de cada thread, truncamento de `snprintf`, comparador de
`qsort` no convidado, `setjmp`/`longjmp`, contextos CGL inválidos, conversões
C++ entre classes base públicas e privadas em i386 e destrutores na saída.
Com `MOM_X86_64_PATH` configurado, os testes de frameworks e da ponte
também rodam sob Rosetta com Unicorn.
Se todos os motores configurados tiverem SDL2, passe `-DMOM_TEST_SDL2=ON`
ao CMake para testar um evento de teclado com `SDL_PushEvent` e `SDL_PollEvent`
sem abrir janela. O teste verifica o tamanho do evento i386 e a rejeição de
eventos do convidado que carregariam ponteiros do host.
`mom_exec_i386_jit_rollover` executa 300 mil saltos indiretos para testar o
crescimento do cache de código do FEX sem exigir a instalação de um jogo.
`mom_exec_i386_dlclose` verifica que o último fechamento explícito de um
plug-in sem referências fixas executa seus destrutores C++ uma única vez.
O MOM mantém o mapeamento residente; reabrir uma imagem já finalizada não
recria seu estado inicial.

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
