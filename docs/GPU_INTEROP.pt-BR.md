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

### 2.1 Registro de capacidades (`src/lib/eom/bind/graphics/gpu_caps.{c,h}`)

Um registro por processo daquilo que foi realmente sondado (X11, MIT-SHM e
ShmCompletion, GLX direto/hardware, IOSurface, Metal, Vulkan Metal objects) e da
política de backend vinda do ambiente. `EOM_GPU_REPORT=1` imprime uma linha
estruturada; cada campo é preenchido pelo módulo que fez a sondagem, então "no"
significa "não sondado" ou "sondado e indisponível" conforme a origem
documentada de cada campo.

### 2.2 Presenter X11 compartilhado (`src/lib/eom/bind/graphics/x11_present.c`)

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

### 2.3 Backend GLX nativo (`src/lib/eom/bind/graphics/glx_backend.{c,h}`)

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
- desenha um frame magenta pelo overlay de uma janela criada pela aplicação,
  captura toda janela XQuartz pelo WindowServer e afirma pelo menos 500 pixels
  magenta no display principal; em um display secundário reporta a contagem
  medida e sai 77 (8.13). Uma captura em branco (sem permissão de gravação de
  tela) também sai 77;
- importa uma IOSurface e verifica os pixels amostrados quando o contexto
  suporta, senão imprime um motivo explícito de `SKIP`.

`gpu_interop_regression` (headless, sem servidor X): importa uma IOSurface num
contexto CGL, verifica a renderização GL nela lendo a memória da IOSurface,
verifica a amostragem GL de uma IOSurface escrita pelo Metal e a leitura Metal
de uma IOSurface escrita pelo GL. Também envia os dois planos NV12 de um
`CVPixelBuffer` por `eom_gpu_nv12_plane_upload` e compara o readback da textura
de destino com os bytes dos planos, e checa o contrato de fallback: um plano
inválido retorna erro e deixa a textura de destino intacta, e uma thread sem
contexto CGL corrente recusa em vez de tocar no GL. `gpu_cgl_share_regression`
mede o import CGL por combinações de target/formato na thread principal e numa
pthread com contexto compartilhado, e garante que a textura importada é visível
e amostrável lá. `gpu_vulkan_interop_regression` importa uma
IOSurface BGRA no MoltenVK, faz clear na GPU e verifica os pixels pelo Metal.
`vulkan_import_regression` roda o shim Vulkan do convidado contra a ponte e o
MoltenVK: importa um token nativo da VA-API como BGRA e como NV12 por plano
R8/RG8 (com readback Vulkan comparado aos planos do `CVPixelBuffer`), rejeita
trocas de formato NV12/BGRA, verifica o tempo de vida do token e descritores
malformados, e garante que a lista de extensões de device anunciada continua
sendo o conjunto WSI filtrado (nenhuma extensão de memória externa/DMA-BUF) e
que o handle type `DMA_BUF` é rejeitado. `vulkan_prime_guest_regression` é o
consumidor real do convidado: um ELF cross-compilado com zig decodifica H.264
no dispositivo VA-API virtual via FFmpeg, mapeia a superfície para DRM PRIME,
importa os dois planos NV12 pelo shim Vulkan do convidado e compara com o
download de CPU (detalhes em 8.7). Só é registrado quando zig, headers do
FFmpeg compatíveis e a rootfs do convidado estão disponíveis, e sai 77 sem ICD.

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

O caminho Xlib de present do Vulkan copia a imagem adquirida para um buffer
visível ao host, espera esse readback e então envia os pixels pelo presenter
X11. A WSI virtual agora implementa as partes que a ponte consegue honrar:

- cada semáforo de espera de um lote de `vkQueuePresentKHR` é consumido
  exatamente uma vez: um semáforo compartilhado por várias swapchains é
  deduplicado, e o resultado agregado segue a precedência do Vulkan (primeiro
  erro, senão `VK_SUBOPTIMAL_KHR`, senão `VK_SUCCESS`), com `pResults`
  mantendo os resultados por swapchain;
- quando o lote contém uma swapchain X11, os semáforos de espera são anexados
  à cópia de staging se o lote tiver uma única swapchain X11 (uma submissão e
  uma espera de fence por frame); um lote com várias swapchains ainda consome
  todos os waits numa submissão vazia antes (eles podem compartilhar um
  semáforo), e um lote só nativo vai para uma única chamada de
  `vkQueuePresentKHR` no host com os arrays completos de swapchains e
  semáforos;
- cadeias pNext de `VkPresentInfoKHR` são percorridas de forma limitada e
  validadas (`VkPresentTimesInfoGOOGLE`, `VkPresentIdKHR`,
  `VkSwapchainPresentModeInfoEXT`, `VkSwapchainPresentFenceInfoEXT` e seus
  arrays); hints bem formados são ignorados porque suas extensões não são
  anunciadas, cadeias ilegíveis são rejeitadas;
- `VK_PRESENT_MODE_SHARED_DEMAND_REFRESH_KHR` /
  `SHARED_CONTINUOUS_REFRESH_KHR` são filtrados da lista de modos e rejeitados
  na criação da swapchain: `VK_KHR_shared_presentable_image` exige uma única
  imagem adquirida permanentemente que o motor de apresentação acessa
  enquanto a aplicação renderiza (`VK_IMAGE_LAYOUT_SHARED_PRESENT_KHR`), e
  este presenter faz o readback no present e envia um snapshot pelo X11; o
  refresh contínuo nunca mostraria a renderização posterior, e
  `vkGetSwapchainStatusKHR` sozinho não torna a imagem compartilhada.
  `VK_KHR_present_wait` / `VK_KHR_present_id` também não são anunciados:
  `vkWaitForPresentKHR` precisa completar quando a imagem é apresentada ao
  usuário, o presenter X11 não tem retorno de timing de apresentação (sem
  integração com o X Present; o `XSync` só confirma que o pedido foi
  processado) e o present nativo completa num drawable offscreen, não na
  janela X11. `vkGetSwapchainStatusKHR` e `vkWaitForPresentKHR` resolvem para
  NULL, os feature bits correspondentes do host são mascarados e os hints de
  present são validados e descartados.

O `vulkan_present_regression` (CTest de host, shim do convidado + ponte +
MoltenVK reais, sai 77 sem ICD/Metal) cobre acquire, present com semáforo de
espera, um semáforo de espera compartilhado por duas swapchains, vários
semáforos de espera, `pResults`, validação de pNext das quatro estruturas de
hint modeladas (arrays aninhados ilegíveis rejeitados), os feature bits de
present wait/id mascarados e os entry points
`vkGetSwapchainStatusKHR`/`vkWaitForPresentKHR` em NULL, OUT_OF_DATE no
resize, aposentadoria da swapchain antiga e destruição de swapchain/device
sem `vkDeviceWaitIdle`. O MoltenVK mantém drawables extras além das imagens
enumeradas, então um `VK_TIMEOUT` determinístico não pode ser forçado nesse
teste; a ponte repassa o resultado nativo do acquire sem alteração.

O readback BGRA é entregue ao presenter como ARGB32 (`EOM_X11_FMT_ARGB32`),
sem alocação RGBA intermediária nem troca por pixel; um slot do anel de staging
só é reutilizado depois que seu fence sinaliza, e nenhum `vkQueueWaitIdle` é
emitido nesse caminho. `EOM_PRESENT_METRICS=1` imprime tempos de espera da
cópia, do present nativo e do X11, além de acertos do anel e waits dobrados ou
consumidos. Medido no `vulkan_present_regression` (64x64, 11 presents, três
execuções cada): anexar os waits à cópia reduz as submissões vazias de espera
de 10 para 2 (`EOM_VK_NO_FOLD_WAITS=1` restaura o comportamento antigo),
enquanto o tempo total de present fica em 0,38-0,48 ms nas duas configurações -
as submissões removidas ficam abaixo do ruído neste tamanho de carga. O
readback em si continua: o presenter X11 precisa de memória de CPU/compartilhada
para o MIT-SHM, e uma entrega por IOSurface teria que passar pelo GLX, cuja
importação de IOSurface ainda falha com `kCGLBadValue` (5.2).

A rota Vulkan -> IOSurface -> GLX está provada apenas como sondagem de host
(B4); não está ligada à WSI do convidado porque o lado GLX está bloqueado
(5.1).

### 5.6 VA-API

O driver VA-API já usa VideoToolbox e mantém frames com IOSurface.
`vaPutSurface` está implementado para drawables X11 (8.16): a superfície é
convertida e escalada no host e apresentada pelo transporte X11 compartilhado;
superfícies P010 são recusadas em vez de exibidas com cor errada. O interop de
handles externos é o contrato de descritor ElfOnMac (8.5-8.9), não um DMA-BUF
Linux genérico. `vaapi-copy` continua sendo o caminho suportado para clientes
que precisam acessar a imagem na CPU.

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
| `EOM_GLX_SWAP_TRACE=1` | trace por swap: geometria/estado de mapa do overlay e posição absoluta na raiz X, tempo do swap, checksum do readback GL |
| `EOM_GLX_SWAP_SYNC=0` | não faz `XSync` depois de `glXSwapBuffers` (o padrão é sincronizar) |
| `EOM_GPU_INTEROP=auto|off|required` | política de interop registrada |
| `EOM_GPU_IMPORT=0` | força o upload de CPU (o upload na GPU é o padrão) |
| `EOM_GPU_VERIFY=1` | compara o plano enviado pela GPU com os bytes decodificados (readback de diagnóstico) |
| `EOM_GPU_REPORT=1` | imprime o registro de capacidades |
| `EOM_PRESENT_METRICS=1` | métricas do presenter por janela |
| `EOM_PRESENT_VERIFY=1` | verificação opt-in dos pixels X11 apresentados |

## 7. Situação dos critérios de aceite

| Critério | Situação |
|---|---|
| XQuartz intocado, display/autenticação oficiais | PASSA (apenas bibliotecas cliente) |
| Testes existentes | PASSA: 65/65 (suíte CTest de host, build com a libX11 do XQuartz) |
| Nenhum XGetImage de diagnóstico por frame em produção | PASSA (verificação é opt-in) |
| MIT-SHM evita o payload completo de pixels nas requisições X11 | PASSA quando o attach funciona; medido |
| Anel limitado, slots nunca sobrescritos antes da conclusão do servidor | PASSA quando completions são entregues; reuso com XSync caso contrário |
| GLX nativo com zero readback do ElfOnMac | Opt-in; apresentação via overlay em janelas do convidado funciona mas é intermitente (8.3). CGL + presenter continua o padrão |
| Caminhos rápidos de Vulkan/IOSurface/VA-API no convidado | Export DRM PRIME + import EGL/GL da VA-API habilitados (8.5, 8.6); upload de planos na GPU opt-in (import CGL rectangle + `glCopyTexSubImage2D`) verificado byte a byte contra o upload de CPU, ainda opt-in (8.6); import de descritor/token Vulkan pronto, import NV12 por plano R8/RG8 verificado ponta a ponta por um consumidor real de decodificação VA-API no convidado (8.7); imagens NV12 multi-plano são servidas virtualmente sobre as duas imagens de plano (bind, visões por plano, barreiras, clears, cópias imagem->buffer, buffer->imagem e imagem->imagem por plano, layout de subrecurso por plano), mas visões COLOR combinadas e blits continuam sem suporte (8.7); memória apoiada em descritor pode ser reexportada com `vkGetMemoryFdKHR` num round-trip cujo tempo de vida do token é o da `VkDeviceMemory` |
| Paridade AMD64 / Rosetta | NÃO TESTADA |
| Melhoria medida sem regressões escondidas | MIT-SHM vs XPutImage medido (2.2.1); sem alegação de tempo de parede para GLX |

## 8. Atualização 2026-12-21: Xlib do XQuartz, transporte fd do MIT-SHM, overlay GLX

### 8.1 A Xlib do host vem do XQuartz

O build agora prefere `/opt/X11` para headers e bibliotecas X11 quando o XQuartz
está instalado (MacPorts/Homebrew continuam como fallback). O `libGL` do XQuartz
carrega a própria `libX11`; um drawable criado por outro image de libX11 faz o
GLX descartar o desenho mesmo com `glXMakeCurrent` retornando sucesso. Com a
mudança, o launcher e o `libGL` compartilham o mesmo image. `ctest`: 47/47.

### 8.2 Transporte fd do MIT-SHM (XCB)

O `x11_present.c` pode transportar pixels por descritores de memória
compartilhada do XCB: primeiro `xcb_shm_create_segment` (o servidor aloca) e,
se o servidor recusar, `xcb_shm_attach_fd` com um descritor criado pelo
ElfOnMac. Usa uma conexão XCB separada porque a libX11 não acompanha números de
sequência do XCB na mesma conexão. Medido no XQuartz 2.9.0 com
`x11_present_test`:

| Resolução | Backend | Anel | ms/frame | MiB/s |
|---|---|---:|---:|---:|
| 1280x720 | xshm-fd | 2 | 2.867 | 1226.3 |
| 1920x1080 | xshm-fd | 2 | 9.805 | 806.8 |
| 1920x1080 | xshm-fd | 3 | 10.291 | 768.6 |
| 2560x1440 | xshm-fd | 2 | 10.323 | 1362.3 |
| 3840x2160 | xshm-fd | 2 | 10.230 | 3092.9 |
| 1920x1080 | xputimage | 2 | 8.463 | 934.7 |

1920x1080 passa do limite SysV de 4 MiB por segmento do macOS e ainda apresenta
via `xshm-fd`. Os números são vazão de enfileiramento com o anel limitado
(backpressure) após warm-up, não latência de frame, e não são asseridos pelo
teste. O código e o teste não alteram nenhum `sysctl` do host.

### 8.3 GLX nativo em janelas do convidado

Medido com um frame magenta: o XQuartz só exibe saída GLX de drawables criados
na conexão GLX. Uma janela criada pela conexão X11 da aplicação renderiza e lê
de volta corretamente, mas o swap nunca chega à janela; uma janela criada pela
conexão GLX exibe o frame.

O backend agora cria um filho override-redirect da janela do convidado na
conexão GLX, do tamanho da área cliente, com região de input vazia via XShape
para o convidado continuar recebendo input. O `glXCreateContext` também passou a
retornar contexto de compatibilidade: o marcador core antigo forçava uma troca
core→legacy que descartava as display lists gravadas no contexto core. O
`glxgears` então desenha as engrenagens vermelha/verde/azul na janela do
convidado.

Uma medição direta do que chega à tela (captura da janela do XQuartz pelo
WindowServer) muda o quadro de confiabilidade:

- o readback do back buffer do GL não representa a apresentação: o AppleGL do
  XQuartz devolve preto em `glReadPixels` de um drawable de janela visível mesmo
  quando o frame trocado está na tela (um frame magenta apareceu na captura
  enquanto o readback continuou `0x000000`), então as contagens antigas de
  "back buffer não preto" não mediam apresentação;
- com a janela nativa no display Retina principal, 12 de 12 execuções do
  `glxgears` exibiram as engrenagens (captura de região com `screencapture`,
  mais de 1.000 pixels coloridos); com o posicionamento padrão na raiz X (0,0),
  que nesta máquina cai no display secundário 1x, apenas 6 de 12 exibiram (3 de
  8 e 1 de 8 em duas outras séries naquele display);
- mover a mesma janela para o display principal inverte o resultado, então os
  frames perdidos vêm do caminho WindowServer/XQuartz do display secundário, e
  não do swap GLX: `glXSwapBuffers` completa sem erro X, o overlay está
  `IsViewable` e o trace de swap (`EOM_GLX_SWAP_TRACE=1`) não mostra falha.

O GLX nativo continua opt-in (`EOM_PRESENT=glx` ou `EOM_GLX_NATIVE=1`); o padrão
segue CGL FBO + presenter X11, verificado com `xwd` (25.526 pixels não pretos,
execuções repetidas). A regressão de host agora afirma o caminho do overlay de
ponta a ponta: desenha magenta pelo overlay GLX e exige que uma captura do
WindowServer ganhe pelo menos 500 pixels magenta, saindo 77 quando não há
display X ou captura disponível (CI headless).

`CGLTexImageIOSurface2D` continua falhando com `kCGLBadValue` (10008) no
contexto GLX para `GL_TEXTURE_2D` e `GL_TEXTURE_RECTANGLE`, então a importação
de IOSurface do Vulkan e do VA-API no GLX não está habilitada.

### 8.4 OpenCL

O shim do convidado exporta `clCreateSubBuffer` (OpenCL 1.1) e `clCreateImage`
(OpenCL 1.2), encaminhados ao host. O `clinfo` (`--gpu`) reporta uma plataforma
Apple, "OpenCL 1.2", device "Apple M4 Pro", 16 unidades de computação,
work-group máximo 256 e suporte a imagens. As três regressões OpenCL de host
(`opencl_handles`, `opencl_memory`, `opencl_dispatch`) passam e duas entradas
CTest de convidado agora registram o comportamento em runtime:

- `opencl_vector_add_regression` monta um kernel vector-add de 8 elementos pelo
  shim (`clCreateProgramWithSource`, `clBuildProgram`,
  `clEnqueueNDRangeKernel`, `clEnqueueReadBuffer`) e verifica que todo
  resultado é 9. Isso cobre execução real de kernel e ida-e-volta de buffer,
  não só dispatch.
- `opencl_clinfo_regression` roda o `clinfo` por `--gpu` e exige o relatório
  "OpenCL 1.2" com contagem de plataformas não zero.

O `clCreateImage` e `clEnqueueReadImage`/`clEnqueueWriteImage` são exportados
e encaminhados ao host. A sonda de convidado vector-add também faz ida-e-volta
de uma imagem RGBA8 (`CL_UNSIGNED_INT8`) 3x2 com row pitch de 16 bytes e
verifica cada pixel. Eventos são ligados desde 2026-12-22: todo enqueue aceita
lista de espera e saída opcional de evento, e o shim exporta
`clWaitForEvents`, `clGetEventInfo`, `clGetEventProfilingInfo`,
`clCreateUserEvent`, `clSetUserEventStatus`, `clRetainEvent` e
`clReleaseEvent`. O handle do convidado é um token opaco (tag `0xe04c...`)
para um `cl_event` do host; a tabela de handles mantém a contagem de
referências, `CL_EVENT_COMMAND_QUEUE` e `CL_EVENT_CONTEXT` são traduzidos de
volta para os tokens de fila/contexto do convidado (NULL quando o convidado já
liberou esse objeto), e
`CL_EVENT_REFERENCE_COUNT` reporta a contagem visível ao convidado (não a do
host, que também inclui referências de comandos enfileirados). Um enqueue
bloqueante com lista de espera é emitido de forma não bloqueante e então
esperado com o lock de dispatch da ponte liberado, para que outra thread do
convidado ainda possa submeter os comandos dos quais ele depende. Medido na
GPU Apple M4 Pro: saída de evento, listas de espera, status, retain/release,
user events e profiling em fila `CL_QUEUE_PROFILING_ENABLE` funcionam;
profiling de um evento sem fila de profiling retorna
`CL_PROFILING_INFO_NOT_AVAILABLE` (-7). Filas fora-de-ordem continuam sem
suporte: o device reporta `CL_DEVICE_QUEUE_PROPERTIES=0x2` (só
`CL_QUEUE_PROFILING_ENABLE`) e `clCreateCommandQueue` com
`CL_QUEUE_OUT_OF_ORDER_EXEC_MODE_ENABLE` devolve NULL com `err=-30`, então as
filas continuam em ordem. A sonda do convidado afirma tudo isso.

### 8.5 Dispositivo DRM virtual e export de superfícies VA-API

`/dev/dri/card0` e `/dev/dri/renderD128` agora existem no convidado (modo com
root e, via máscaras de caminho exatas, no modo nativo). São arquivos comuns
com o cabeçalho compartilhado `eom_drm_descriptor`; o `hook_ioctl` atende os
ioctls DRM `VERSION`, `GET_CAP`, `PRIME_HANDLE_TO_FD`/`PRIME_FD_TO_HANDLE`,
`GEM_CLOSE` e as consultas básicas de modo (`GETRESOURCES`, `GETCONNECTOR`,
`GETENCODER`, `GETCRTC`, `SETCRTC`). Nenhum ponteiro nativo, porta Mach ou id de
IOSurface chega ao convidado: `objects[]` são tokens opacos do processo.

`vaExportSurfaceHandle` está implementado para export somente-leitura
`DRM_PRIME_2`/`DRM_PRIME_3`. Um quadro nativo do VideoToolbox é exportado como
token; uma superfície só de CPU leva o payload NV12 após o cabeçalho. O fd
devolvido é um `dup` de propriedade do chamador, então `dup`/`close`/`fcntl`
têm semântica real de descritor. Este é um contrato de interop do ElfOnMac,
não DMA-BUF do Linux: IOSurface não é DMA-BUF e nenhuma extensão padrão é
anunciada. Sem `VA_EXPORT_SURFACE_COMPOSED_LAYERS`, a exportação devolve uma
camada de um plano por plano (o consumidor VLC passa `flags = 0` e espera
R8/GR88 separados).

`vaAcquireBufferHandle`/`vaReleaseBufferHandle` estão implementados para
buffers `VAImageBufferType` (imagens de `vaCreateImage` e imagens derivadas de
uma superfície por `vaDeriveImage`, o caminho do conversor GL do VLC). O buffer
sai como o mesmo descritor virtual acima: token nativo quando a superfície
ainda tem quadro do VideoToolbox, payload NV12 caso contrário.
`VABufferInfo.handle` é o fd do descritor, de propriedade do chamador até
`vaReleaseBufferHandle`, que o fecha exatamente uma vez. Só
`VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME` é aceito (0 significa "qualquer"); outros
tipos devolvem `VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE`, e buffers que não
lastreiam uma imagem devolvem `VA_STATUS_ERROR_UNSUPPORTED_BUFFERTYPE`.

Verificado:

- `drm_device_regression` (host): identificação dos nós, `VERSION`,
  capacidade PRIME, recursos de modo, ida-e-volta fd/handle, `dup`,
  `GEM_CLOSE` e rejeição de um fd comum.
- `va_prime_export_regression` (sonda Python no convidado via
  `/dev/dri/renderD128`): `vaInitialize` 1.24, superfície NV12 64x64,
  `vaExportSurfaceHandle` com camadas R8/GR88 separadas (inclusive com
  `flags = 0`), cabeçalho e layout de planos, tamanho do payload e semântica
  de `dup`.
- `va_buffer_handle_regression` (sonda Python no convidado): imagem derivada e
  imagem própria, cabeçalho/planos/payload do descritor devolvido por
  `vaAcquireBufferHandle`, `dup`, rejeição de segundo acquire/release, tipo de
  memória não suportado e fechamento do fd no release e na destruição da
  imagem.

O import EGL DMA-BUF está implementado na 8.6.

### 8.6 Import EGL DMA-BUF e reprodução VA-API pura

`eglCreateImageKHR(EGL_LINUX_DMA_BUF_EXT)` agora aceita os descritores DRM
virtuais da 8.5, e `glEGLImageTargetTexture2DOES` /
`glEGLImageTargetTexStorageEXT` os ligam a texturas pela ponte GL.
`EGL_EXT_image_dma_buf_import` e `EGL_KHR_image_base` são anunciadas, e
`GL_OES_EGL_image` / `GL_EXT_EGL_image_storage` são acrescentadas à lista de
extensões GL do host (incluindo `glGetStringi`/`GL_NUM_EXTENSIONS`). Y sobe como
`GL_R8`, UV intercalado como `GL_RG8`; o índice do plano é recuperado do
offset/pitch do descritor porque consumidores como o mpv sempre preenchem os
slots `PLANE0_*`. `GL_TEXTURE_EXTERNAL_OES` é mapeado para `GL_TEXTURE_2D` no
Apple GL.

Verificado com mpv v0.42.0 (não o modo `vaapi-copy` existente):

```sh
./build/ElfOnMac --root assets/eom-alpine --x11 --gpu --vaapi \
  --bind /tmp/eomvid:/mnt/vid /usr/bin/mpv --no-audio --hwdec=vaapi \
  --vaapi-device=/dev/dri/renderD128 --vo=gpu --gpu-api=opengl \
  --gpu-context=x11egl --script=/mnt/vid/shot.lua --length=2 /mnt/vid/test.mp4
```

O log mostra `Using hardware decoding (vaapi)` e `Using EGL dmabuf interop via
GL_EXT_EGL_image_storage`; a captura da janela coincide com a captura com
decodificação por software (mesmo padrão, cores e OSD). O mpv abriu o display
VA pela via X11 nesta execução; o display DRM em `/dev/dri` é coberto pelas
sondas da 8.5.

Otimização restante: o upload dos planos ainda lia o `CVPixelBuffer` travado na
CPU com `glTexImage2D`. Decodificação e apresentação ficam na GPU, mas uma
conversão Metal para IOSurface BGRA (ou um import por plano em GL que funcione)
remove essa cópia de CPU.

O upload de planos na GPU agora é o padrão: o Metal converte NV12 em IOSurfaces BGRA em cache, o `CGLTexImageIOSurface2D` as importa como `GL_TEXTURE_RECTANGLE_ARB` (`GL_RGBA8`/`GL_BGRA`/`GL_UNSIGNED_INT_8_8_8_8_REV`, a combinação documentada) e o resultado é copiado para a textura da aplicação. `EOM_GPU_VERIFY=1` compara cada plano enviado com o quadro do decodificador (`max_diff=0` medido); `EOM_GPU_IMPORT=0` volta ao caminho de CPU.

**Correção (2026-12-21, remedido): as falhas vinham de um target não suportado,
não da thread.** O `CGLIOSurface.h` da Apple documenta
`GL_TEXTURE_RECTANGLE_ARB` como o único target aceito, e as sondas usavam
`GL_TEXTURE_2D`. Com a combinação documentada (`GL_TEXTURE_RECTANGLE_ARB`,
`GL_RGBA8`, `GL_BGRA`, `GL_UNSIGNED_INT_8_8_8_8_REV`):

| Onde | Resultado do import |
|---|---|
| thread principal do processo (sonda isolada) | 0 (sucesso) |
| pthread secundária, contexto CGL novo | 0 (sucesso) |
| pthread secundária, contexto CGL compartilhando o da principal | 0 (sucesso) |
| thread de VO do mpv dentro do ElfOnMac | 0 (sucesso) |
| `GL_TEXTURE_2D` + `GL_BGRA` + `GL_UNSIGNED_BYTE` (qualquer thread) | 10008 |

A sonda de contexto compartilhado também verifica a premissa do desenho: um
contexto criado numa pthread com o contexto da thread principal como share
group reporta `glIsTexture(T)=1` para a textura importada e amostra o conteúdo
(magenta, verificado desenhando num FBO). Não há afinidade de thread principal
a contornar.

Implementado: `eom_gpu_nv12_plane_upload()` em `gpu_interop.m` importa a
IOSurface BGRA convertida pelo Metal como textura rectangle, anexa a um FBO e
copia para a textura R8/RG8 da aplicação com `glCopyTexSubImage2D`. A textura
rectangle e o FBO são criados e apagados por chamada, então nenhum objeto GL
sobrevive ao contexto; só os slots de IOSurface ficam em cache pelo tempo de vida
do processo. Se o import, a conversão Metal ou a cópia falharem, a função
retorna não-zero e o `opengl.c` mantém o upload de CPU com `glTexImage2D`. Verificado
no processo do ElfOnMac com mpv VA-API: os dois planos NV12 bateram byte a byte
com o upload de CPU (`[EGL-GPU-VERIFY] plane=... bad=0 max_diff=0`), e capturas
de janela em frame pausado dos caminhos CPU e GPU são idênticas (320x240, 0
bytes diferentes; a decodificação por software difere da VA-API em no máximo 1
por canal). O import Metal do UV lia o plano 0 por causa de um índice de plano
fixo; isso foi corrigido.

Decisão (2026-12-21): a interop Vulkan é seguida em paralelo (8.7). A rota CGL
continua opt-in, não por afinidade de thread, mas por ser mais nova que o
fallback de CPU já verificado.

### 8.7 Import DRM PRIME no Vulkan (quadros VA-API)

A ponte Vulkan entende o fd `eom_drm_descriptor` exportado por
`vaExportSurfaceHandle` como handle de memória externa. O convidado só vê
tokens opacos de `VkDeviceMemory`/`VkImage`.

Implementado:

- Shim do convidado (`src/lib/eom/bind/vulkan_shim.c`): `vkGetMemoryFdPropertiesKHR`
  e `VkImportMemoryFdInfoKHR` (`VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT`) na
  cadeia pNext de `vkAllocateMemory`. Antes de encaminhar, o shim lê o descritor
  e rejeita magic/ABI errados, kind que não é superfície, pid estrangeiro,
  índices de objeto/plano inválidos, pitch zero e extensões zero/grandes
  demais. As rejeições retornam `VK_ERROR_INVALID_EXTERNAL_HANDLE`; nenhum
  ponteiro nativo é desreferenciado.
- Ponte do host (`src/lib/eom/bind/graphics/vulkan.c`): revalida o descritor,
  resolve `objects[0]` no registro de tokens de vídeo
  (`eom_video_token_retain_iosurface`), retém o `CVPixelBuffer` até o
  convidado destruir o objeto de memória e consome o nó de import em vez de
  encaminhá-lo ao MoltenVK. A informação de alocação dedicada é descartada em
  imports porque a `VkImage` é substituída no bind.
- Export de memória externa (`vkGetMemoryFdKHR`): só uma `VkDeviceMemory`
  criada importando um desses descritores pode ser exportada. A ponte emite um
  token opaco novo para o frame nativo importado (`eom_video_token_register`),
  amarra-o ao objeto de memória e grava um `eom_drm_descriptor` num arquivo
  novo não linkado. O fd devolvido é um descritor comum de propriedade do
  chamador (dup/close são a semântica do host; dois exports são fds
  independentes com o mesmo token). `vkFreeMemory` desregistra o token, então
  fds que sobrevivem à memória deixam de resolver. `OPAQUE_FD` e `DMA_BUF`
  nomeiam o mesmo transporte de descritor; outros tipos de handle, memórias
  comuns (não importadas) e imports de payload de CPU retornam
  `VK_ERROR_INVALID_EXTERNAL_HANDLE`.
- NV12 é exposto como visões por plano e como imagem multi-plano virtual,
  nunca como memória NV12 ou BGRA no host: `VK_FORMAT_R8_UNORM` (Y) e
  `VK_FORMAT_R8G8_UNORM` (UV intercalado) são copiados na GPU por um kernel
  Metal para IOSurfaces de um único plano (`L008`/`RG88`, bytes por elemento
  1/2) e importados via `VK_EXT_metal_objects` (`VkImportMetalIOSurfaceInfoEXT`
  no pNext de `VkImageCreateInfo`). Uma imagem do convidado em
  `VK_FORMAT_G8_B8R8_2PLANE_420_UNORM` é virtual: a ponte cria as duas imagens
  de plano do host e traduz requisitos de memória, bind (a mesma memória do
  convidado em dois offsets de plano), visões por plano, barreiras de layout,
  clears, cópias imagem->buffer e buffer->imagem (uma região COLOR é dividida
  em Y e UV), cópias imagem->imagem por plano (COLOR/COLOR ou aspectos de
  plano correspondentes, também de/para a imagem de visão R8/RG8 certa) e
  `vkGetImageSubresourceLayout` (offset/row pitch/tamanho por plano; COLOR
  reporta o plano 0). Aceita só um nível de mip, uma camada de array e
  imagens non-disjoint; uma visão COLOR combinada da imagem NV12 e blits são
  rejeitados com `VK_ERROR_FORMAT_NOT_SUPPORTED` e um log de
  `EOM_VULKAN_TRACE` (veja as restrições do Vulkan abaixo). Uma imagem
  BGRA recebendo um token NV12 é rejeitada com
  `VK_ERROR_INVALID_EXTERNAL_HANDLE`; a ponte nunca rotula os planos como
  BGRA. A ponte habilita `VK_EXT_metal_objects` internamente quando o ICD
  suporta.
- O MoltenVK reinicializa o conteúdo da IOSurface importada durante
  `vkBindImageMemory` quando o tipo de memória do convidado é host-visible
  (medido: o padrão do plano é zerado no bind com o tipo de memória 1, flags
  `0xf`, enquanto o tipo 0 device-local o preserva). A cópia do plano roda
  depois do bind, não antes.

#### O que o convidado enxerga

A lista de extensões de instância é o conjunto WSI estático em
`vulkan_shim.c` (`VK_KHR_surface`, `VK_KHR_xlib_surface`,
`VK_KHR_xcb_surface`). A lista de extensões de device vem da enumeração do
host filtrada pela allowlist da ponte: `VK_KHR_swapchain`,
`VK_KHR_image_format_list` e, quando o host tem um transporte para a
importação do descritor (`VK_EXT_metal_objects` ou
`VK_EXT_external_memory_host`), `VK_KHR_external_memory`,
`VK_KHR_external_memory_fd`, `VK_EXT_external_memory_dma_buf` e
`VK_EXT_image_drm_format_modifier`.

`VK_KHR_shared_presentable_image`, `VK_KHR_present_wait` e
`VK_KHR_present_id` nunca são anunciadas, nem quando
`EOM_VULKAN_EXTRA_EXTENSIONS` as nomeia: o shim do convidado não resolve
`vkGetSwapchainStatusKHR` nem `vkWaitForPresentKHR` (`vkGetDeviceProcAddr`
devolve NULL em vez do no-op genérico), o caminho de apresentação não
consegue manter uma imagem compartilhada e o timing do present não é
rastreado. Os feature bits correspondentes
(`VkPhysicalDevicePresentWaitFeaturesKHR`,
`VkPhysicalDevicePresentIdFeaturesKHR` e as variantes present_wait2/
present_id2) são portanto reportados explicitamente como falsos em
`vkGetPhysicalDeviceFeatures2`, independentemente do que o ICD do host
suporte. Um convidado que as pede na criação
do device as perde antes da criação do device no host. Hints de timing/id no
pNext de `vkQueuePresentKHR` (as quatro estruturas modeladas, casadas pelos
valores reais de sType do Vulkan) são validados e depois ignorados, nunca
repassados.

O contrato do fd é um descritor ElfOnMac, não um DMA-BUF genérico do Linux:
`vkGetMemoryFdPropertiesKHR`, o caminho de import e `vkGetMemoryFdKHR` aceitam
os tipos de handle `OPAQUE_FD` e `DMA_BUF` apenas para descritores produzidos
por este processo. Só o modificador linear, imagens de um plano R8/R8G8 e
imagens NV12 multi-plano virtuais são importáveis; fds estrangeiros são
rejeitados com os erros Vulkan documentados. Memória importada pode ser
exportada de volta (o token pertence à `VkDeviceMemory`), o que torna o
round-trip import -> export -> import possível; `VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT`
continua não anunciado para formatos de imagem porque uma imagem arbitrária
não é exportável, só a memória apoiada em descritor. Veja 8.9 para o contrato
medido e os dois transportes. Nenhuma interoperabilidade genérica DMA-BUF/PRIME
é alegada. Handles externos de buffer também não são ligados:
`vkGetPhysicalDeviceExternalBufferProperties` não reporta nenhum tipo de
handle importável ou exportável (a importação de descritor é só para
imagens), assim como as consultas externas de fence/semaphore retornam zero.

#### Consumidores verificados

`vulkan_import_regression` (CTest de host, roda o shim real do convidado
contra a ponte real e o MoltenVK; sai 77 sem ICD):

- descritor nativo válido aceito por `vkGetMemoryFdPropertiesKHR`;
- token retido uma vez e liberado em `vkFreeMemory`;
- import BGRA da IOSurface funciona e um clear Vulkan é lido de volta pelo
  `CVPixelBuffer`;
- imports R8 (64x64) e RG8 (32x32) do mesmo token NV12 funcionam, e uma cópia
  Vulkan imagem->buffer bate byte a byte com os planos Y/UV do `CVPixelBuffer`;
- uma imagem NV12 multi-plano liga ao token NV12 (duas imagens de plano no
  host), suas visões por plano são criadas e os dois planos voltam corretos,
  enquanto uma imagem BGRA ligada a um token NV12 é rejeitada no bind;
- a imagem NV12 virtual reporta layouts de subrecurso por plano (COLOR
  equivale ao plano 0), aceita upload buffer->imagem COLOR que cai em Y e
  depois UV, e registra uma cópia imagem->imagem COLOR por plano (a leitura de
  volta da cópia é pulada quando o ICD descarta silenciosamente cópias
  textura->textura; medido no MoltenVK 1.4.2 aqui);
- uma visão COLOR combinada da imagem NV12 virtual e um `vkCmdBlitImage`
  sobre ela são rejeitados com `VK_ERROR_FORMAT_NOT_SUPPORTED`;
- descritores com payload de CPU são rejeitados pelos dois entry points;
- fds comuns, magic errado, kind de dispositivo, pid estrangeiro e token
  desconhecido são rejeitados com `VK_ERROR_INVALID_EXTERNAL_HANDLE`;
- uma memória importada é exportada de volta por `vkGetMemoryFdKHR`: o fd
  carrega um descritor válido com token novo que resolve, um segundo export
  sobrevive ao close do primeiro fd, `dup` compartilha o descritor, o fd
  exportado é reimportado e ligado, tipos de handle não suportados e memória
  não importada são rejeitados, e `vkFreeMemory` desregistra o token (um fd
  restante deixa de validar);
- a lista de extensões de device anunciada é exatamente o conjunto WSI +
  import de descritor implementado (swapchain, image_format_list,
  external_memory, external_memory_fd, external_memory_dma_buf,
  image_drm_format_modifier, mais o vertex_attribute_divisor do host quando
  presente); nenhuma extensão genérica de external memory e nenhuma
  shared_presentable_image/present_wait/present_id é anunciada, e
  `vkGetPhysicalDeviceExternalBufferProperties` não reporta nenhum tipo de
  handle de buffer importável ou exportável.

`vulkan_prime_guest_regression` é o consumidor real do convidado do caminho por
plano. É um ELF pequeno cross-compilado com zig (registrado só quando zig,
headers do FFmpeg do host compatíveis com as libav* do convidado e a rootfs do
convidado existem). Roda dentro do ElfOnMac e:

1. decodifica um quadro H.264 no dispositivo VA-API virtual com o hwcontext
   VA-API do FFmpeg (convidado `libavcodec.so.63`/`libavutil.so.61`; os headers
   do FFmpeg 9.1 do host são as mesmas versões 63.24.100/61.19.100);
2. mapeia a superfície decodificada para `AV_PIX_FMT_DRM_PRIME` **antes** de
   baixá-la para a CPU: o download devolve os pixels e descarta o quadro
   nativo, e depois disso o export vira um descritor com payload de CPU que o
   caminho Vulkan rejeita por projeto;
3. importa o plano Y como `VK_FORMAT_R8_UNORM` e o plano UV como
   `VK_FORMAT_R8G8_UNORM` a partir do descritor exportado, copia cada um de
   volta na GPU e compara byte a byte com o download NV12 de CPU;
4. faz clear de cada imagem importada na GPU e verifica o readback;
5. liga uma imagem NV12 multi-plano, lê os dois planos de volta e os compara
   com o download NV12 de CPU, e confere o handle type `DMA_BUF`.

Saída medida (H.264 64x64, um keyframe):

```text
[VK-PRIME-GUEST] H.264 frame decoded on VA-API                        PASS
[VK-PRIME-GUEST] DRM PRIME descriptor mapped                          PASS
[VK-PRIME-GUEST] header magic=0x454f4d44 abi=1 kind=2 pid=... fourcc=0x3231564e 64x64 objects=1 planes=2 flags=0
[VK-PRIME-GUEST] DESCRIPTOR import extensions advertised              PASS
[VK-PRIME-GUEST] vkGetMemoryFdPropertiesKHR(OPAQUE_FD descriptor)     PASS
[VK-PRIME-GUEST] vkGetMemoryFdPropertiesKHR(DMA_BUF handle) accepted  PASS
[VK-PRIME-GUEST] plane content matches decoded frame                  PASS
[VK-PRIME-GUEST] clear readback matches                               PASS
[VK-PRIME-GUEST] multi-planar NV12 memory requirements                PASS
[VK-PRIME-GUEST] multi-planar NV12 memory imported                    PASS
[VK-PRIME-GUEST] multi-planar NV12 bind succeeds                      PASS
[VK-PRIME-GUEST] multi-planar NV12 plane 0 matches                    PASS
[VK-PRIME-GUEST] multi-planar NV12 plane 1 matches                    PASS
[VK-PRIME-GUEST] PASS (0 failures)
```

Bloqueios e limitações restantes:

- A imagem NV12 virtual cobre só o que a tradução implementa. Cópias
  buffer<->imagem, cópias imagem->imagem por plano, clears e
  `vkGetImageSubresourceLayout` são traduzidos por plano. Só um nível de mip,
  uma camada de array e imagens non-disjoint. Dois casos de visão/blit
  continuam não representáveis e retornam
  `VK_ERROR_FORMAT_NOT_SUPPORTED`:
  - Uma visão COLOR combinada (`G8_B8R8_2PLANE_420_UNORM`) não tem uma única
    imagem do host para referenciar: um `VkImageView` nomeia exatamente um
    `VkImage` (`VkImageViewCreateInfo::image`) enquanto a imagem virtual são
    duas. O formato da visão multi-plano precisa ser igual ao da imagem
    (VUID-VkImageViewCreateInfo-format-12398), e ao ser amostrada a visão
    exige um `VkSamplerYcbcrConversionInfo`
    (VUID-VkImageViewCreateInfo-format-06415) cuja conversão coincide com a
    do sampler (VUID-VkImageViewCreateInfo-pNext-06658). O shim do convidado
    não exporta `vkCreateSamplerYcbcrConversion`, então o único uso legal de
    uma visão combinada (amostragem com conversão Y'CBCR) não pode ser
    expresso, e comandos de transferência usam imagens, não visões. Uma
    imagem temporária BGRA também não é essa visão: o formato difere da
    conversão Y'CBCR, e ela teria de ser preenchida por um passe de conversão
    na GPU sincronizado com cada escrita de plano, que a ponte não grava. Uma
    visão combinada também não pode ser render target nem anexo de
    storage/input: um formato multi-plano 4:2:0 não tem format features de
    color attachment nem de storage.
  - `vkCmdBlitImage` é inválido para formatos multi-plano: eles exigem uma
    conversão Y'CBCR de sampler, que o blit proíbe
    (VUID-vkCmdBlitImage-srcImage-06421,
    VUID-vkCmdBlitImage-dstImage-06422). A ponte não grava nada para uma
    origem ou destino NV12 virtual e retorna
    `VK_ERROR_FORMAT_NOT_SUPPORTED`.
- A IOSurface do plano é um snapshot preenchido no `vkBindImageMemory`. Um
  decodificador que reutiliza o `CVPixelBuffer` para quadros seguintes precisa
  exportar e importar de novo; a ponte não acompanha atualizações do quadro.
- mpv/libplacebo escolhe o caminho por plano R8/RG8 (medido: mpv
  `--hwdec=vaapi` com saída Vulkan concluiu a reprodução com
  `VO: [gpu] ... vaapi[nv12]`). O hwcontext Vulkan do FFmpeg não é usável
  neste host (veja abaixo).

Tentativas com consumidores reais:

mpv 0.42.0 / libplacebo 7.387, saída Vulkan `x11vk` dentro do ElfOnMac:

```sh
timeout -k 1 30 ./build/ElfOnMac --root assets/eom-alpine --x11 --gpu --vaapi \
  /usr/bin/mpv --no-audio --hwdec=vaapi --vaapi-device=/dev/dri/renderD128 \
  --vo=gpu --gpu-api=vulkan --gpu-context=x11vk --length=1 /tmp/eom-test.mp4
```

O device Vulkan é criado (MoltenVK 1.4.2, API de device 1.2.357) só com
`VK_KHR_swapchain`, e a decodificação por hardware VA-API é recusada antes de
qualquer import DRM PRIME:

```text
[vo/gpu/vaapi] libplacebo dmabuf interop requires support for PL_HANDLE_DMA_BUF import.
[vo/gpu] Loading failed.
```

HWContext Vulkan do FFmpeg 9.1 no mesmo convidado:

```sh
timeout -k 1 90 ./build/ElfOnMac --root assets/eom-alpine --gpu --vaapi \
  --bind /tmp/eomvid:/mnt/vid /usr/bin/ffmpeg -init_hw_device vulkan=vk \
  -init_hw_device vaapi=va:/dev/dri/renderD128 -hwaccel vaapi \
  -hwaccel_output_format vaapi -i /mnt/vid/test.mp4 \
  -vf hwmap=derive_device=vulkan -f null -
```

Falha na criação do device Vulkan, antes do `hwmap`:
`[Vulkan] Device creation failure: VK_ERROR_INITIALIZATION_FAILED`. Isso não é
específico do caminho de import: no host nativo (sem ElfOnMac) o FFmpeg 9.1
com MoltenVK também falha em `-init_hw_device vulkan` (`Device creation
failed: -12` / `VK_ERROR_OUT_OF_HOST_MEMORY`), então o hwcontext Vulkan do
FFmpeg não é um consumidor utilizável aqui independentemente da ponte.

### 8.8 Cobertura das APIs do convidado e auditoria do roadmap X11

Todas as execuções abaixo usam `timeout -k 1 N ./build/ElfOnMac --root
assets/eom-alpine ...` no host da seção 1, com os shims gerados por
`modules-gpu`/`modules-va`.

| API | App / comando | Resultado medido |
|---|---|---|
| OpenCL | `/usr/bin/clinfo` (`--gpu`), `opencl_vector_add_regression` | PASSA: uma plataforma Apple, "OpenCL 1.2", device "Apple M4 Pro", 16 unidades de computação, suporte a imagens. As três regressões OpenCL de host e a sonda de convidado de execução de kernel/ida-e-volta de buffer e imagem passam (8.4). |
| OpenGL | `glxinfo -B`, `glxgears`, `glxgears_fbconfig`, `glxgears_pixmap` (`--x11 --gpu`) | PASSA: renderer "Apple M4 Pro", "4.1 Metal - 91.7". glxgears 3135,9 FPS, glxgears_fbconfig 2493,4 FPS (`GLX_SGIX_fbconfig` não suportado, usa o primeiro fbconfig compatível), glxgears_pixmap 5053,4 FPS. `glxinfo -B` imprime `Warning: GL error 0x500 at line 516` (um `GL_INVALID_ENUM` da própria consulta de core profile) e termina com 0. |
| GLES2 | `es2_info`, `es2gears_x11`, `mpv --opengl-es=yes` (`--x11 --gpu`); `libGLESv2.so.2` resolve para o shim de GL (`ldd`: `/run/eom/gl/libGLESv2.so.2`) | PASSA após a correção do shim abaixo: `EGL_VERSION: 1.5 ElfOnMac`, GL 4.1 Metal. O `es2gears_x11` apresentou 9.600 quadros em 10 s por `xshm-fd` com `waits=0 errors=0` (métricas do presenter; é um benchmark contínuo, encerrado pelo `timeout`). O `mpv --opengl-es=yes --vo=gpu --gpu-api=opengl --gpu-context=x11egl` registra "Trying to create GLES 2.x + context", termina com 0 e grava o screenshot da janela; o shim por baixo reporta `GL_VERSION='4.1 Metal - 91.7'` de desktop GL. `gles_depth_regression` e `gles_resize_regression` são as sondas CTest focadas (8.10). |
| OpenAL | `/usr/bin/openal-info` (`--gpu`), `openal_smoke_regression`, `openal_bridge_regression` | PASSA: o smoke test chega a `AL_PLAYING`, `AL_SEC_OFFSET` e ao ganho do listener e agora é uma entrada CTest; o `openal_bridge_regression` cobre a ABI e a allowlist de extensões contra um mock. O openal-info reporta ALC 1.1 com as extensões da Apple, além de `ALC Invalid Device`; suas contagens "0 Hz" e `0xFEFEFEFE` são fallbacks do próprio openal-info, não valores da Apple nem do ElfOnMac: `alcGetIntegerv` no OpenAL da Apple devolve `ALC_ATTRIBUTES_SIZE=0` e deixa os buffers de `ALC_FREQUENCY`/contagem de fontes intactos (a sonda smoke afirma os buffers intactos). |
| VA-API | `vainfo` (display X11 e DRM), `mpv --hwdec=vaapi` | PASSA: VA-API 1.24, "ElfOnMac VideoToolbox", H.264/HEVC/VP9/AV1/JPEG. O mpv registra `Using hardware decoding (vaapi)` e `VO: [gpu] ... vaapi[nv12]`; com `EOM_GPU_VERIFY=1` o resultado é `bad=0` e `max_diff=0` nos dois planos NV12. |
| Vulkan | `vulkaninfo --summary` e `vulkaninfo` completo (`--x11 --gpu`) | PASSA na enumeração de device e superfícies: device MoltenVK API 1.2.357, Apple M4 Pro, superfícies Xlib e XCB com 20 formatos. A ponte continua anunciando apenas o conjunto WSI filtrado (8.7). |
| ffplay | `/usr/bin/ffplay`, decodificação por software vs `-hwaccel vaapi` | Decodificação por software + janela SDL funciona. `-hwaccel vaapi` falha antes de decodificar porque o ffplay inicializa um renderer Vulkan (`Device creation failure: VK_ERROR_INITIALIZATION_FAILED`), a mesma limitação do hwcontext Vulkan do FFmpeg 9.1 registrada em 8.7; não é uma falha da VA-API do ElfOnMac. |

Correção do shim GLES2: o `es2gears_x11` saía com 127 e `Error relocating
/usr/bin/es2gears_x11: glGetProgramInfoLog: symbol not found` (também
`glGetShaderInfoLog` e `eglCreatePixmapSurface`). O `gl_shim.c` agora encaminha
as duas entradas de info-log e o `egl_shim.c` exporta
`eglCreatePixmapSurface` (devolve `EGL_NO_SURFACE`: este shim apresenta em uma
janela X11 e não tem backing de pixmap). Nenhuma outra mudança foi necessária
para o app rodar.

#### Auditoria do roadmap X11

| Item | Estado | Evidência |
|---|---|---|
| Readback PBO assíncrono | Implementado, ligado por padrão | `src/lib/eom/bind/graphics/opengl.c:459-466` (anel de dois slots), `:499-539` (sondagem), `:639-666` (fence + map), `:710-745` (usado por `hw_present`). Medido `[GL-PBO] enabled fence=glFenceSync` no es2gears_x11; `EOM_PBO=0` cai no caminho bloqueante (sem linha `[GL-PBO]`) e ainda apresentou 5.400 quadros em 8 s (~675 FPS) por `xshm-fd` com 0 erros. |
| Presenter MIT-SHM / XCB fd | Implementado e testado | `src/lib/eom/bind/graphics/x11_present.c:420-461` (`xcb_shm_create_segment` / `xcb_shm_attach_fd`), `:535-557` (drenagem de completion, reuso ritmado por sync), `:806-851` (present). O `x11_present_regression` verifica 1080p pelo transporte fd e agora também o caminho SysV forçado (`EOM_SHMFD=0` -> `backend=xshm` em 320x240). O estado de completion do XCB agora é registrado a partir da primeira completion real (`:104-110`, `:535-556`); antes era assumido no setup enquanto as métricas mostravam `completion=-1`. |
| Confiabilidade do GLX nativo | Opt-in; determinístico no display principal, dependente do ambiente nos demais | `src/lib/eom/bind/graphics/glx_backend.c` (overlay + espera limitada por `IsViewable`, trace por swap, `XSync` depois do swap). A medição é a captura do WindowServer, não o back buffer do GL: um frame magenta estava na tela enquanto `glReadPixels` do drawable de janela visível devolvia `0x000000`. O glxgears exibiu em 12/12 execuções com a janela no display Retina principal, 6/12 no posicionamento padrão da raiz X (0,0) no display secundário 1x (3/8 e 1/8 em duas outras séries lá). `glx_native_regression` afirma o caminho do overlay por captura (>=500 pixels magenta) e sai 77 sem display/captura; ele posiciona a janela de teste no display principal (calculado da união de displays do CoreGraphics, com override por `EOM_GLX_TEST_X/Y`) e passou 5/5 execuções CTest consecutivas com `magenta=0->49152 gained=49152`. A perda no display secundário continua sendo comportamento do WindowServer/XQuartz: o overlay está viewable e o swap termina sem erro X, então o código de dimensionamento/posicionamento do overlay não pode corrigir isso; remedido em 2026-12-22 (8.13) com o hint de posição: 12/12 em um display secundário 1x virtual, os 6/12 físicos não foram reproduzidos. |
| WSI virtual do Vulkan | Implementado e testado no que a ponte consegue honrar | `src/lib/eom/bind/graphics/vulkan.c`: anel de staging por swapchain (um fence por slot); o caminho X11 lê a imagem de volta e entrega ao presenter X11. Uma única swapchain X11 anexa os waits do present à cópia (sem submissão vazia extra) e o readback BGRA vai ao presenter como ARGB32 sem conversão RGBA; `EOM_PRESENT_METRICS=1` reporta a divisão. Lotes de present consomem cada semáforo de espera exatamente uma vez (deduplicados), preenchem `pResults` por swapchain, agregam com a precedência do Vulkan, validam cadeias pNext limitadas e filtram/rejeitam modos shared-presentable-image. O `vulkan_present_regression` (CTest de host, shim + ponte + MoltenVK reais, 77 sem ICD/Metal) passa 21 verificações: filtragem e rejeição de modos shared, acquire, present com semáforo de espera, um semáforo compartilhado por duas swapchains, dois semáforos, `pResults`, aceitação de hints pNext e rejeição de arrays aninhados para as quatro estruturas modeladas, feature bits de present wait/id mascarados, entry points `vkGetSwapchainStatusKHR`/`vkWaitForPresentKHR` ausentes, índices de imagem, acquire com timeout zero, OUT_OF_DATE no resize, aposentadoria da swapchain antiga e teardown sem `vkDeviceWaitIdle`. Ainda não suportado: imagens shared-presentable, present wait/id e repasse de hints de timing ao host (as extensões nunca são anunciadas, nem pelo hook de debug `EOM_VULKAN_EXTRA_EXTENSIONS`). O MoltenVK entrega drawables extras além das imagens enumeradas, então um timeout determinístico de acquire não é testável. Medido com `EOM_PRESENT_METRICS=1`: execução estrita `frames=11 ring=11/11 fold_waits=7 consume_waits=2 copy_wait_ms=0.50 present_ms=0.02 x11_ms=0.00 total_ms=0.56 pixel_mb=0.2`; execução de resize `frames=12 ring=12/12 fold_waits=8 consume_waits=2 copy_wait_ms=0.35 present_ms=0.01 x11_ms=0.00 total_ms=0.38`. O caminho com staging espera só o fence da própria submissão; o `vkQueueWaitIdle` restante é o fallback de alocação sem anel, e o readback imagem->buffer é exigido pelo presenter X11. |

### 8.9 hwdec VA-API Vulkan nos dois ICDs, tempo de vida do fd de import e resize da WSI

Medido em 2026-12-21 na máquina da seção 1, mpv 0.42 / libplacebo 7.387, com a
abertura KissXsis 960x720 H.264.

#### Contrato de importação

- Os nomes de memória externa de 8.7 são anunciados apenas quando o host tem
  um transporte para a importação. Dois transportes estão implementados:
  IOSurface via `VK_EXT_metal_objects` (MoltenVK) e o plano decodificado
  aliasado como memória de host via `VK_EXT_external_memory_host`
  (KosmicKrisp).
- `vkGetMemoryFdPropertiesKHR`, `vkAllocateMemory` e `vkGetMemoryFdKHR`
  aceitam os tipos de handle `OPAQUE_FD` e `DMA_BUF` apenas para fds
  `eom_drm_descriptor` produzidos por este processo. Fds comuns/estrangeiros,
  magic inválido, descritores de device e de outro pid continuam rejeitados
  com `VK_ERROR_INVALID_EXTERNAL_HANDLE`.
- Uma memória importada assim pode ser exportada de volta com
  `vkGetMemoryFdKHR` (`OPAQUE_FD` ou `DMA_BUF`): o fd devolvido é um descritor
  com token pertencente à `VkDeviceMemory`, então o round-trip import ->
  export -> `vkGetMemoryFdPropertiesKHR`/import funciona e `vkFreeMemory`
  invalida o token. Exportar uma memória que não foi importada, ou um import
  de payload de CPU, retorna `VK_ERROR_INVALID_EXTERNAL_HANDLE`.
- Nenhum outro tipo de handle externo tem representação no convidado. Objetos
  Metal (IOSurface, MTLBuffer/Heap/Texture) e ponteiros de host são nomes
  dentro do processo do host para os quais um convidado Linux não tem ABI, e
  handles Win32/D3D, Android, Zircon e RDMA não existem neste host.
  `OPAQUE_FD`/`DMA_BUF` sobre o descritor ElfOnMac é portanto o conjunto
  honesto completo; nada além disso é anunciado ou aceito.
- Só `DRM_FORMAT_MOD_LINEAR`, imagens de um plano R8/R8G8 e descritores NV12
  são importáveis. Imagens NV12 multi-plano do convidado são virtuais (duas
  imagens de plano no host) e suportam bind, visões por plano, barreiras,
  clears, cópias buffer<->imagem e imagem->imagem por plano e o layout de
  subrecurso por plano; uma visão COLOR combinada e blits retornam
  `VK_ERROR_FORMAT_NOT_SUPPORTED` (a visão combinada só pode ser amostrada
  por uma conversão Y'CBCR que o shim não expõe, e o blit de formatos
  multi-plano é proibido pela especificação; veja 8.7). Outros
  modificadores, tipos de handle e formatos também retornam
  `VK_ERROR_FORMAT_NOT_SUPPORTED` nas consultas de formato ou na criação da
  imagem.
  `vkGetImageDrmFormatModifierPropertiesEXT` reporta LINEAR para imagens
  importadas via DRM e `VK_ERROR_FORMAT_NOT_SUPPORTED` caso contrário.
- O transporte por ponteiro de host é uma imagem linear ligada ao plano do
  CVPixelBuffer. Pitch medido: 960 para o plano Y 960x720 e 960 para o plano
  UV 480x360, ou seja, exatamente a largura do plano; as linhas batem sem
  repack.

#### Comandos mpv verificados

Nos dois ICDs, com um quadro extraído e sem `hwdec-copy`:

```text
Using hardware decoding (vaapi).
VO: [gpu] 960x720 => 1280x720 vaapi[nv12]
```

O screenshot da janela `vo=gpu` no KosmicKrisp é idêntico ao do MoltenVK
(PSNR inf), e `gpu-next` no KosmicKrisp contra `vo=gpu` no MoltenVK dá 49,6 dB
(escala/dither diferentes, mesmo conteúdo).

#### Tempo de vida do fd de importação

O libplacebo documenta o fd em `VkImportMemoryFdInfoKHR` como tendo a posse
transferida para o driver, faz `dup` dele para o slab e nunca fecha o dup. A
ponte agora fecha esse fd quando o `VkDeviceMemory` é destruído, protegida
pelo device/inode registrados e por outros registros de importação vivos.
Medido em reprodução em loop: antes da correção o processo convidado tinha
527 fds de descritor apoiados por 11 arquivos após 6 s; depois fica em 11-13
durante toda a execução. O fd mestre da exportação VA continua em cache por
superfície e é fechado com ela (`export_fd = -1` depois do close).

#### Resize da janela

O `vkgears` abortava quando o window manager mudava a janela de 301x303 para
302x303 (`Assertion failed: result == VK_SUCCESS (../src/vulkan/vkgears.c:
main: 1466)`) porque o acquire retornava OUT_OF_DATE.

A política padrão agora mantém as imagens válidas da swapchain e as apresenta
escaladas para a janela (vizinho mais próximo, mesmo layout de 4 bytes),
retornando SUCCESS. `EOM_VK_WSI_STRICT=1` restaura OUT_OF_DATE no acquire e no
present; o `vulkan_present_regression` roda com ela e o novo
`vulkan_resize_regression` roda o mesmo binário no modo padrão. O `vkgears`
sobreviveu a quatro resizes (500x400, 700x500, 400x300, 800x600) e continuou
apresentando (5680 quadros em 5 s após o último resize, sem asserção).

#### Limite da versão da API

O KosmicKrisp reporta API de device 1.4. O libplacebo então usa entry points
core 1.3/1.4 (`vkQueueSubmit2`, `vkCmdPipelineBarrier2`, host image copy) que o
shim não fornece, e o stub genérico de no-op os engolia: o primeiro quadro era
preto e o processo travava em poll de um semáforo de timeline. A ponte agora
reporta no máximo 1.2 (o subconjunto de entry points que implementa) em
`vkGetPhysicalDeviceProperties`/`Properties2`. Com o limite, o KosmicKrisp
apresenta o mesmo vídeo de um quadro que o MoltenVK (PSNR 95 dB).

A suíte completa é 77/77 com `ctest --test-dir build --output-on-failure`.

### 8.10 Profundidade do EGL/GLES2 e resize do drawable (regressionados)

Dois defeitos do caminho EGL/GLES2 foram encontrados com sondas de convidado:

- O FBO de core profile criado para o EGL tinha textura de cor mas nenhum anexo
  de profundidade, embora `eglGetConfigAttrib(EGL_DEPTH_SIZE)` já devolvesse 24.
  Por isso `GL_DEPTH_TEST` sempre passava e cenas ES2 3D (`es2gears`) desenhavam
  na ordem de submissão. O `core_fbo_ensure()` em `opengl.c` agora anexa um
  renderbuffer `GL_DEPTH_COMPONENT24`; com `ELFONMAC_DEBUG` a ponte imprime
  `depth_attach=36161` (`GL_RENDERBUFFER`). O `glClear` agora encaminha a máscara
  do chamador em vez de sempre limpar cor e profundidade.
- O FBO de core mantinha o tamanho do `eglMakeCurrent`. Depois de um resize da
  janela X11 o `glViewport` do app era encaminhado, mas o FBO continuava
  pequeno, e o presenter reanexava seus segmentos SHM a cada quadro porque
  comparava o tamanho do quadro com o da janela. A ponte agora acompanha o
  drawable X11 em `glViewport`/`eglSwapBuffers` (`core_resize`, sem tocar no
  viewport do app), atualiza a geometria de janela em cache para rastrear
  resize, e o presenter só reconfigura quando um quadro é maior que seu buffer
  de transporte. A troca de segmentos também removeu a espera `GetInputFocus`
  de anel cheio que podia bloquear o `es2gears_x11` indefinidamente no
  transporte fd via XCB (medido após a correção: 14.700 quadros em 12 s,
  `waits=380`, sem travamento).

CTest (sondas de convidado compiladas com zig; `SKIP_RETURN_CODE 77` sem
display):

- `gles_depth_regression`, pbuffer EGL headless: `EGL_DEPTH_SIZE=24`; o desenho
  de controle sem depth test deixa o quad distante posterior vermelho, e com
  depth test o pixel central continua verde (`0,255,0,255`) depois de desenhar
  o quad distante; um `glClear` só de cor preserva a profundidade, e
  `glDepthMask(FALSE)` suprime escritas de profundidade (o segundo quad de
  profundidade igual só vence então).
- `gles_resize_regression`, janela X11 override-redirect redimensionada de
  200x200 para 400x300: o viewport do app sobrevive ao swap e um pixel em
  (350,250), fora do FBO antigo, lê verde.

ES3 agora é servido pela mesma ponte: a config EGL anuncia
`EGL_OPENGL_ES3_BIT_KHR`, `eglCreateContext` aceita
`EGL_CONTEXT_CLIENT_VERSION=3` (e o atributo de versão minor) e
`eglQueryContext` devolve isso, e `libGLESv2.so.2` exporta o conjunto de entry
points core do ES3. Argumentos inteiros/ponteiro vão verbatim; entry points com
float escalar têm protótipos exatos; `glClearDepthf`/`glDepthRangef` mapeiam
para as formas desktop. Shaders `#version 300 es` passam pelo tradutor
ES-para-desktop existente, e `glTexStorage2D` resolve para o
`GL_ARB_texture_storage` do host. `gles3_regression` (pbuffer EGL headless)
verifica os bits de config/contexto, VAOs, sampler objects, `glTexStorage2D` +
`glTexSubImage2D`, `glClearBufferfv`, e amostra uma textura 2x2 em quatro
pontos com as cores esperadas.

Multisampling agora é oferecido pela config EGL: o shim anuncia três configs -
single-sample (id 1; padrão e fallback), 2x (id 2) e 4x (id 3) - ordenadas
conforme a EGL 1.5 (menos sample buffers primeiro, depois mais samples), com
`EGL_SAMPLES`/`EGL_SAMPLE_BUFFERS` respondidos por config em
`eglGetConfigAttrib` e `eglQuerySurface`. As contagens são casadas como mínimos,
então um pedido de 0 samples continua recebendo a config single-sample (ela é a
primeira), um pedido de 3x é servido pela config 4x, e um pedido acima do
`GL_MAX_SAMPLES` do host não casa com nada, permitindo o fallback do app. As
configs 2x/4x são suportadas por um FBO multisample da ponte (renderbuffers de
cor RGBA8 e profundidade 24 bits, limitados ao `GL_MAX_SAMPLES`, 4 neste host)
para onde o framebuffer default do app aponta; `hw_present` e leituras diretas
do framebuffer default o resolvem com um blit para a textura de apresentação
single-sample antes, e `glGetIntegerv(GL_SAMPLES)` reporta 4 enquanto ele está
corrente. Se os renderbuffers multisample não puderem ser alocados, a ponte
mantém o FBO single-sample.

A sonda ES3 (`gles3_regression`, pbuffer EGL headless) verifica as regras de
anúncio/seleção de config, o anexo renderbuffer 4x, a cor exata da primitiva da
frente após o blit de resolve do app (quad azul sobre triângulo verde sobre
vermelho), que a borda diagonal mantém 100 pixels parcialmente cobertos (0 no
controle single-sample), e o resolve implícito de uma leitura direta; ela
mantém também o caminho do app (`GL_MAX_SAMPLES=4`, um FBO 2x de renderbuffer
resolve para 64,128,191). `gles_msaa_present_regression` (janela; SKIP 77 sem
display) desenha a mesma cena numa superfície de janela 4x, troca duas vezes (a
leitura via PBO tem um quadro de atraso), lê a janela de volta com `XGetImage` e
verifica o quad azul da frente apresentado, o triângulo verde, o fundo vermelho
e 100 pixels de borda misturados, ou seja, o resolve chega à janela apresentada.

ES 3.1 não é oferecido: um pedido de
contexto 3.1 é limitado a 3.0 e nenhum de `glDispatchCompute`,
`glMemoryBarrier`, `glShaderStorageBlockBinding`,
`glTexStorage2DMultisample` ou `glBindVertexBuffer` é exportado, porque a
ponte é GL 4.1 de desktop (sem compute shaders, SSBOs ou image load/store).

A sonda multisample expôs um defeito de ABI de argumentos no forwarder GL
universal: o toolchain do convidado (zig, aarch64 musl) coloca argumentos de
32 bits da stack em slots de 8 bytes, enquanto o host Darwin empacota dois por
slot. O forwarder move slots crus, então `glBlitFramebuffer`,
`glTexSubImage3D` e `glCompressedTexSubImage3D` perdiam seus argumentos de 32
bits na stack. Agora eles encaminham esses argumentos pré-empacotados, que é o
layout que a ABI do host lê.

A saída GL do VLC expôs um defeito de anúncio de capacidade: a string de
extensões do perfil core omitia `GL_ARB_texture_non_power_of_two`, então o VLC
preenchia texturas para potência de dois e ajustava `GL_UNPACK_ROW_LENGTH` para
`pitch * tex_width / visible_pitch`. Para um plano de vídeo de 320 de largura
(pitch 384) enviado a uma textura de 512, isso dá 614, ou seja, cada linha
começa 230 bytes depois da real; texto de OSD/legenda e quadros decodificados
em software saíam cisalhados, enquanto a saída `xcb_x11` (sem upload GL)
continuava nítida. Anunciar NPOT - capacidade real do Apple GL 2.0+, core no
4.1 - faz o VLC usar tamanhos exatos. Medido no mesmo clipe H.264 de 4 s
antes/depois: plano Y 512x256 com row length 614 -> 320x240 com row length 384;
subpicture 128x32 RGBA com row length 237 -> 69x17 com row length 128. A saída
GL do VLC 3.0.23 então renderiza o texto da legenda e os quadros decodificados
em software corretamente (dumps de quadro), e a saída GL VA-API mantém as cores
corretas. `gl_rowlen_regression` cobre a string de capacidade e uploads com
pitch padding para RGBA e GL_RED em nível de pixel (SKIP 77 sem display).

### 8.11 Saída GL do VLC: superfícies P010 do pool e fallback de 10 bits

O `glconv_vaapi_x11` do VLC 3.0.23 pede `VA_RT_FORMAT_YUV420_10BPP` (P010)
sempre que a saída do decodificador é de 10 bits. O shim rejeitava esse pool,
então a saída de vídeo morria antes de o decodificador poder cair para software:

```text
[glconv_vaapi_x11 gl error: vaCreateSurfaces: the requested RT Format is not supported
main video output error: video output creation failed
```

O `vaCreateSurfaces` agora aceita `VA_RT_FORMAT_YUV420` (NV12) e
`VA_RT_FORMAT_YUV420_10` (P010) com o `VASurfaceAttribPixelFormat`
correspondente; outros RT formats (`YUV422`, `RGB32`, ...) continuam
retornando `VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT`, e um PixelFormat
incompatível retorna `VA_STATUS_ERROR_ATTR_NOT_SUPPORTED`. Superfícies P010 são
alocações reais de dois planos com 16 bits (o dobro dos bytes do NV12, pitch
`2 * width`, offset do chroma `2 * width * height`): `vaDeriveImage` devolve uma
imagem P010, `vaExportSurfaceHandle` devolve camadas R16/GR32 na exportação
separada (ou uma camada P010 com dois planos quando composta),
`vaAcquireBufferHandle` carrega o payload P010, `vaPutImage`/`vaGetImage`
copiam linhas de 16 bits, e a importação EGL liga R16/GR32 a
`GL_R16`/`GL_RG16`.

A decodificação de 10 bits continua não implementada - a ponte VideoToolbox só
produz NV12 de 8 bits - e escrever um quadro NV12 em armazenamento P010 é
recusado com `VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT` em vez de corromper o
quadro. Com a alocação do pool funcionando, a inicialização do hwaccel do VLC
falha de forma limpa e o VLC cai para o decodificador de 10 bits em software.
Medido com um padrão de teste HEVC Main10 320x240: o vout foi recriado como
`I0AL`, `Received first picture` apareceu no log, e a janela X11 capturada
mostrou os quadrantes esperados verde/branco/vermelho/azul. Para H.264 de
8 bits o caminho GL via VA-API continuou ativo e o mesmo padrão de quadrantes
estava correto na janela capturada.

`va_surface_formats_regression` (sonda de convidado em Python) cobre criação,
derivação, camadas de exportação e layout de planos das superfícies NV12 e
P010, o roundtrip put/get de 16 bits, descritor e payload do buffer handle, e
as rejeições de YUV422/RGB32 e de atributo incompatível. A suíte completa é
77/77 com `ctest --test-dir build --output-on-failure`.

### 8.12 Travamento do VLC no encerramento após a reprodução

Este não é um defeito de gráficos. Com `-I dummy --play-and-exit
--vout=dummy` (e também com `--aout=dummy`) o VLC 3.0.23 termina a
decodificação e trava no teardown; `-vvv` termina com:

```text
main input debug: waiting decoder fifos to empty
main libvlc debug: exiting
main playlist debug: deactivating the playlist
main playlist debug: incoming request - stopping current input
```

Amostrar o processo no travamento mostra a thread principal em
`rt_sigtimedwait` para `{SIGHUP,SIGINT,SIGQUIT,SIGTERM}`, a thread da playlist
em `playlist_Deactivate` esperando `input_dead`, a thread de input em
`input_DecoderDelete` fazendo join de um decodificador, e esse decodificador
parado no futex da condvar privada da musl (`vlc_fifo_Wait` em
`DecoderThread`) com um cancelamento pendente e estado de cancelamento
`PTHREAD_CANCEL_MASKED`.

Causa raiz: a musl implementa `pthread_cancel` com um sinal de tempo real
interno (`SIGCANCEL` = 33) que precisa fazer a syscall bloqueante da thread
alvo retornar `EINTR`. O ElfOnMac enfileira os sinais RT sozinho e os carrega
por uma ponte de handler `SIGEMT`. Depois que o handler de cancelamento da
musl roda, ele mascara `SIGCANCEL` e o re-levanta, e o carrier não consegue
mais rodar um handler para ele. Quando o cancelamento era pedido com o
decodificador já parado, o futex nunca retornava: a musl nunca chegava ao
seu tratamento de cancelamento e o `vlc_testcancel()` depois do
`vlc_fifo_Wait` nunca rodava. Um despertar espúrio limitado
(`EOM_COND_POLL_MS`) escondia o defeito deixando a espera retornar;
restringi-lo a `libvlccore.so.9.0.1+0x4cab8` identificou essa espera.

Correções na camada de futex (`src/lib/eom/proc/threading.c`):

- o tid Linux da thread que espera é gravado no waiter, e um `SIGCANCEL`
  enviado a outra thread interrompe diretamente a sua espera de futex mais
  interna (palavra de despertar + wake), como o `EINTR` do kernel, em vez de
  depender da entrega do sinal carrier;
- `eom_futex_interrupt` só usa primitivas async-signal-safe: nada de
  `getenv`/`stdio` (o `getenv` da libsystem pega um lock que o código
  interrompido pode ter, o que abortava o novo teste de stress com
  `os_unfair_lock` recursivo);
- no Darwin arm64 o waiter dorme na própria palavra ulock, cujo despertar o
  kernel verifica atomicamente com o sono, então uma interrupção que cai
  entre a última checagem de flag e o sono não se perde.

Medido após a correção, sem `EOM_COND_POLL_MS`: 9/9 execuções saíram com 0
em 6,9-7,3 s (8 execuções simples e uma com `--aout=dummy`). Antes da
correção o mesmo comando nunca saía em 20 s (8 execuções simples
consecutivas mortas pelo timeout, além das variantes com debug/watchdog).
`vlc_shutdown_regression` roda o player sem o poll e pula (77) quando o
rootfs ou o clipe não existe; `futex_interrupt_regression` é o teste de
stress de host para a corrida entre interrupção e sono.

### 8.13 Apresentação GLX: posicionamento da janela, instrumentação da captura e um display secundário 1x

Medido em 2026-12-22 no host da seção 1. Um display secundário 1x virtual
(`CGVirtualDisplay`, 1280x800 em (-1280,0), visível ao
`CGGetActiveDisplayList` e ao XQuartz como parte de uma raiz X de 2792x949)
foi adicionado ao lado do display Retina embutido (1512x982 pontos, backing
2x), para medir de novo a questão do display secundário.

- **Posicionamento:** o quartz-wm ignora a posição do `XCreateWindow` de uma
  janela top-level normal; toda execução caía no canto superior esquerdo do
  display principal. A regressão agora define `USPosition|PPosition`, que o
  quartz-wm respeita: raiz X `(80,80)` -> janela macOS `(-1200,113)` no
  display virtual, raiz X `(1360,80)` -> `(80,113)` no display principal.
- **Lado do cliente:** o trace do swap agora reporta o tamanho da raiz X, a
  tela e a posição absoluta na raiz da janela do convidado e do overlay. Em 30
  swaps consecutivos o overlay e o pai estavam na mesma coordenada da raiz,
  ambos `IsViewable`, com `xerror=0` e swaps de 3,8-10,5 ms (ritmados pelo
  vsync). O cliente troca um frame em um drawable visível.
- **Lado do WindowServer:** a captura de janela (`screencapture -l`,
  decodificada com ImageIO) mostrou o frame magenta em 12/12 execuções no
  display Retina principal (49.152 pixels magenta = 256x192, a janela 128x96 a
  2x) e em 12/12 execuções no display virtual 1x (12.288 = 128x96 a 1x). Os
  6/12 medidos antes em um display secundário físico **não foram
  reproduzidos**; neste display virtual nem "secundário" nem "1x" sozinhos
  perdem frames. O caminho de scanout/composição de um display físico pode
  diferir de um virtual, então isso não refuta o número anterior - apenas não
  o reproduz.
- **Fonte da captura:** o `CGWindowListCreateImage`, resolvido em runtime
  (obsoleto no SDK), bloqueia no proxy do ScreenCaptureKit e devolve uma
  imagem da janela sem o conteúdo GLX (magenta=0 depois de mais de 2 minutos,
  enquanto o `screencapture` da mesma janela devolve o frame). A regressão
  mantém o `screencapture` como captura do WindowServer.
- **Regressão:** o `glx_native_regression` identifica o display de cada janela
  XQuartz capturada pela lista de displays do CoreGraphics (bounds, flag de
  display principal, escala de backing) e mapeia a posição da raiz X com o
  deslocamento medido (a raiz X cobre a união dos displays abaixo da barra de
  menus). Ele afirma pelo menos 500 pixels magenta só no display principal e
  sai 77, reportando a medição, em displays secundários.

Permissão de gravação de tela é um pré-requisito do ambiente. Nesta sessão uma
captura disparada de dentro do processo de teste devolveu uma imagem toda preta
enquanto um `screencapture` externo da mesma janela exibida devolveu o frame
completo; a regressão então reporta `SKIP: WindowServer capture is blank` e sai
77 em vez de afirmar algo falso. Nesse estado a suíte CTest fica em 76 aprovados
mais o `glx_native_regression` pulado.

### 8.15 Matriz de benchmark do presenter (p50/p95/p99)

`build/tests/x11_present_test` agora registra o tempo por frame e imprime
p50/p95/p99 além da média. Duas execuções consecutivas na máquina da seção 1,
ring=2 salvo indicação, 24-120 frames por tamanho após warm-up; os números são
tempos de enfileiramento/backpressure de `eom_x11_present_window_fmt`, não
latência até a tela. São impressos, nunca asseridos.

| Resolução | Transporte | p50 ms (run1/run2) | p95 ms | p99 ms | MiB/s |
|---|---|---|---|---|---|
| 1280x720 | xshm-fd | 1.290 / 1.526 | 6.692 / 6.245 | 7.059 / 7.001 | 1221.8 / 1175.8 |
| 1280x720 | xputimage | 3.301 / 3.292 | 6.830 / 6.616 | 23.556 / 6.691 | 749.8 / 825.7 |
| 1920x1080 | xshm-fd | 9.994 / 10.079 | 11.700 / 11.978 | 23.097 / 25.249 | 783.3 / 772.9 |
| 1920x1080 | xshm-fd ring3 | 10.274 / 10.326 | 11.634 / 11.546 | 11.955 / 12.048 | 761.7 / 758.1 |
| 1920x1080 | xputimage | 9.684 / 9.566 | 15.329 / 14.293 | 16.151 / 15.511 | 834.5 / 862.9 |
| 2560x1440 | xshm-fd | 10.134 / 10.044 | 11.122 / 10.926 | 11.613 / 11.754 | 1382.8 / 1421.4 |
| 2560x1440 | xputimage | 9.415 / 9.900 | 14.572 / 14.127 | 22.721 / 16.857 | 1513.2 / 1479.8 |
| 3840x2160 | xshm-fd | 10.338 / 10.380 | 11.597 / 11.789 | 11.618 / 12.224 | 2996.7 / 3012.4 |
| 3840x2160 | xputimage | 9.910 / 10.182 | 10.639 / 15.353 | 14.670 / 16.139 | 3328.7 / 3168.9 |

Leitura das medições:

- 720p é o único tamanho em que o transporte é o gargalo: o MIT-SHM corta a
  mediana pela metade (1,3-1,5 ms contra 3,3 ms) e mantém o p99 em ~7 ms.
- De 1080p para cima o p50 é ~10 ms nos dois transportes: o anel limitado
  espera o XQuartz/WindowServer consumir a imagem, então remover o payload do
  protocolo não remove a cópia do servidor. O XPutImage não é mais lento na
  mediana aí, mas seu p95 é consistentemente maior (14-15 ms contra 11-12 ms).
- Os picos de p99 do ring=2 em 1080p (23-25 ms) não apareceram com ring=3
  (12 ms) nas duas execuções; o p50 não muda. É a razão medida para manter
  dois slots como padrão e três como opção, não uma afirmação geral de
  latência.
- 4K não é mais lento que 1440p porque o que limita o laço é o anel, não a
  taxa de pixels.

### 8.16 `vaPutSurface` para drawables X11

A vtable do driver não tinha `vaPutSurface`, mas a libva-x11 a chama
incondicionalmente: um convidado usando a API legada de apresentação
desreferenciava NULL. Agora ela está implementada e coberta por
`va_put_surface_regression`.

- O shim valida a superfície e os retângulos (`srcw/srch = 0` significa a
  superfície inteira; destino zero é
  `VA_STATUS_ERROR_INVALID_PARAMETER`), recusa P010 com
  `VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT`, registra a superfície no host e
  envia um pedido `EOM_VIDEO_PRESENT_SURFACE` (ABI de vídeo 5). Retângulos de
  clip e flags de desentrelaçamento são aceitos e ignorados (o servidor X
  recorta o desenho).
- O host converte NV12 para BGRA (BT.601 faixa limitada, ou BT.709 quando o
  frame decodificado traz `kCVImageBufferYCbCrMatrix_ITU_R_709_2`), escala em
  nearest-neighbour para o retângulo destino e apresenta pelo transporte X11
  compartilhado no offset pedido (MIT-SHM quando anexado, XImage/XPutImage
  reutilizável caso contrário).
- Medido: `va_put_surface_regression` cria uma janela X11 real, preenche uma
  superfície NV12 64x64 (Y=81 U=90 V=240 -> vermelho) e verifica com
  `XGetImage` uma apresentação da janela inteira, uma 32x32 em (16,16) que
  deixa o resto da janela intacto, a rejeição de destino zero e a rejeição de
  P010: `PASS (0 failures)`.
- Limitação: é uma conversão de cor na CPU alimentando o transporte X11, não
  o caminho de interop de GPU; a apresentação é recortada pela janela.

Com a nova regressão a suíte tem 78 testes: 77 passaram mais
`glx_native_regression`, que é pulado quando a captura do WindowServer vem
em branco (8.13).

### 8.17 Apresentação nativa Cocoa/Metal verificada (D4)

O caminho de janela nativa (`VK_EXT_metal_surface` com `pLayer` NULL, em que o
próprio ElfOnMac cria a NSWindow e a CAMetalLayer) agora tem regressão de ponta
a ponta: `vulkan_native_present_regression`, o mesmo binário
`vulkan_present_test` com `EOM_VK_NATIVE_TEST=1`. Ele cria a janela, uma
swapchain real nela, limpa uma imagem adquirida para magenta na GPU
(`vkCmdClearColorImage`), apresenta, redimensiona a janela e recria a
swapchain.

Medido:

```text
[VK-PRESENT] native metal surface created                               PASS
[VK-PRESENT] native Cocoa window exists                                 PASS
[VK-PRESENT] native surface capabilities                                PASS
[VK-PRESENT] native surface presents on the graphics queue              PASS
[VK-NATIVE] window=14378 extent=1600x1200 images=2..3
[VK-PRESENT] native swapchain created                                   PASS
[VK-PRESENT] native swapchain images                                    PASS
[VK-PRESENT] native frame cleared and presented                         PASS
[VK-PRESENT] native window resized                                      PASS
[VK-NATIVE] after resize drawable=642x482 surface=642x482
[VK-NATIVE] acquire after resize=1000001003
[VK-PRESENT] native frame presented after resize                        PASS
[VK-PRESENT] PASS (0 failures)
```

- Pixels visíveis: uma captura do WindowServer da janela mantida aberta
  (`screencapture -l`, convertida com `sips` e contada por pixel) tem
  1.919.490 pixels magenta para a área de conteúdo 1600x1200 em 2x (uma
  execução com backing 1x: 477.942 pixels magenta para 800x600). A área de
  conteúdo é totalmente magenta; o resto da janela capturada é barra de
  título e sombra. É evidência por captura, não string de renderer.
- Resize: `eom_macos_window_resize()` muda o tamanho do conteúdo da NSWindow e
  o drawable da CAMetalLayer; a extensão da surface acompanha exatamente
  (drawable 642x482, surface 642x482, tamanho ímpar escolhido para diferir em
  qualquer escala de backing) e o próximo acquire retorna
  `VK_SUBOPTIMAL_KHR` (1000001003), não `OUT_OF_DATE` - o teste aceita os dois
  e recria a swapchain, que volta a apresentar.
- Corrigido durante o teste:
  `eom_macos_offscreen_metal_layer_is()` retornava verdadeiro para qualquer
  ponteiro quando a lista de layers offscreen era nil (mensagem a nil retorna
  0, que não é `NSNotFound`), então criar swapchain na view on-screen enviava
  `drawableSize` para uma NSView e levantava uma NSException.

A extensão continua interna ao ElfOnMac: um convidado Linux não pode fornecer
uma `CAMetalLayer` real, então o bridge ignora `pLayer` e é dono da janela. Um
app convidado só a alcança via `vkCreateMetalSurfaceEXT` do shim; ela não está
na lista de extensões de instância anunciada.

### 8.18 EGL sobre o backend GLX nativo: renderiza opt-in, apresentação não verificável aqui

O caminho EGL de window surface tenta o backend GLX nativo quando ele está
opt-in (`EOM_PRESENT=glx` ou `EOM_GLX_NATIVE=1`): `GL_OP_EGL_MAKECURRENT`
chama `native_make_current()` e `GL_OP_EGL_SWAP` chama `eom_glx_swap()`.

Primeira medição: os swaps tinham sucesso num overlay viewable (823 em 6 s, 0
erros X), mas todo draw retornava `GL_INVALID_OPERATION` (0x502) e o back
buffer GLX ficava preto. Dois caches do bridge são locais ao contexto mas eram
reutilizados na troca CGL/GLX:

- `resolve_gl_proc()` cacheava entry points pela vida do processo, então um
  nome resolvido no OpenGL.framework continuava ligado depois que o GLX ficava
  current (e o contrário);
- o VAO e o VBO de índices emulados foram criados no contexto CGL e seus nomes
  eram mapeados no contexto GLX.

Ambos agora são por backend: `gl_dispatch_aliases_refresh()` limpa o cache de
procs e `gl_emu_context_sync()` descarta o VAO/VBO emulados quando
`eom_glx_is_current()` muda; o VAO por trás do "bind 0" do app é criado
lazily no contexto atual (os nomes abandonados vazam uma vez por troca,
porque o contexto antigo não está mais current para apagá-los).

Depois da correção, `es2gears_x11` no backend GLX lê frames animados do back
buffer GLX (`EOM_PRESENT_VERIFY=1`, a cada 60 frames):

```text
verify frame=60  vp=300x300 nonblack=1340 colored=759 checksum=0x66abae762d7c42ef
verify frame=120 vp=300x300 nonblack=1340 colored=758 checksum=0xaebce8379f89efc0
verify frame=180 vp=300x300 nonblack=1340 colored=763 checksum=0xbcf5d3dcb0df3a45
```

A apresentação visível não pôde ser afirmada nesta sessão: a captura do
WindowServer de conteúdo GLX vem em branco aqui - a mesma limitação de
ambiente que faz `glx_native_regression` skipar (8.13) - tanto para o overlay
EGL quanto para o teste GLX puro. O readback do back buffer não é prova de
apresentação.

O caminho CGL/FBO continua sendo o padrão e o que tem evidência por captura
de pixels. EGL sobre GLX é opt-in, agora renderiza, e não é anunciado como
visualmente verificado até haver captura no display principal.

#### Semânticas EGL no caminho GLX (medidas)

`egl_glx_semantics_guest.py` (CTest `egl_window_semantics_regression`, e
`egl_glx_semantics_regression` com `EOM_PRESENT=glx`) cria uma janela X11, uma
window surface EGL e um contexto ES2, e mede os mesmos itens nos dois
backends:

| Item | CGL padrão | GLX opt-in |
|---|---|---|
| `EGL_WIDTH`/`EGL_HEIGHT` após `XResizeWindow` 200x150 -> 260x190 | 260x190 (acompanha) | 260x190 (acompanha) |
| `eglSwapInterval(1)` / `(0)` | aceito; swap mediano 0,55 / 0,54 ms - o present de pixels nunca espera vsync | repassado ao `glXSwapIntervalEXT`: swap mediano 5,9 ms (0) vs 8,3 ms (1) |
| consulta `EGL_SWAP_BEHAVIOR` | `EGL_BUFFER_DESTROYED` (0x3095) | igual |
| setar `EGL_SWAP_BEHAVIOR=PRESERVED` | recusado (0) | recusado (0) |
| `EGL_KHR_buffer_age` após um swap | anunciado; age 1 (0 após resize, 1 de novo após o próximo swap) | anunciado; age 0 (back buffer da janela indefinido) |
| handles de `eglCreateContext` | 0x1, 0x2 (share=0x1), 0x3 (share=None) | igual |
| visibilidade de objetos | ctx2 vê o shader de ctx1, ctx3 não, ctx1 mantém | igual |

Três defeitos do shim foram encontrados e corrigidos durante a medição:

- `eglQuerySurface(EGL_WIDTH/HEIGHT)` retornava 320x240 fixo para window
  surfaces; agora acompanha a geometria X11 viva (`XGetGeometry`).
- `EGL_SWAP_BEHAVIOR` retornava 0 (inválido) enquanto `PRESERVED` era aceito em
  silêncio; agora `DESTROYED` é reportado e `PRESERVED` é recusado.
- `EGLNativeDisplayType` era `int`, truncando o `Display *` para 32 bits e
  quebrando qualquer consulta X11 feita pelo EGL; agora é `void *`.

Cada contexto EGL agora tem um contexto CGL próprio (`CGLCreateContext` com o
pai como share quando um handle de share é dado) mais seu estado de
FBO/VAO/buffer age, trocado para os globais do bridge no make-current; o
`gles3_probe` agora pede o share group real em vez de depender do contexto
único antigo.

Limitações restantes: `eglSwapInterval` é aplicado (swap control do GLX no
drawable do overlay, `kCGLCPSwapInterval` no contexto CGL), mas o caminho de
present CGL é um put de pixels X11 e nunca espera vsync, então o intervalo não
tem efeito de pacing observável ali; buffer age só tem significado no caminho
CGL (o back buffer da janela GLX é indefinido após swap e o XQuartz não tem
extensão de buffer age do GLX).

## 9. Manifesto de capacidades por API

Medido nesta árvore na máquina da seção 1. "Suportado" significa que uma
regressão deste checkout o exercita; "parcial" significa que um subconjunto
documentado funciona e o resto é rejeitado ou ausente; "sem suporte"
significa que não há implementação. Os nomes de regressão são entradas do
CTest.

| API | Veredito |
|---|---|
| OpenGL (desktop) | suportado; apresentação GLX nativa opt-in |
| GLES | suportado (ES2/ES3); ES 3.1 sem suporte |
| VA-API | suportado para decode/export e `vaPutSurface` X11 |
| Vulkan | subconjunto suportado (WSI + import de descritor) |
| OpenCL | suportado; filas fora-de-ordem sem suporte |
| OpenAL | suportado |
| Apresentação X11 | suportada (MIT-SHM, fallback XPutImage) |

### OpenGL (desktop)
- Suportado: contexto GL 4.1 e renderização em FBO pela ponte do Apple GL,
  objetos de shader/programa/textura, readback e apresentação X11; criação de
  contexto GLX direto; import de textura IOSurface <-> CGL para o
  alvo/formato documentado; uploads com row length maior que a largura.
- Parcial: a apresentação GLX nativa em janelas do convidado é opt-in e
  determinística só no display Retina principal (o caminho
  WindowServer/XQuartz perde quadros no display secundário enquanto o swap em
  si termina com sucesso). O import de IOSurface no contexto GLX do backend
  retorna `kCGLBadValue` (10008). O import direto dos planos NV12 no GL é
  rejeitado, então quadros VA-API chegam ao GL por uma conversão Metal
  NV12 -> IOSurface BGRA.
- Sem suporte: verificar a saída do AppleGL por `XGetImage` (o backing store
  X11 não contém os pixels renderizados por GLX).
- Regressões: `glx_native_regression`, `gpu_interop_regression`,
  `gpu_cgl_share_regression`, `gl_rowlen_regression`,
  `x11_present_regression`.

### GLES (EGL + GLES2/GLES3)
- Suportado: configs EGL 1.5 (single-sample, MSAA 2x e 4x), entry points
  GLES2 e GLES3 traduzidos para GL 4.1 desktop, shaders ES3, anexo de
  profundidade, acompanhamento de resize do drawable, resolve do FBO
  multisample na apresentação.
- Parcial: só ES 3.0 (um pedido 3.1 é limitado e nenhum entry point de
  compute/SSBO/image load-store é exportado); `eglCreatePixmapSurface`
  retorna `EGL_NO_SURFACE`. O branch GLX nativo opt-in (`EOM_PRESENT=glx`)
  renderiza no back buffer GLX após a correção de objetos por contexto, mas a
  apresentação visível não pôde ser verificada neste ambiente (8.18); o
  bridge CGL/FBO continua sendo o padrão.
- Sem suporte: ES 3.1 e posteriores.
- Regressões: `gles_depth_regression`, `gles_resize_regression`,
  `gles3_regression`, `gles_msaa_present_regression`,
  `egl_pbuffer_regression`.

### VA-API
- Suportado: decode VA-API 1.24 (H.264/HEVC/VP9/AV1/JPEG) via VideoToolbox;
  alocação, derivação e put/get de superfícies NV12 e P010; export de
  superfície DRM PRIME 2/3; buffer handles de imagem; import EGL DMA-BUF do
  descritor exportado.
- Parcial: o armazenamento P010 existe mas a decodificação é só NV12 de 8
  bits (escrever NV12 em P010 é recusado); `vaPutSurface` atende apenas
  drawables X11, converte NV12 na CPU (escala nearest-neighbour, sem
  desentrelaçamento) e recusa P010 - um drawable DRM retorna
  `VA_STATUS_ERROR_UNIMPLEMENTED` porque o dispositivo DRM virtual não tem
  caminho de framebuffer/scanout; o fd exportado é um descritor ElfOnMac,
  não um DMA-BUF Linux genérico.
- Regressões: `va_prime_export_regression`,
  `va_buffer_handle_regression`, `va_surface_formats_regression`,
  `va_put_surface_regression`, `egl_dmabuf_import_regression`,
  `va_nv12_metal_regression`.

### Vulkan
- Suportado: subconjunto de device/fila/command buffer/sincronização, WSI
  Xlib/XCB e apresentação de swapchain pelo MoltenVK (ou KosmicKrisp),
  import de IOSurface BGRA via `VK_EXT_metal_objects`, alias de plano
  decodificado via `VK_EXT_external_memory_host`, imagens NV12
  multiplano virtuais (bind, plane views, barreiras, clears,
  buffer<->image, cópias de imagem por plano, layout por plano), re-export de
  memória lastreada por descritor, tratamento de resize, apresentação em
  surface Cocoa/Metal nativa com saída visível verificada (8.17, extensão
  interna ao ElfOnMac).
- Parcial: a API do device é limitada a 1.2 (o subconjunto de entry points
  implementado); só as extensões filtradas de WSI + import de descritor são
  anunciadas; a imagem de plano NV12 é um snapshot tirado no bind.
- Sem suporte (rejeitado, com motivo): views COLOR combinadas de NV12
  multiplano (o único uso legal precisa de uma conversão Y'CBCR de sampler que
  o shim não expõe), blits em formatos multiplano (proibidos pela spec),
  imagens shared-presentable (o motor de apresentação nunca compartilha a
  imagem do convidado), present wait/id (o presenter X11 não tem retorno de
  timing de apresentação), handles externos de fence/semaphore e de buffer,
  DMA-BUF genérico, modificadores não lineares.
- Regressões: `vulkan_dispatch_regression`, `vulkan_import_regression`,
  `vulkan_present_regression`, `vulkan_resize_regression`,
  `vulkan_native_present_regression`, `vulkan_prime_guest_regression`,
  `vulkan_shim_regression`, `gpu_vulkan_interop_regression`.

### OpenCL
- Suportado: consulta de plataforma/device, contextos, filas em ordem,
  buffers, sub-buffers, imagens com enqueue read/write, programas, kernels e
  eventos: saída de evento em todo enqueue, listas de espera,
  `clWaitForEvents`, `clGetEventInfo` (fila/contexto traduzidos para tokens do
  convidado), retain/release com contagem visível ao convidado, user events,
  profiling em filas `CL_QUEUE_PROFILING_ENABLE`.
- Parcial: callbacks de contexto/build são descartados (callbacks do
  convidado não podem rodar na thread do framework do host);
  `clGetExtensionFunctionAddress` retorna NULL (ponteiros do host não são
  endereços do convidado); uma plataforma/GPU Apple.
- Sem suporte: filas fora-de-ordem - o device anuncia só
  `CL_QUEUE_PROFILING_ENABLE` (0x2) e o host devolve NULL com err=-30 para
  `CL_QUEUE_OUT_OF_ORDER_EXEC_MODE_ENABLE`; a ponte não finge a propriedade.
- Regressões: `opencl_handles_regression`, `opencl_memory_regression`,
  `opencl_dispatch_regression`, `opencl_vector_add_regression`,
  `opencl_clinfo_regression`.

### OpenAL
- Suportado: núcleo AL/ALC 1.1 pelo OpenAL da Apple: criação de
  contexto/device, listener, sources, buffers, estado de reprodução, offsets
  e gain.
- Parcial: os valores estranhos do `openal-info` ("0 Hz", contagens de source
  `0xFEFEFEFE`) são fallbacks dele mesmo; o `alcGetIntegerv` da Apple retorna
  `ALC_ATTRIBUTES_SIZE=0` e deixa os buffers de frequência/contagem de sources
  intocados.
- Regressões: `openal_smoke_regression`, `openal_bridge_regression`.

### Apresentação X11
- Suportado: janelas/eventos pelo XQuartz, apresentação MIT-SHM por fds de
  memória compartilhada XCB e por SysV, fallback `XPutImage`, ring limitado
  com reúso guiado por completion ou ritmado por `XSync`, métricas opcionais
  por janela.
- Parcial: ShmCompletion nem sempre é entregue (aí o presenter usa `XSync`
  como ritmo); a verificação de pixels é opt-in.
- Regressões: `x11_present_regression`, `glx_native_regression`,
  `gles_msaa_present_regression`.
