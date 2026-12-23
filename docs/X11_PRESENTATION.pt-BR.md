# Apresentação X11: transporte MIT-SHM por fd, cache e medições

[English](X11_PRESENTATION.md) · [Servidores de display](DISPLAY_SERVERS.pt-BR.md)

Este documento descreve o caminho de apresentação implementado em
`src/lib/eom/bind/graphics/x11_present.c` (interface em
`include/eom/x11_present.h`) e os limites que foram realmente medidos. Ele não
declara funcionalidades que não estão implementadas.

## Escopo

- O servidor XQuartz é usado sem modificação. O ElfOnMac só usa as APIs
  públicas Xlib, XCB e MIT-SHM.
- OpenGL, Vulkan e o renderizador de software chegam ao X11 pelo presenter
  compartilhado. A apresentação GLX nativa é um backend OpenGL separado
  (`src/lib/eom/bind/graphics/glx_backend.c`).
- Os builds ARM64 e AMD64 compilam o mesmo código C; as chamadas de memória
  compartilhada são as do macOS, nunca IDs emulados do convidado.

## Presenter

Cada drawable tem uma pequena entrada em cache:

- GC, visual, profundidade e tamanho criados uma vez e reutilizados.
- Transporte preferido: MIT-SHM 1.2 por descritores de arquivo. O XCB roda em
  uma **conexão própria**: a libX11 não acompanha os números de sequência de
  requests feitos por XCB, então misturar os dois na mesma conexão corrompe o
  estado interno da Xlib. Cada slot usa `xcb_shm_create_segment` (o servidor
  aloca e devolve um fd) ou `xcb_shm_attach_fd` (o ElfOnMac fornece o fd) e
  `mmap`.
- Fallback: MIT-SHM SysV via `XShmCreateImage`/`XShmAttach` com um anel
  limitado de `XImage`.
- Último fallback: um `XImage` reutilizável com `XPutImage`.

Ciclo de vida do slot:

```text
FREE -> X11_IN_FLIGHT -> FREE
```

No transporte XCB o servidor envia `ShmCompletion` naquela conexão; o
presenter o consome (`xcb_poll_for_event`) e só reutiliza o slot depois da
completion. No transporte Xlib o evento é consumido por
`eom_x11_present_event` e filtrado do fluxo do convidado na operação 4 de
`elf_x11_call`. Com o anel cheio o presenter sincroniza com o servidor (reply
de `xcb_get_input_focus` / `XSync`), drena as completions e tenta de novo;
ele nunca sobrescreve um buffer em trânsito. Se o servidor nunca envia
completions, o caminho Xlib reutiliza os slots após `XSync` e registra
`completion=0` no registro de capacidades.

Segmentos SysV recebem `IPC_RMID` logo após um attach bem-sucedido: a memória
continua válida enquanto o presenter e o servidor X estiverem anexados e é
liberada pelo kernel depois, inclusive quando o convidado sai por `_exit` ou
é morto. Segmentos por fd pertencem ao mapeamento do fd e são `munmap`ados +
fechados no teardown.

Um quadro é recortado para o tamanho atual do drawable antes da conversão. Um
window manager pode ainda não ter aplicado um resize pedido, então o buffer
do transporte pode ser menor que o quadro pedido.

## Cache de geometria

`eom_x11_window_bounds()` guarda a geometria do drawable para evitar um
`XGetGeometry` por quadro. O cache é invalidado por
`ConfigureNotify`/`DestroyNotify` quando esses eventos passam pela ponte X11,
e é revalidado após quatro usos de qualquer forma. Convidados ligados à
libX11 real consomem eventos no próprio loop, então um cache sem prazo
continuaria apresentando na extensão antiga (menor) depois de um resize;
isso foi observado como vídeo confinado ao canto da janela.

## Seleção de backend e diagnóstico

| Variável | Significado |
|---|---|
| `EOM_PRESENT=auto` | MIT-SHM quando anexa, senão `XPutImage` (padrão) |
| `EOM_PRESENT=shm` | Prefere MIT-SHM; ainda cai para o fallback com segurança |
| `EOM_PRESENT=xputimage` | Força o transporte de compatibilidade |
| `EOM_PRESENT_BUFFERS=N` | Tamanho do anel, 1-3 (padrão 2) |
| `EOM_SHMFD=0` | Desliga o transporte por fd, mantém MIT-SHM SysV |
| `EOM_PRESENT_METRICS=1` | Contadores agregados em stderr |
| `EOM_PRESENT_METRICS_EVERY=N` | Quadros entre linhas de métrica (padrão 300) |
| `EOM_PRESENT_VERIFY=1` | Comparação de pixel via `XGetImage`, opt-in |
| `EOM_PBO=0` | Desliga o anel PBO/fence da apresentação OpenGL |
| `EOM_PBO_WAIT_MS=N` | Limite (ms) que um swap espera por um readback antigo (padrão 5) |

Uma linha por drawable informa o backend selecionado (`xshm-fd`, `xshm` ou
`xputimage`), o anel, as dimensões e a profundidade (com `ELFONMAC_DEBUG` ou
métricas ligadas). As linhas de métrica contêm: quadros, quadros SHM por
fd/SysV/PutImage, esperas de anel cheio, erros, tempo médio de conversão e
tempo médio de enfileiramento no X11.

`EOM_PRESENT_VERIFY` é o único caminho que lê pixels de volta; a apresentação
de produção não chama `XGetImage` nem `XSync` por quadro.

## Limites de memória compartilhada (medidos neste host)

Padrões do macOS:

```text
kern.sysv.shmmax = 4194304   (4 MiB por segmento)
kern.sysv.shmall = 1024      (4 MiB no total, em páginas)
kern.sysv.shmmni = 32
```

Consequências:

- Uma imagem 1920x1080 de 32 bpp tem cerca de 8,3 MiB, maior que `shmmax`:
  MIT-SHM via SysV não é possível em 1080p com os padrões de fábrica.
- O transporte por fd não está sujeito a esses limites. Uma sonda em 4K
  (3840x2160, 33 MiB) anexou e mapeou com sucesso por `ShmAttachFd` e por
  `ShmCreateSegment`, com `shmmax` ainda em 4 MiB.
- Aumentar os sysctls exige root e altera a configuração do host, então isso
  não é requisito desta implementação e nunca é feito automaticamente.

O MIT-SHM remove o payload de pixels do fluxo do protocolo X11. Ele não remove
o readback da GPU, a conversão RGBA para o visual, nem as cópias internas do
XQuartz.

## Readback OpenGL

`hw_present()` em `src/lib/eom/bind/graphics/opengl.c` lê o FBO CGL por um anel de
dois PBOs quando o contexto suporta:

- `glReadPixels` empacota em um `GL_PIXEL_PACK_BUFFER` e insere uma fence
  (`glFenceSync` em perfis core, `GL_APPLE_fence` no contexto legado).
- Um slot só é mapeado depois que sua fence sinaliza. Se a GPU já terminou, o
  quadro é apresentado imediatamente; senão ele é apresentado no próximo swap
  enquanto a GPU trabalha no novo quadro. `EOM_PBO_WAIT_MS` limita a espera.
- O buffer RGBA bottom-up mapeado vai direto ao presenter com
  `EOM_X11_FMT_RGBA_BOTTOMUP`, sem cópia intermediária para top-down.
- Sem suporte a PBO/fence, o caminho antigo (um `glFinish` + readback para
  memória do cliente) permanece como fallback de compatibilidade.

Isso remove o `glFinish` do caminho normal de apresentação quando o anel está
disponível. É uma otimização de readback, não zero-copy: a GPU ainda escreve
em memória compartilhada do PBO e a CPU ainda converte para a imagem X11.

## Medições

Benchmark do presenter no host (`tests/x11_present_test.c`, este host: Apple
M4 Pro, XQuartz). "ms/quadro" é o tempo dentro do presenter para converter e
enfileirar/flushar um quadro, incluindo a contrapressão do anel; não é FPS nem
latência de scanout.

| Tamanho | Backend | Anel | ms/quadro |
|---|---|---:|---:|
| 1280x720 | xshm-fd | 2 | 3.03 |
| 1920x1080 | xshm-fd | 2 | 11.08 |
| 1920x1080 | xshm-fd | 3 | 11.07 |
| 2560x1440 | xshm-fd | 2 | 10.98 |
| 3840x2160 | xshm-fd | 2 | 10.47 |
| 1920x1080 | XPutImage | 2 | 8.50 |

Leitura dos números:

- `XPutImage` retorna depois de copiar o payload para o buffer de saída da
  Xlib; ele não espera o servidor consumir. O caminho MIT-SHM mede o consumo
  real do servidor porque o anel espera as completions. Portanto os números
  não são uma comparação de latência equivalente.
- Anel 2 e anel 3 são indistinguíveis em 1080p neste host: a taxa de consumo
  do servidor XQuartz, não a profundidade do anel, é o gargalo. Buffer extra
  adiciona latência sem vazão, então 2 continua sendo o padrão.
- Em 320x240 a medição SysV anterior foi 0.01 ms/quadro com MIT-SHM contra
  0.16-0.20 ms/quadro com `XPutImage` (mpv, 120 quadros).

## Validação executada

- `x11_present_regression` (CTest): verificação de pixels com `XGetImage` para
  RGBA e RGBA bottom-up, resize, duas janelas independentes, teardown com
  trabalho pendente e apresentação 1920x1080 por `xshm-fd` (acima do limite
  SysV). Pula sem display.
- Sonda GL do convidado em ARM64 com
  `EOM_GLX_NATIVE=0 EOM_GL_HARDWARE=1 EOM_PBO=1`:
  `[GL-PBO] enabled fence=glFenceSync`, o teste de triângulo/iluminação bateu
  a cor central e apresentou no X11, e o presenter reportou
  `backend=xshm-fd ring=2 800x600 depth=24`.
- Sonda Vulkan/X11 do convidado: testes existentes de clear/readback e
  multi-swapchain passam (MoltenVK, Apple M4 Pro). O subteste `xcb_connect` do
  convidado falha neste ambiente por um motivo separado de socket XCB, sem
  relação com este transporte.
- Suíte completa de host: 47 testes passam.

## Fases restantes do roadmap e bloqueios

- Anel de staging Vulkan: implementado como cache limitado por swapchain de
  dois slots de staging (command pool/buffer, buffer visível ao host, memória
  mapeada, fence) em `present_swapchain_xlib`, com `vkQueueWaitIdle`
  substituído pela espera na fence do slot. As suítes de regressão Vulkan do
  host passam. A validação de present X11 no convidado está bloqueada neste
  ambiente: o `xcb_connect` da sonda do convidado falha antes dos testes de
  present X11, e essa falha existe sem esta mudança.
- Janela Vulkan Cocoa/CAMetalLayer opcional: não implementada além da
  infraestrutura de janela nativa existente.
- Interop VA-API/VideoToolbox e compartilhamento de IOSurface entre
  OpenGL/Vulkan são cobertos pelo trabalho separado de interop GPU e seus
  testes, não por este documento.
