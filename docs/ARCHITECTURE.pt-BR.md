# Arquitetura do runtime

[English](ARCHITECTURE.md) · **Português (BR)** · [Documentação](README.pt-BR.md)

EOM e MOM são runtimes de compatibilidade em user-space, com execução nativa, tradução FEX e emulação Unicorn conforme a ISA. O diagrama abaixo detalha o caminho EOM nativo existente; não representa os novos caminhos estáticos, FEX ou HVF. Veja [Motores](ENGINES.pt-BR.md) para os pipelines completos e o escopo implementado. Nenhum motor é um sandbox.

```mermaid
flowchart TD
    A[Launcher / main.c] --> B[Validação ELF e mapeamento de segmentos]
    B --> C[Interpretador nativo ou linker mínimo / ponte libc]
    C --> D[Stack e TLS do convidado]
    D --> E[Execução ELF nativa]
    E --> F{Fronteira de syscall JIT}
    F --> G[Trampoline ARM64 e TP virtual]
    F --> H[Frame gerado Intel e helpers FS]
    G --> I[Hooks compartilhados da ABI Linux]
    H --> I
    I --> J[VFS e resolução de binds]
    I --> K[Processos / futex / credenciais / VM]
    I --> L[Adaptadores de rede e gráficos]
    J --> M[Darwin libc e XNU]
    K --> M
    L --> M
    M --> E
```

## Componentes e responsabilidades

| Camada | Fonte | Papel |
| --- | --- | --- |
| Entrada e mapeamento ELF | `src/lib/eom/core/loader.c`, `src/lib/eom/core/loader/` | Metadados ELF, bias, escolha do interpretador, stack e diagnóstico de falhas; mapeamento da imagem, relocações, permissões, ambiente e bootstrap em unidades separadas |
| Fronteira ABI | `src/lib/eom/syscall/linux_dispatch.c`, `src/lib/eom/syscall/host_dispatch.c` | Números, erros, structs e flags Linux para APIs host |
| Execução convidada | `src/lib/eom/proc/exec.c`, `src/lib/eom/core/stack.c` | Shebang e argv/envp limitados; stack ELF64 inicial Intel |
| Processo e credenciais | `src/lib/eom/proc/process.c`, `src/lib/eom/proc/credentials.c`, `src/lib/eom/proc/credentials_wire.c`, `src/lib/eom/sys/resource_limits.c` | Sinais/estados, IDs virtuais, registro exec e limites de sessão |
| Memória | `src/lib/eom/sys/virtual_memory.c`, `src/lib/eom/sys/mach_demand.c` | Registro de propriedade, orçamento de mapeamentos, proteções, paginação sob demanda e flags compartilhadas |
| JIT Intel | `src/lib/eom/engine/native/amd64/syscall_hook.c`, `src/lib/eom/engine/native/amd64/emitter.c` | Capstone, branches diretos para syscall (relocação de cauda/prefixo/janela para trás), frames locais e loads FS suportados; INT3 só para fixups de TLS |
| JIT ARM64 | `src/lib/eom/engine/native/arm64/syscall_hook.c`, `src/lib/eom/engine/native/arm64/trampoline.s` | Slots por ponto, registradores salvos e TP convidado virtual |
| Sincronização | `src/lib/eom/proc/threading.c`, `src/lib/eom/proc/shared_futex.c` | Filas locais e adaptador futex compartilhado restrito |
| Filesystem | `src/lib/eom/fs/path_resolver.c`, `src/lib/eom/fs/virtual_fs.c` | Tradução root/bind e filesystem Linux sintético |
| Linkagem dinâmica | `src/lib/eom/core/elf/` and `src/lib/eom/bind/libc/` | Shims x86-64 confiáveis, símbolos, RELR/GNU hash e fallback libc limitado |
| Gráficos/rede | `src/lib/eom/bind/graphics/`, `src/lib/eom/net/`, `src/lib/eom/bind/` | X11/GL, renderizador em software e netlink sintético |
| Supervisão | `scripts/supervise.py` | Limites opcionais por amostragem e limpeza de grupos de processos |

Interfaces compartilhadas ficam em `include/`; implementações ficam nos subsistemas de `src/`.

## Fronteiras específicas por arquitetura

**ARM64:** `svc #0` desvia para um slot JIT por ponto. O trampoline em assembly prepara o frame, usa uma stack JIT por thread host com guard page. TPIDR_EL0 permanece associado ao host; MRS/MSR do convidado acessam um estado virtual por thread. Cursores esgotados encerram a execução sem reutilizar frames ativos. O modo X18 automático prefere reescrita; modos nativos explícitos exigem preservação em syscall e escalonamento. Clone retoma em svc+4 com x0=0. Recuperação de TP inválido ou ponteiros absolutos com bias é heurística e pode falhar.

**Intel:** todo ponto de syscall recebe um branch direto de cinco bytes para um trampoline gerado. Ele é colocado no syscall quando a cauda deslocada pode ser realocada, num `mov eax,imm32` anterior, ou numa janela de instruções roubadas antes do ponto (operandos RIP-relativos e saltos condicionais são redirecionados). Sem janela segura ou alvo alcançável, o carregamento falha explicitamente; não há fallback por sinal para syscalls (fixups de TLS ainda podem usar). O emissor usa frames abaixo da red zone, stack de hook por thread e preserva GPRs, RFLAGS e x87/MMX/SSE (FXSAVE64), além do estado AVX YMM com XSAVE64 quando CPUID/XCR0 permitem. Esgotamento de scopes de hook ou tabelas de patches encerra a execução em vez de reutilizar frames ativos ou executar instruções sem mediação. Loads FS absolutos de 64 bits suportados usam base FS convidada por thread. Cobertura de instruções FS/GS e preservação de estado estendido durante sinais continuam incompletas. Threads do convidado usam o caminho pthread compartilhado; `EOM_NO_THREADS=1` faz a criação de thread falhar com `EAGAIN`.

Ambos compartilham adaptadores ABI Linux, em vez de encaminhar números Linux diretamente ao Darwin. Operações ausentes devem retornar erro traduzido, não sucesso fictício.

## Ciclo de vida de processos e memória

Fork convidado usa orçamento de sessão; TIDs são atribuídos antes da entrada do filho. Fork reinicia fila futex local e registro de TIDs. Exec reentra no loader com root, binds, argumentos/ambiente solicitados; credenciais virtuais têm transporte interno versionado. Identidades convidadas não mudam permissões Darwin reais.

O registro VM rastreia mapeamentos e restringe hooks destrutivos. Futex local usa fila pthread intraprocesso; MAP_SHARED registrado usa um broker com wait/wake, bitsets, requeue e WAKE_OP; a validação nativa de conformidade Linux continua pendente. Dicas comuns de mmap não são destrutivas; consultas ao registro durante falhas são recusadas em caso de contenção ou reentrada. O supervisor é opcional e independente; amostra um grupo de processos, não um sandbox rígido.

### Integridade do runtime nativo

- Em hosts Intel compatíveis, a localização da stack de hook ocorre apenas em assembly, antes dos spills SIMD/FP e das chamadas C do host; `EOM_X86_LEGACY_STACK=1` mantém o getter anterior para diagnóstico. O frame de GPRs ainda precisa de espaço válido na stack convidada abaixo da red zone.
- Os mapeamentos privados das threads nativas são recuperados após o join da pthread host. Escopos de sinais aninhados preservam o cursor JIT anterior mesmo na recuperação antecipada de uma falha de escrita.
- Os dois caminhos de despacho compartilham a conversão dos números de errno Linux. O arquivo de log de crash é aberto antes de instalar os handlers; falhas recursivas no diagnóstico encerram o processo em vez de reentrar em stdio. O corpo do diagnóstico ainda não é integralmente async-signal-safe.
- `MADV_DONTNEED` não remapeia uma página parcial do host: subintervalos comuns graváveis são zerados no próprio local; subintervalos somente leitura ou JIT não suportados retornam ENOTSUP. Isso preserva bytes vizinhos, mas não desaloca fisicamente subpáginas. `mincore` devolve um byte de residência por página anunciada ao convidado; a residência não pode ser medida separadamente abaixo da granularidade do host. O `munmap` de parte de uma página host retorna ENOTSUP em vez de desalocar bytes vizinhos. Verificações de acesso por bytes não exigem mais alinhamento à página host. A paridade de mmap/munmap de subpáginas e de permissões de hardware continua incompleta.

O backend local de futex registra todas as entradas de `futex_waitv` atomicamente na mesma fila, seleciona um índice por espera lógica e remove todas as entradas ao concluir. Futex2 wait/wake respeitam máscaras de 32 bits, timeouts absolutos e IDs de relógio Linux; requeue interpreta dois descritores vetoriais Linux. WAKE_OP local usa operação RMW atômica e seleciona as esperas sob o lock da fila. O modo ulock direto por endereço foi removido; ARM64 continua usando palavras ulock privadas por espera. O broker v3 registra vetores inteiramente compartilhados atomicamente e seleciona um índice por espera lógica. Vetores mistos locais/compartilhados continuam retornando ENOSYS. Processos que compartilham futexes precisam usar a mesma versão do broker. Interrupção por sinais nativos, PI, futex robusto e vetores mistos compartilhados/locais exigem mais testes de conformidade.
- O linker dinâmico mínimo valida GNU hash, metadados de dependências e construtores e o destino TLSDESC de duas palavras. Relocações adiadas preservam addends e estado de definição TLS. O registro de PT_TLS não depende mais de uma tabela de relocações não vazia. O stub implementa TLS Variant I (ARM64) e Variant II (x86-64), com relocações DTPMOD, DTPREL/DTPOFF, TPREL/TPOFF e TLSDESC. O layout estático é congelado ao criar a primeira pthread; novos módulos TLS depois disso são recusados. IFUNC/IRELATIVE de shims confiáveis têm finalização explícita experimental (`EOM_SHIM_IFUNC=1`, x86-64); o ABI de resolver ARM64, IFUNC do executável principal e TLS dinâmico geral continuam pendentes.

Consulte [Inicialização](PROCESS_STARTUP.pt-BR.md) e [Compatibilidade](COMPATIBILITY.pt-BR.md).
