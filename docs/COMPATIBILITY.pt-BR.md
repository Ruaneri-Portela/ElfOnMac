# Compatibilidade e roteiro

[English](COMPATIBILITY.md) · **Português (BR)** · [Documentação](README.pt-BR.md)

**Não há declaração de compatibilidade Linux completa.** O estado descreve o escopo da implementação; testes unitários host não demonstram que uma aplicação Linux real roda no Darwin. O CI nativo histórico mais recente falhou; mudanças recentes não foram revalidadas no CI nativo.

| Área | Implementação atual | Validação ou trabalho restante |
| --- | --- | --- |
| ELF64 estático | Ambas ISAs; metadados verificados e mapeamento limitado | Smoke nativo no HEAD atual; heurísticas de relocação não PIE |
| Dinâmico ARM64 | Interpretador Linux, binding eager e rootfs | Amplitude glibc/musl, GCC/Clang, apt e confiabilidade TLS |
| Dinâmico Intel | Shims x86-64 e fallback libc mínimos | PT_INTERP genérico, grafo de dependências e versões de símbolos |
| RELR / GNU hash | RELR verificado nos linkers mínimos; GNU hash sem seções no loader shim | Integração nativa e mais binários reais |
| IFUNC / TLS dinâmico | Recusados pelo linker mínimo | Execução ABI-correta de resolvers, relocações TLS e ciclo de módulos |
| JIT / FS Intel | Frames locais e loads FS absolutos de 64 bits suportados; emissor isolado testado no Linux | Instruções FS completas, metades superiores AVX, sinais aninhados e joins Darwin |
| JIT / TP ARM64 | Slices de stack por thread e troca de TP | Eliminar reparos heurísticos TLS/ponteiros; testes nativos seguros |
| Threads | Pthreads ARM64; Intel exige EOM_EXPERIMENTAL_INTEL_THREADS | Clone/join nativo, saída da thread principal, robust lists e clone3 |
| Futex | WAIT/WAKE, bitsets e requeue locais; adaptador MAP_SHARED básico | Verificação XNU, máscaras seletivas, contagens exatas, requeue compartilhado, interrupção por sinal |
| Execução | Exec/shebang limitados, argv/envp, root/binds e registro de credenciais | Pipeline nativo, erros exec e job control mais amplo |
| Credenciais | IDs reais/efetivos/salvos/fs; até 256 grupos | Semântica de permissões e transições set-ID não equivalentes ao Linux |
| Sinais | Numeração padrão e estados wait | Sinais de tempo real, siginfo/ucontext/sigreturn completos e aninhamento |
| VFS | /proc, /sys e /dev selecionados sintéticos, root/binds | Filesystems Linux completos e visões /proc consistentes |
| Memória | Mapeamentos registrados, limites de alocação e hooks destrutivos verificados | Layout 4 KiB vs 16 KiB, crescimento/movimento mremap e isolamento rígido |
| Rede | Sockets selecionados e NETLINK_ROUTE sintético | ABI socket mais ampla, comportamento de dispositivos/rede |
| Gráficos | Shims X11/GL x86 mínimos, XQuartz, OpenGL host e rasterização software | GL moderno completo, shims ARM64, Wayland |
| Supervisão | Limites por processo e supervisor de grupo por amostragem | Limpeza nativa de grupos, imposição agregada rígida; sem sandbox |

## Problemas conhecidos (17/12/2026, ARM64)

- **fish**: comandos externos em foreground, pipelines, redirecionamentos,
  loops e `$status` funcionam após a correção do frame do slice JIT
  (`e46f4b6`), e o shell interativo funciona com prompt customizado.
  Substituição de comando (`set x (uname)`) ainda trava, então o prompt
  padrão nunca aparece. A palavra de futex presa vale `INT_MIN` em
  `TP-0x4b8`; verificou-se que o TP do convidado é `builtin_tls+0x130` na BSS
  da ld-musl, então essa palavra é uma estática da BSS da musl
  próxima do descritor de módulo TLS, não um contador de semáforo TLS. O escritor segue não
  identificado (o lldb não instala breakpoints na memória mapeada pelo
  loader; watchpoints de hardware funcionam mas só pegaram escritas de
  inicialização). Os acessos do convidado ao TP são
  virtualizados (`TPIDR_EL0` fica no TP do host) e as heurísticas antigas de
  troca de TP não rodam mais.
- A entrega de sinais pelo bridge ainda depende de recuperação heurística
  de TP/ponteiro. Um handler intermediado que executa código do convidado
  pode corromper o frame de sinal do Darwin na pilha interrompida; o
  `__sigreturn` então falha.
- O `getdents64` perdia entradas quando o buffer do convidado enchia no
  meio de uma entrada; corrigido (arquivos desapareciam das listagens).

## Evidência histórica (não é garantia da versão atual)

- ARM64 BusyBox 1.36.1: sweeps anteriores relataram aproximadamente 300/305 chamadas help; echo e uname passaram no CI nativo, mas o pipeline shell expirou em execução posterior.
- BusyBox Intel: sweep antigo reportou 401/401 com `--help`; não é validação funcional de todos os applets. Demos antigas de janela/widgets X11 e glxgears foram observadas no XQuartz.
- Experimentos AArch64 com Python relataram cerca de 19/20 execuções simples e execuções multithread bem menos confiáveis. GCC cc1, compilação Zig e apt não foram concluídos de forma confiável. Não use a fixture ARM64 hello.elf antiga como smoke aprovado.
- Testes portáveis recentes cobriram credenciais, stack argv/envp, locks de arquivo, futex compartilhado Linux, emissão de código x86, supervisor e parsing de relocações. Não equivalem à execução nativa macOS.

Resultados brutos históricos permanecem em `assets/`. Registre novas observações com SHA, arquitetura host/convidado, versão macOS, binário/versão convidado, comando, código de saída e timeout.

## Prioridades e critérios de conclusão

1. **P0 — correção:** compilar ambos alvos nativos; corrigir regressões de startup/sinal/TLS/relocação; passar ELF malformado, libc stub, bind e shell/pipeline BusyBox.
2. **P1 — userland dinâmico:** validar fixtures musl/glibc reais, implementar relocações, IFUNC/TLS e dependências ausentes; concluir GCC cc1 e cargas representativas de gerenciadores de pacotes de forma reproduzível.
3. **P1 — concorrência:** completar TLS Intel e preservação de registradores, joins nativos, futex compartilhado e ciclo de processos/sinais.
4. **P2 — integração:** melhorar dispositivos/VFS/rede, X11/GL e Wayland; validar supervisão sem alegar contenção.

Mantenha a matriz atualizada com evidências. Recurso não está completo só porque existe um hook ou teste portável aprovado. Não reative workflow desativado silenciosamente.
