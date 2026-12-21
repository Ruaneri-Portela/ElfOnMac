# Interoperabilidade de GPU e apresentação X11

Status: as partes implementadas estão listadas por item. Nada aqui é
considerado verificado sem medição na máquina descrita abaixo.
Interoperabilidade experimental fica atrás de sondagens de capacidade e não é
habilitada por padrão.

Documento complementar: o roteiro de X11 de baixa latência e o guia de
interoperabilidade de GPU que motivaram este trabalho. Este arquivo registra o
que o checkout realmente faz agora.

## 1. Ambiente das medições

| Item | Valor |
|---|---|
| Host | MacBook Pro, Apple M4 Pro, macOS 27.3 (26C62), arm64 |
| Servidor X | XQuartz 2.9.0_beta1, X.Org 26.0.99, instalação oficial em `/opt/X11` |
| Vulkan | vulkan-loader 1.4.363 (Homebrew); MoltenVK 1.4.2 (API 1.2.357 no dispositivo) e KosmicKrisp do SDK da LunarG (API 1.4.370 no dispositivo) |
| Rootfs convidado | `assets/eom-alpine` (AArch64 musl), glxgears/glxinfo do Mesa demos |
| Binário de teste | `build/ElfOnMac`, Release |

A instalação do XQuartz nunca foi modificada. O ElfOnMac carrega apenas
bibliotecas cliente (`libGL.1.dylib`, `libX11.6.dylib`).

Não testado: hosts x86-64 Intel e execuções x86-64/Rosetta (não havia esse
hardware). O código novo é C portátil e código da arquitetura do host; um teste
bem-sucedido em ARM64 não prova paridade AMD64.

## 2. O que está implementado

### 2.1 Registro de capacidades (`src/lib/bind/graphics/gpu_caps.{c,h}`)

Um registro por processo daquilo que foi realmente sondado (X11, MIT-SHM e
ShmCompletion, GLX direto/hardware, IOSurface, Metal, Vulkan Metal objects) e da
política de backend vinda do ambiente. `EOM_GPU_REPORT=1` imprime uma linha
estruturada; cada campo é preenchido pelo módulo que fez a sondagem, então "no"
significa "não sondado" ou "sondado e indisponível" conforme a origem
documentada de cada campo.

### 2.2 Presenter X11 compartilhado (`src/lib/bind/graphics/x11_present.c`)

O presenter usado pelos bridges OpenGL, Vulkan e OpenCL:

- cache por janela de GC, visual, profundidade, XImage e geometria;
- anel limitado de 2-3 imagens MIT-SHM, estados `FREE -> IN_FLIGHT -> FREE`,
  guiados por ShmCompletion quando o servidor envia o evento;
- se o servidor nunca envia ShmCompletion, a primeira volta do anel faz
  `XSync` (o servidor já consumiu todos os segmentos) e reutiliza os slots;
  isso aparece nas métricas como `completion=0`;
- fallback para `XImage` reutilizável + `XPutImage` quando o attach MIT-SHM
  falha;
- métricas opt-in (`EOM_PRESENT_METRICS=1`): frames, transporte, esperas do
  anel, tempo de conversão/enfileiramento, megabytes de pixels e suporte a
  completion.

MIT-SHM tira o payload de pixels do fluxo de requisições X11. Ele não remove o
readback da GPU, a conversão de formato nem as cópias internas do XQuartz.

### 2.2.1 Medição MIT-SHM vs XPutImage

`glxgears` via ElfOnMac, 300x300, 10 s por execução, mesma máquina, em sequência:

| Transporte | Frames | CPU (user+sys) | Enfileirar ms/frame | MB de pixels |
|---|---:|---:|---:|---:|
| `EOM_PRESENT=xputimage` | 17.700 | 3,90 s | 0,22 | 6.077 |
| `EOM_PRESENT=auto` (MIT-SHM) | 18.900 | 3,84 s | 0,00 | 6.489 |

A carga não tem pacing, então a diferença de frames não é uma alegação de
latência. As medições diretas são: o payload de pixels sai do fluxo de
requisições X11 e o custo de enfileiramento por frame cai de 0,22 ms para abaixo
da resolução do timer. XPutImage copia o frame inteiro para o buffer de saída da
Xlib; XShmPutImage apenas enfileira uma requisição.

### 2.3 Backend GLX nativo (`src/lib/bind/graphics/glx_backend.{c,h}`)

- Carrega o `libGL.1.dylib` oficial do XQuartz (override explícito por
  `EOM_GLX_LIBRARY`) e resolve entry points GLX com
  `dlsym`/`glXGetProcAddressARB`.
- Abre uma conexão GLX dedicada com o `libX11.6.dylib` do XQuartz, porque o
  estado da extensão GLX vive na imagem da Xlib à qual o libGL foi ligado.
- Casa um FBConfig com o visual do drawable, cria contextos legados ou core
  (4.1 e depois 3.2), mantém um contexto por drawable e troca o drawable
  diretamente.
- `EOM_GLX_NATIVE=auto|0|1` (`EOM_PRESENT=glx` força). Só é tentado como parte
  do caminho de hardware (`EOM_GL_HARDWARE`, definido por `--gpu`) ou quando
  pedido explicitamente.
- A apresentação usa `gl_dispatch_aliases.h`: cada entry point GL usado por
  `opengl.c` é um ponteiro atualizado na troca de contexto, porque
  OpenGL.framework e o libGL do XQuartz não compartilham dispatch para um
  contexto GLX (medido, ver 3.1).

### 2.4 Sondagens de interoperabilidade IOSurface

Sondagens somente no host em `tests/` (ver seção 4) validam, quando o host
suporta:

- IOSurface -> textura GLX via `CGLTexImageIOSurface2D`, amostrada pela GPU e
  verificada com `glReadPixels`;
- Metal -> IOSurface -> GL e GL -> IOSurface -> Metal nas duas direções;
- `VkImage` do MoltenVK importada de uma IOSurface (`VK_EXT_metal_objects`),
  escrita pela GPU Vulkan e verificada via Metal;
- importação dos planos NV12 de um `CVPixelBuffer` no Metal e conversão
  YUV->RGB na GPU.

São sondagens de validação. Elas não tornam os caminhos correspondentes do lado
convidado recursos de produção.

## 3. Resultados verificados

### 3.1 GLX e dispatch

Sondagem standalone no host (XQuartz oficial, Apple M4 Pro):

```text
B1 direct=1 vendor=Apple renderer=Apple M4 Pro version=2.1 Metal - 91.7
glx ext=1 query=1 version=1.4 fbconfigs=64
```

Com um contexto GLX corrente, os entry points do `OpenGL.framework` **não**
renderizam no drawable GLX (uma sondagem ligada só ao framework, resolvendo GLX
por `dlopen`, leu zeros após um clear). As mesmas chamadas resolvidas do
`libGL` devolveram os pixels corretos. É por isso que a tabela de aliases
existe.

### 3.2 IOSurface, Metal, Vulkan e NV12

| Sondagem | Resultado |
|---|---|
| B2 IOSurface -> textura GLX -> amostra na GPU | PASSA: `CGLTexImageIOSurface2D=0`, centro `255,0,255` (magenta) |
| B3a Metal escreve IOSurface, GL amostra | PASSA: centro `255,128,0` (laranja) |
| B3b GL renderiza em FBO IOSurface, Metal lê | PASSA: BGRA `0xff00ff00` (verde) |
| B4 MoltenVK importa IOSurface, clear na GPU, Metal lê | PASSA: `vkCreateImage=0`, centro BGRA `0xff00ff00` |
| B5 planos NV12 no GL (`plane=0/1`) | **FALHA**: `CGLTexImageIOSurface2D` devolve `kCGLBadValue` (10008) |
| B5 planos NV12 no Metal (texture cache) | PASSA: texturas Y/UV, conversão na GPU igual ao cinza esperado |
| B6 attach/put MIT-SHM | PASSA dentro do processo ElfOnMac (`completion=1`); uma sondagem standalone não recebeu completions, o que o presenter tolera |

### 3.2 Comparação dos drivers Vulkan

Os dois ICDs carregam pelo mesmo loader no processo ElfOnMac e completam um clear na GPU com readback verificado:

| Driver | API do dispositivo | Clear na GPU + readback | `VK_EXT_metal_objects` | Outras extensões de interop |
|---|---|---:|---|---|
| MoltenVK 1.4.2 | 1.2.357 | PASSA (`0xff00ff00`) | **sim** (rev 2) | `VK_EXT_external_memory_metal`, `VK_KHR_external_{memory,semaphore,fence}`, `VK_KHR_portability_subset` |
| KosmicKrisp (SDK LunarG) | 1.4.370 | PASSA (`0xff00ff00`) | não | `VK_EXT_external_memory_metal`, `VK_KHR_external_{memory,semaphore_fd,fence_fd}` |

Suporte de superfície medido (`VK_EXT_metal_surface`, uma `CAMetalLayer`, sem janela):

| Driver | `VK_EXT_metal_surface` | Superfície criada | Caps da superfície | Formatos |
|---|---:|---:|---|---:|
| MoltenVK | sim | sim | 2..3 imagens, 1x1..16384x16384 | 60 |
| KosmicKrisp | sim | sim | 3 imagens, extensão escolhida pelo app | 5 |

Consequência: a importação/exportação de IOSurface usada pelo caminho de interop é exclusiva do MoltenVK hoje. O KosmicKrisp pode ser usado como renderizador Vulkan do host (é selecionado pelo loader como qualquer ICD), mas não pode ser o lado Vulkan da ponte IOSurface sem um novo adaptador baseado nas extensões de memória externa dele (não implementado aqui).

Seleção de drivers (os manifestos ICD dos pacotes baixados têm `library_path` relativo que não resolve no layout extraído; use um manifesto com o caminho absoluto da dylib ou instale no diretório de busca do loader):

```sh
export VK_DRIVER_FILES=/opt/homebrew/etc/vulkan/icd.d/MoltenVK_icd.json
# KosmicKrisp no lugar:
export VK_DRIVER_FILES=/caminho/para/libkosmickrisp_icd.json
# ambos: separados por dois-pontos; o loader enumera um dispositivo por ICD
```

### 3.2.1 XGetImage não verifica a saída do AppleGL

Com um contexto direto do XQuartz oficial, leituras de pixel X11 devolvem o
conteúdo de backing da janela X11, não a superfície renderizada pelo GLX. Um
clear em GL seguido de `glXSwapBuffers` deixa o `XGetImage` inalterado, enquanto
um preenchimento por GC X11 aparece. A saída GL precisa ser verificada por
readback do lado GL (como as sondagens e a regressão fazem); o caminho de pixels
X11 é usado apenas pelo presenter, que de fato escreve no drawable X11.

## 4. Testes

Regressão no host (adicionada ao CTest):

```sh
ctest --test-dir build -R glx_native --output-on-failure
```

`glx_native_regression`:

- rejeita um drawable criado por outra imagem libX11 (ver 5.1);
- cria um contexto GLX direto num drawable da conexão GLX, verifica a string de
  renderer, limpa para vermelho, verifica o readback e faz swap;
- importa uma IOSurface e verifica os pixels amostrados quando o contexto
  suporta, senão imprime um motivo explícito de `SKIP`.

`gpu_interop_regression` (headless, sem servidor X): importa uma IOSurface num
contexto CGL, verifica a renderização GL nela lendo a memória da IOSurface,
verifica a amostragem GL de uma IOSurface escrita pelo Metal e a leitura Metal
de uma IOSurface escrita pelo GL. A importação Vulkan da IOSurface não está no
CTest; foi validada com a sondagem registrada na seção 3.2.

O teste sai com 77 (skip do CTest) quando não há display X, o caso normal de CI
headless. A suíte existente completa roda com:

```sh
ctest --test-dir build --output-on-failure
```

## 5. Bloqueios e limitações (com reprodução)

### 5.1 GLX nativo não consegue apresentar em janelas criadas pelo convidado no layout atual

Há até três imagens de libX11 num processo ElfOnMac: a libX11 do bundle (ligada
ao launcher), a libX11 do XQuartz (usada pelo libGL do XQuartz) e a libX11 Linux
do convidado (um ELF separado). Comportamento medido:

- mesma imagem da Xlib, duas conexões X, janela de uma conexão e GLX na outra:
  renderização funciona (`glReadPixels` devolve a cor do clear);
- duas imagens diferentes da Xlib, janela de uma e GLX da outra:
  `glXMakeCurrent` devolve sucesso, mas o read buffer é `GL_NONE` e todos os
  pixels são descartados em silêncio (`glReadPixels` devolve zeros).

Reprodução (só no host, sem internals do ElfOnMac): ligue um teste a uma
libX11, faça `dlopen` do `libGL.1.dylib` e do `libX11.6.dylib` do XQuartz, crie a
janela com a Xlib ligada, obtenha o visual correspondente do display GLX, crie o
contexto no display GLX e faça-o corrente nessa janela. Observado:
`made=1 draw=0x405 read=0 err=0x500 readback=0,0,0,0`. Com as duas conexões na
mesma Xlib: `read=0x405 readback=255,0,0,255`.

Consequência: o backend recusa drawables cujo criador não compartilha a Xlib do
GLX (`same_xlib_image()`), em vez de relatar um swap que não mostra nada. Ele é
habilitado só onde essa condição vale (a regressão do host e qualquer
configuração futura que unifique a Xlib, por exemplo janelas criadas pela
conexão GLX). O caminho CGL FBO + presenter continua sendo o fallback de
produção para os convidados.

### 5.2 Importação de IOSurface no contexto GLX usado pelo backend

`CGLTexImageIOSurface2D` funciona e amostra corretamente numa sondagem GLX de
uma única Xlib (B2), mas devolve `kCGLBadValue` para o contexto GLX do backend
no processo de teste com múltiplas Xlib. A diferença exata de configuração não
foi isolada. A regressão relata o skip em vez de alegar sucesso, e nenhum
caminho de produção depende disso.

### 5.3 Importação de planos NV12 no OpenGL

`CGLTexImageIOSurface2D` rejeita os dois planos NV12 de um `CVPixelBuffer`
(`kCGLBadValue`), enquanto o Metal importa os mesmos planos via
`CVMetalTextureCache`. Um caminho rápido VA-API -> GL precisa, portanto, de uma
conversão de cor na GPU (Metal) para uma IOSurface BGRA e depois GL. Nenhum
caminho de interoperabilidade VA-API foi habilitado neste checkout.

### 5.4 ShmCompletion

O XQuartz entregou ShmCompletion nas execuções do ElfOnMac (`completion=1`),
mas não numa sondagem standalone. O presenter o trata como opcional: sem
completion ele sincroniza com `XSync` antes de reutilizar um segmento. Ele
nunca sobrescreve um segmento que o servidor ainda pode estar lendo quando os
completions funcionam.

### 5.5 Apresentação Vulkan X11

O caminho Xlib de present do Vulkan ainda copia a imagem adquirida para um
buffer visível ao host, espera a fila e então envia os pixels pelo presenter
X11. Reuso de recursos entre frames e semântica de WSI virtual (timeout,
out-of-date, semáforos de espera compartilhados) não mudaram com este trabalho.
A rota Vulkan -> IOSurface -> GLX está provada apenas como sondagem de host
(B4); não está ligada à WSI do convidado porque o lado GLX está bloqueado (5.1).

### 5.6 VA-API

O driver VA-API já usa VideoToolbox e mantém frames com IOSurface. Não há
implementação de `vaPutSurface` nem interop de handles externos do convidado
(descritores estilo DMA-BUF) neste checkout. `vaapi-copy` continua sendo o
caminho suportado para clientes não modificados.

## 6. Seleção de backend

| Configuração | Significado |
|---|---|
| `EOM_PRESENT=auto` | MIT-SHM quando o attach funciona, senão XPutImage |
| `EOM_PRESENT=shm` | exige MIT-SHM (só cai para outro se o attach falhar) |
| `EOM_PRESENT=xputimage` | força o transporte de compatibilidade |
| `EOM_PRESENT=glx` | pede GLX nativo (sujeito à checagem de Xlib) |
| `EOM_PRESENT_BUFFERS=1..3` | tamanho do anel do presenter |
| `EOM_GLX_NATIVE=auto|0|1` | política de GLX nativo |
| `EOM_GLX_LIBRARY=/path` | libGL do XQuartz explícita |
| `EOM_GPU_INTEROP=auto|off|required` | política de interop registrada |
| `EOM_GPU_REPORT=1` | imprime o registro de capacidades |
| `EOM_PRESENT_METRICS=1` | métricas do presenter por janela |
| `EOM_PRESENT_VERIFY=1` | verificação opt-in dos pixels X11 apresentados |

## 7. Situação dos critérios de aceite

| Critério | Situação |
|---|---|
| XQuartz intocado, display/autenticação oficiais | PASSA (apenas bibliotecas cliente) |
| Testes existentes | PASSA: 41/41 antes da mudança, 43/43 depois (41 existentes + `glx_native` + `gpu_interop`) |
| Nenhum XGetImage de diagnóstico por frame em produção | PASSA (verificação é opt-in) |
| MIT-SHM evita o payload completo de pixels nas requisições X11 | PASSA quando o attach funciona; medido |
| Anel limitado, slots nunca sobrescritos antes da conclusão do servidor | PASSA quando completions são entregues; reuso com XSync caso contrário |
| GLX nativo com zero readback do ElfOnMac | PASSA na configuração validada com a mesma Xlib (regressão do host); **bloqueado para janelas do convidado** (5.1) |
| Caminhos rápidos de Vulkan/IOSurface/VA-API no convidado | NÃO HABILITADOS; apenas sondagens de host |
| Paridade AMD64 / Rosetta | NÃO TESTADA |
| Melhoria medida sem regressões escondidas | MIT-SHM vs XPutImage medido (2.2.1); sem alegação de tempo de parede para GLX |
