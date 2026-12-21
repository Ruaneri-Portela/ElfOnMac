# Apresentação X11: MIT-SHM, cache e medições

[English](X11_PRESENTATION.md)

Este documento descreve o caminho de apresentação implementado em
`src/lib/bind/graphics/x11_present.c` (interface em
`include/x11_present.h`) e os limites que foram realmente medidos. Ele não
declara funcionalidades que não estão implementadas.

## Escopo

- O servidor XQuartz é usado sem modificação. O ElfOnMac só usa as APIs
  públicas Xlib e MIT-SHM.
- OpenGL, Vulkan e o renderizador de software chegam ao X11 por
  `eom_x11_present_rgba()` em `src/lib/bind/graphics/opengl.c`, que agora
  delega ao presenter compartilhado.
- Os builds ARM64 e AMD64 compilam o mesmo código C; as chamadas de memória
  compartilhada são as do macOS, nunca IDs emulados do convidado.

## Presenter

Cada drawable tem uma pequena entrada em cache:

- GC, visual, profundidade e tamanho criados uma vez e reutilizados.
- Um anel limitado de 2 (padrão) ou 3 slots MIT-SHM. Cada slot é uma imagem
  `XShmCreateImage` sobre um segmento SysV do macOS.
- Um único `XImage` reutilizável quando o MIT-SHM não está disponível.

Ciclo de vida do slot:

```text
FREE -> X11_IN_FLIGHT -> FREE
```

`XShmPutImage(..., True)` pede ao servidor que envie um evento
`ShmCompletion`. O evento é consumido pelo presenter
(`eom_x11_present_event`) e filtrado do fluxo de eventos do convidado na
operação 4 de `elf_x11_call`, então o convidado nunca vê eventos internos do
transporte. Com o anel cheio, o presenter faz um `XSync`, drena as completions
e tenta de novo; ele nunca sobrescreve um buffer em trânsito.

Os segmentos recebem `IPC_RMID` logo após um `XShmAttach` bem-sucedido. A
memória continua válida enquanto o presenter e o servidor X estiverem
anexados e é liberada pelo kernel depois, inclusive quando o convidado sai por
`_exit` ou é morto. Isso evita o vazamento lento do pool de memória
compartilhada do sistema.

Em caso de falha: extensão ausente, falha em `XShmCreateImage`, `shmget`,
`shmat` ou `XShmAttach` cai para a imagem reutilizável de `XPutImage`. Se só
parte do anel puder ser anexada, os slots anexados são mantidos ("anel
reduzido") em vez de descartar todos.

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
| `EOM_PRESENT_METRICS=1` | Contadores agregados em stderr |
| `EOM_PRESENT_METRICS_EVERY=N` | Quadros entre linhas de métrica (padrão 300) |
| `EOM_PRESENT_VERIFY=1` | Comparação de pixel via `XGetImage`, opt-in |

Uma linha por drawable informa o backend selecionado, o anel, as dimensões e
a profundidade (com `ELFONMAC_DEBUG` ou métricas ligadas). As linhas de
métrica contêm: quadros, quadros SHM/PutImage, esperas de anel cheio, erros,
tempo médio de conversão e tempo médio de enfileiramento no X11.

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
  MIT-SHM via SysV não é possível em 1080p com os padrões de fábrica. O
  presenter cai para `XPutImage`.
- Em 800x600 (cerca de 1,9 MiB por slot) um anel de dois slots só cabe em
  `shmall` quando nenhum outro segmento está em uso; um segundo drawable cai
  para o fallback.
- Aumentar os sysctls exige root e altera a configuração do host, então isso
  não é requisito desta implementação.
- O transporte de descritores do XCB MIT-SHM (`ShmAttachFd`/`ShmCreateSegment`)
  poderia contornar o limite SysV, mas só se o servidor XQuartz o suportar.
  Isso não está implementado nem verificado aqui.

O MIT-SHM remove o payload de pixels do fluxo do protocolo X11. Ele não remove
o readback da GPU, a conversão RGBA para o visual, nem as cópias internas do
XQuartz.

## Medições

Carga: mpv decodificando o mesmo clipe H.264 1080p, `--no-audio`,
`--vo=gpu --gpu-context=x11vk`, `--geometry` fixo, 120 quadros apresentados.
"enqueue" é o tempo dentro de `XShmPutImage`/`XPutImage` mais flush, medido e
mediado por quadro pelo próprio presenter.

| Tamanho | Backend | Quadros | enqueue ms/quadro | esperas de anel |
|---|---|---:|---:|---:|
| 320x240 | MIT-SHM (anel 2) | 120 | 0.01 | 0 |
| 320x240 | XPutImage | 120 | 0.16-0.20 | 0 |
| 800x600 | XPutImage (`shmall` SysV) | 120 | ~5 | 0 |
| 1512x851 / 1080p | XPutImage (excede `shmmax`) | 120 | ~5 | 0 |

Em 320x240 o transporte por memória compartilhada reduziu o custo medido de
enfileiramento X11 em cerca de uma ordem de grandeza (0.01 ms contra
0.16-0.20 ms por quadro). O tempo total de CPU foi dominado pela decodificação
de vídeo e, nessa janela pequena, não mostrou diferença significativa; o FPS
de ponta a ponta é limitado pelo timing do vídeo nesta carga. As linhas de
800x600 e 1080p não são ganho do SHM: o segmento não cabe nos limites padrão
do host.

## Validação executada

- Python no convidado: opções de keepalive de `setsockopt` (correção
  separada).
- mpv no convidado em janelas 320x240, 800x600 e 1512x851; captura de pixels
  da janela (`xwd`) analisada para confirmar que o vídeo cobre o drawable
  inteiro (bounding box 1512x851 após a correção do cache de geometria).
- Suíte de host `ctest`.
- Smoke tests do BusyBox ARM64 (`echo`, `uname`).

## Fases restantes do roadmap e bloqueios

- Readback assíncrono com PBO (OpenGL): não implementado. O caminho CGL do
  host ainda faz `glFinish` antes do readback; um anel PBO/fence é o próximo
  passo viável.
- Apresentação GLX/AppleGL nativa: não implementada. A ponte chama entry
  points do `OpenGL.framework` diretamente em `opengl.c`; usar um contexto GLX
  do XQuartz exigiria rotear todas as chamadas pela tabela de dispatch do
  GLX, não apenas criar o contexto. É um refactor maior e não foi tentado
  aqui.
- Anel de staging Vulkan: não implementado. A ponte Vulkan Xlib existente já
  copia imagens para buffers visíveis ao host; fences assíncronos por slot
  precisam ser adicionados sem quebrar as regras de semáforos de
  acquire/present do convidado.
- Janela Vulkan Cocoa opcional: fora do escopo desta mudança.
