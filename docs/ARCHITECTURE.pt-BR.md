# Arquitetura do runtime

[English](ARCHITECTURE.md) · **Português (BR)** · [Documentação](README.pt-BR.md)

O ElfOnMac é uma camada de compatibilidade dentro de um processo, não uma VM ou tradutor de CPU. O convidado usa a ISA do host; sua ABI Linux é traduzida nos pontos de instrução modificados. O convidado ainda pode executar instruções nativas diretamente, portanto o loader não é uma barreira de segurança.

```mermaid
flowchart TD
    A[Launcher / main.c] --> B[Validação ELF e mapeamento de segmentos]
    B --> C[Interpretador nativo ou linker mínimo / ponte libc]
    C --> D[Stack e TLS do convidado]
    D --> E[Execução ELF nativa]
    E --> F{Fronteira de syscall JIT}
    F --> G[Trampoline ARM64 e troca de TP]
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
| Entrada e mapeamento ELF | `src/lib/core/loader.c` | Metadados ELF, bias, escolha do interpretador, stack e diagnóstico de falhas |
| Fronteira ABI | `src/lib/syscall/linux_dispatch.c`, `src/lib/syscall/host_dispatch.c` | Números, erros, structs e flags Linux para APIs host |
| Execução convidada | `src/lib/proc/exec.c`, `src/lib/core/stack.c` | Shebang e argv/envp limitados; stack ELF64 inicial Intel |
| Processo e credenciais | `src/lib/proc/process.c`, `src/lib/proc/credentials.c`, `src/lib/proc/credentials_wire.c`, `src/lib/sys/resource_limits.c` | Sinais/estados, IDs virtuais, registro exec e limites de sessão |
| Memória | `src/lib/sys/virtual_memory.c`, `src/lib/sys/mach_demand.c` | Registro de propriedade, orçamento de mapeamentos, proteções, paginação sob demanda e flags compartilhadas |
| JIT Intel | `src/lib/engine/native/amd64/syscall_hook.c`, `src/lib/engine/native/amd64/emitter.c` | Capstone, branches diretos para syscall (relocação de cauda/prefixo/janela para trás), frames locais e loads FS suportados; INT3 só para fixups de TLS |
| JIT ARM64 | `src/lib/engine/native/arm64/syscall_hook.c`, `src/lib/engine/native/arm64/trampoline.s` | Slots por ponto, registradores salvos e troca de TP host/convidado |
| Sincronização | `src/lib/proc/threading.c`, `src/lib/proc/shared_futex.c` | Filas locais e adaptador futex compartilhado restrito |
| Filesystem | `src/lib/fs/path_resolver.c`, `src/lib/fs/virtual_fs.c` | Tradução root/bind e filesystem Linux sintético |
| Linkagem dinâmica | `src/lib/core/elf/` and `src/lib/bind/libc/` | Shims x86-64 confiáveis, símbolos, RELR/GNU hash e fallback libc limitado |
| Gráficos/rede | `src/lib/bind/graphics/`, `src/lib/net/`, `src/lib/bind/` | X11/GL, renderizador em software e netlink sintético |
| Supervisão | `scripts/supervise.py` | Limites opcionais por amostragem e limpeza de grupos de processos |

Interfaces compartilhadas ficam em `include/`; implementações ficam nos subsistemas de `src/`.

## Fronteiras específicas por arquitetura

**ARM64:** `svc #0` desvia para um slot JIT por ponto. O trampoline em assembly prepara o frame, usa uma stack JIT por thread host e troca TPIDR_EL0 para chamadas host. Clone retoma em svc+4 com x0=0. Recuperação de TP inválido ou ponteiros absolutos com bias é heurística e pode falhar.

**Intel:** todo ponto de syscall recebe um branch direto de cinco bytes para um trampoline gerado. Ele é colocado no syscall quando a cauda deslocada pode ser realocada, num `mov eax,imm32` anterior, ou numa janela de instruções roubadas antes do ponto (operandos RIP-relativos e saltos condicionais são redirecionados). Sem janela segura ou alvo alcançável, o carregamento falha explicitamente; não há fallback por sinal para syscalls (fixups de TLS ainda podem usar). O emissor usa frames abaixo da red zone, stack de hook por thread e preserva GPRs, RFLAGS e x87/MMX/SSE (FXSAVE64). Loads FS absolutos de 64 bits suportados usam base FS convidada por thread. Não é emulação completa de FS ou AVX. Threads do convidado usam o caminho pthread compartilhado; `EOM_NO_THREADS=1` faz a criação de thread falhar com `EAGAIN`.

Ambos compartilham adaptadores ABI Linux, em vez de encaminhar números Linux diretamente ao Darwin. Operações ausentes devem retornar erro traduzido, não sucesso fictício.

## Ciclo de vida de processos e memória

Fork convidado usa orçamento de sessão; TIDs são atribuídos antes da entrada do filho. Fork reinicia fila futex local e registro de TIDs. Exec reentra no loader com root, binds, argumentos/ambiente solicitados; credenciais virtuais têm transporte interno versionado. Identidades convidadas não mudam permissões Darwin reais.

O registro VM rastreia mapeamentos e restringe hooks destrutivos. Futex local usa fila pthread intraprocesso; MAP_SHARED registrado tem adaptador de kernel limitado. Máscaras seletivas compartilhadas, contagens exatas de wake e requeue são incompletos. O supervisor é opcional e independente; amostra um grupo de processos, não um sandbox rígido.

Consulte [Inicialização](PROCESS_STARTUP.pt-BR.md) e [Compatibilidade](COMPATIBILITY.pt-BR.md).
