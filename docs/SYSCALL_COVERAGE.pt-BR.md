# Cobertura de syscalls

**Escopo:** a tabela abaixo descreve a personalidade Linux existente, não o runner experimental ELF i386/PPC/PPC64. Este expõe exit, read/write/readv/writev de stdio, uname virtual, relógios e alguns IDs; outros retornam ENOSYS. Veja [Motores](ENGINES.pt-BR.md).

[English](SYSCALL_COVERAGE.md) · **Português (BR)** · [Compatibilidade](COMPATIBILITY.pt-BR.md)

Este é o mapa da superfície de syscalls Linux emulada pelo ElfOnMac. "Subconjunto"
significa que a syscall funciona no formato ABI comum, mas alguns recursos do
kernel não são emulados, sempre porque o Darwin não expõe equivalente.

## Engines

| Engine | Estado |
| --- | --- |
| `native` arm64 (padrão) | Loader completo; syscalls pelos sites `svc` reescritos |
| `hvf` arm64 (experimental) | Hypervisor.framework; subconjuntos revisados de syscalls ELF, sistema de arquivos, processos, threads, sinais, tempo e sockets. Selecionado com `--backend=hvf`; veja o [estado e limites HVF](../src/lib/eom/engine/hvf/arm64/README.md) |
| `native` amd64 | Compila em hosts x86-64; precisa de Capstone e X11 x86-64 |

## Famílias implementadas

| Família | Observações |
| --- | --- |
| Processo | `clone`/`clone3`, `vfork`, `execve`/`execveat`, `wait4`/`waitid`, `fork`, credenciais, rlimits, subconjunto de `prctl` |
| Sistema de arquivos | `openat`/`openat2`, família `*at`, xattr (path/fd/symlink), statx, tradução chroot/bind |
| Sockets | Sockets BSD, `accept4`, `recvmmsg`, `sendmsg`/`recvmsg`, `SO_DOMAIN`/`SO_PROTOCOL`/`SO_RCVTIMEO` |
| Netlink | `NETLINK_ROUTE` emulado: links, endereços, rotas, vizinhos, regras (`ip`, `ipcs` funcionam) |
| IPC | mq POSIX (`mq_open` ... `mq_notify`), SysV shm/msg/sem (com `SEM_UNDO`) |
| Eventos | `eventfd`, `epoll`, `poll`/`ppoll`, `pselect6`, pipes |
| Sinais | `signalfd4`, `rt_sigtimedwait`, `rt_sigqueueinfo`, ponte de sinais do convidado |
| Timers | `timerfd_create/settime/gettime` |
| inotify | `inotify_init1`, add/rm watch via kqueue `EVFILT_VNODE` |
| AIO | `io_setup`/`io_submit`/`io_getevents`/`io_cancel`/`io_pgetevents` (worker síncrono) |
| io_uring | Ver subconjunto abaixo |
| bpf | Ver subconjunto abaixo |
| perf | `perf_event_open` para contadores de software |
| ptrace | Ver subconjunto abaixo |
| rseq | Registro com `cpu_id` real; aborto de `rseq_cs` na entrega de sinal |
| Keyrings | `add_key`, `request_key`, `keyctl` com keyrings de sessão/processo/thread em memória |
| Futex | Futex clássico, `futex_waitv`, `futex_wait`/`wake`/`requeue` (ABI nova) |

O backend HVF também encaminha `FUTEX_LOCK_PI`, `FUTEX_UNLOCK_PI`,
`FUTEX_TRYLOCK_PI`, `FUTEX_WAIT_REQUEUE_PI` e `FUTEX_CMP_REQUEUE_PI` à
implementação compartilhada de futex. Isso modela propriedade e handoff do
lock, não o aumento de prioridade do escalonador host; a semântica robusta de
morte do dono continua incompleta.

## Subconjuntos documentados

- **io_uring**: anéis SQ/CQ, worker assíncrono, `NOP READV WRITEV READ WRITE FSYNC
  SYNC_FILE_RANGE SENDMSG RECVMSG ACCEPT CONNECT FALLOCATE OPENAT CLOSE STATX
  FADVISE MADVISE SEND RECV SHUTDOWN SPLICE TEE RENAMEAT UNLINKAT MKDIRAT
  SYMLINKAT LINKAT FSETXATTR SETXATTR FGETXATTR GETXATTR SOCKET MSG_RING
  POLL_ADD (multishot) TIMEOUT SEND_ZC`; buffers fornecidos e leitura com
  seleção de buffer; buffers/arquivos/eventfd registrados; atualização e remoção
  de poll/timeout. Faltam: timeouts linkados, SQPOLL, IO poll e passagem de fd
  entre anéis.
- **bpf**: tipos de mapa hash, array, prog array, perf-event array, cgroup array,
  per-CPU hash/array, LRU hash, LPM trie, fila e pilha; ids e
  `OBJ_GET_INFO_BY_FD`; carga de BTF (opaca); interpretador eBPF (ALU32/64,
  saltos, memória, atômicos, `LD ABS/IND`, tail calls) e helpers para mapas,
  tempo, aleatório, CPU/pid/uid/comm, leitura de pacote, checksums, sinais e
  `probe_read*`. Sem JIT, sem verificador além da passagem estrutural e sem
  parsing de BTF.
- **ptrace**: só auto-rastreamento (`TRACEME`, `PEEK`/`POKE`, `GETREGS`/`SETREGS`,
  `GETREGSET`/`SETREGSET` para `NT_PRSTATUS`, `NT_PRFPREG`, `NT_ARM_TLS`,
  `NT_ARM_SYSTEM_CALL`, `GETSIGMASK`/`SETSIGMASK`, `GETSIGINFO`,
  `PEEKSIGINFO`, `GET_SYSCALL_INFO`, requisições de controle como no-op).
  Anexar a outro processo exige task port e retorna `EPERM`.
- **rseq**: o registro é real (área validada, `cpu_id` de
  `pthread_cpu_number_np`); uma seção crítica `rseq_cs` é abortada quando um
  sinal é entregue. Preempção sem sinal não é observável do espaço de usuário
  no Darwin.

## amd64

A metade amd64 compila e os testes de host podem rodar sob Rosetta no Apple
Silicon, mas executar convidados amd64 exige host x86-64 com Capstone e X11
x86-64. Esta máquina só tem dylibs arm64, então a suíte amd64 de convidados não
foi executada aqui.

### Subconjunto EOM traduzido estático (evolução)

Ambos motores: posse de descritores do stdio herdado, close/dup/dup2/lseek, getrandom limitado, I/O escalar/vetorial, uname/tempo/IDs virtuais. Apenas Unicorn: mmap/mmap2 anônimo limitado, brk, mprotect e munmap da área mmap. Rootfs geral, mmap de arquivos e MAP_FIXED destrutivo não implementados. Veja [Motores](ENGINES.pt-BR.md).

Atualização: o caminho traduzido acrescenta open/openat somente leitura do rootfs, stat/stat64/statx, pread64, readlink/access, fcntl selecionado, mmap privado de arquivos e MAP_FIXED limitado (Unicorn) e set/get_thread_area (Unicorn i386). Sem VFS mutável, MAP_SHARED, threads completas ou validação libc. Consulte [Motores](ENGINES.pt-BR.md).
