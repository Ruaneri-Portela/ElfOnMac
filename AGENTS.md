# ElfOnMac — agent & contributor guide

**English** · [Português (BR)](#português-br)

> This file is the entry point for AI agents (and humans) working in this
> repository. Read it before changing code. User-facing documentation lives
> in `README.md` (EN) / `README.pt-BR.md` (PT-BR); keep both in sync when
> behaviour changes.

## What this project is

ElfOnMac loads **Linux ELF64 binaries natively on macOS** — no VM, no CPU
emulation, no recompilation of the guest. Same-architecture only:

- macOS `arm64` host → Linux AArch64 guests (`src/lib/eom/engine/native/arm64/`)
- macOS `x86_64` host → Linux x86-64 guests (`src/lib/eom/engine/native/amd64/`)

Only `syscall` (x86-64) / `svc #0` (ARM64) sites are patched into JIT
trampolines that switch to the host stack/TLS, call a C hook that
translates the Linux syscall to macOS, then restore guest registers and
resume. Everything else (loader, VFS, threads, graphics shims) is listed
in `README.md` → Project layout.

## Build & run (do not guess paths)

```sh
cmake -S . -B build && cmake --build build -j4   # canonical build dir: build/
timeout -k 1 10 ./build/eom ./assets/busybox.elf echo OK        # ARM64 smoke test
timeout -k 1 10 ./build/eom ./assets/busybox.elf uname -a
timeout -k 1 10 ./build/eom ./assets/busybox.elf sh -c 'echo abc | tr a-z A-Z'
```

- Existing local build dirs (`build2/` etc.) are git-ignored scratch;
  the canonical directory is `build/`. `scripts/bundle.sh` is a legacy
  Intel/MacPorts packaging helper; see `docs/USAGE.md` for current bundles.
- **Always wrap guest runs in `timeout`.** A faulting guest can spin
  forever in the crash-handler recovery path in `src/lib/eom/core/loader.c`
  (pointer-recovery / junk-TP fixups). A bare `./build/eom ...`
  with no timeout can hang the session.
- `tests/linux_arm64/hello.elf` currently faults/hangs in the loader
  recovery path — known-broken fixture, **not** a smoke test. Use
  `assets/busybox.elf`. `tests/linux_arm64/test.elf` expects a dynamic loader
  (`/lib/ld-linux-aarch64.so.1`) and fails without the chroot setup.
- Capstone is required on both hosts (MacPorts on Intel:
  `sudo port install capstone`; `cmake/ElfOnMac.cmake` searches
  `/opt/local`, `/opt/homebrew` and `/usr/local`, and `tests/linux_amd64/*.sh`
  default `ZIG` to `/opt/local/bin/zig`). Both hosts need real
  X11 headers to compile `src/lib/eom/bind/graphics/opengl.c` (`brew install libx11` on Apple
  Silicon, `xorg-libX11` on MacPorts); `CMakeLists.txt` now rejects the
  Tk.framework SDK stub that declares no `XOpenDisplay`.

## Debugging switches

| Variable | Meaning |
|---|---|
| `ELFONMAC_VERBOSE=1` | loader/JIT progress, unmapped syscalls |
| `ELFONMAC_DEBUG=1` | per-syscall + subsystem traces (`[DBG]`, `[THR]`, `[RECOVER-TP]`…) |
| `ELFONMAC_LIB_PATH=<dir>` | guest `.so` shim lookup dir (default: `modules/gpu` beside the launcher; see `cmake/GuestModules.cmake`, `src/lib/eom/core/elf/README.md`) |
| `EOM_PTR_RECOVER=1` | enable pointer recovery in the `src/lib/eom/core/loader.c` crash handler (off by default) |
| `EOM_NO_PTR_RECOVER=1` | disable raw image-pointer recovery in `src/lib/eom/syscall/linux_dispatch.c` |
| `EOM_NO_BRIDGE=1` | disable the guest signal bridge in `src/lib/eom/syscall/linux_dispatch.c` |

Logs are off by default; do not add unconditional `printf`s to hot paths.

## Architecture map (where to change what)

| Concern | Files |
|---|---|
| Dispatcher, ELF loading, relocations, initial stack handoff, crash handler | `src/lib/eom/core/loader.c`, `include/eom/elfonmac.h` |
| Syscall hooks (guest ABI → host) | `src/lib/eom/syscall/linux_dispatch.c` (large; shared), `src/lib/eom/syscall/host_dispatch.c` (host-side implementations) |
| Virtual `/proc` `/sys` `/dev` | `src/lib/eom/fs/virtual_fs.c` / `include/eom/linuxfs.h` |
| Threads/futex/mutex/condvar | `src/lib/eom/proc/threading.c + threading.h` (x86-64 path), `src/lib/eom/engine/native/arm64/syscall_hook.c` + `src/lib/eom/syscall/linux_dispatch.c:hook_clone/hook_futex` (ARM64: real `__ulock_wait/__ulock_wake`, per-thread JIT slices) |
| JIT x86-64 | `src/lib/eom/engine/native/amd64/syscall_hook.c`, `src/lib/eom/engine/native/amd64/emitter.c` — byte-generated trampolines, direct `E9 rel32` syscall patch only, Capstone-validated immediate fixups with a single optional objdump pass |
| JIT ARM64 | `src/lib/eom/engine/native/arm64/trampoline.s` (assembly trampolines) + `src/lib/eom/engine/native/arm64/syscall_hook.c` (slot allocation, patch points). Save frame is staged on the guest stack, copied into a per-host-thread 1 MiB slice from `eom_jit_stack_top()` (pthread-specific storage; cursor at `top-16`). **Do not** reintroduce patched `__thread` TLS offsets (e.g. the removed `g_thread_jit_sp` scheme): on Darwin the `__thread` offset vs `TPIDRRO_EL0` differs between main and pthread-created threads. |
| Dynamic guests / shims | `src/lib/eom/core/elf/dynamic_loader.c/.h` (`DT_NEEDED`, symbol connector), `src/lib/eom/bind/x11_shim.c`, `src/lib/eom/bind/gl_shim.c`, host `src/lib/eom/bind/graphics/opengl.c` + `src/lib/eom/bind/graphics/software_renderer.c` (software rasterizer) |
| Networking helpers | `src/lib/eom/net/netlink.c`, `src/lib/eom/net/network_helper.c` (native `/usr/sbin/traceroute` fallback), `src/lib/eom/fs/dump_helper.c` (`hexdump`/`xxd`/`od` native path) |

Key invariants:

- Trampolines must preserve **all** guest registers/flags except the
  return register (`rax`/`x0`), and must restore the guest `TP`/`FS`
  (`TPIDR_EL0` / `arch_prctl`) on exit. Host code runs with the host TP
  (`g_host_tp`); guest-TLS guards use `tls_guard_enter/restore` — new
  early returns in hooks must go through the cleanup attribute, or TLS
  leaks (fixed once already; do not regress).
- ARM64 `clone`: Linux arg order is `clone(flags, stack, ptid, tls, ctid)`
  with two extra trampoline args (resume PC, save-frame pointer).
  `CLONE_CHILD_SETTID` writes the child's virtual tid; `gettid` returns
  `g_guest_tid`. Children resume at `svc+4`, **not** at saved `x30`.
- Signals: guest handlers run through the bridge in `src/lib/eom/syscall/linux_dispatch.c`
  with the interrupted guest TP; `SIGTRAP` must never dispatch an x86-64 syscall;
  legacy TLS breakpoints and debugging remain separate.

## Tests

```sh
# host unit test (src/lib/eom/proc/threading.c only)
clang -Iinclude -o /tmp/threading_test tests/threading_test.c src/lib/eom/proc/threading.c -lpthread && /tmp/threading_test

# x86-64 guests (needs zig cc -target x86_64-linux-musl; see tests/linux_amd64/*.sh)
cd tests/linux_amd64 && sh build.sh && cd ../..
timeout -k 1 10 ./build/eom tests/linux_amd64/test_amd64.elf
sh tests/linux_amd64/run_busybox.sh echo hello-from-busybox
sh tests/linux_amd64/sweep.sh        # 401 applets with --help; expect OK=401 FAIL=0
```

The portable host regression suite (including threading) runs in GitHub
Actions on macOS and Linux with sanitizers, and locally via
`ctest --test-dir build --output-on-failure` after the CMake build.
Native macOS CI also builds both architectures and runs malformed ELF tests
plus ARM64 BusyBox smoke tests. Extended guest/JIT verification still requires
the manual commands above. Say so in commit messages/PRs when you could not run them.

## Conventions

- Code comments/logs are mixed PT/EN in the existing tree; new comments
  should be short and factual. Prefer English for new docs, and keep the
  PT-BR mirror updated in the same commit.
- Docs are bilingual by pair: `README.md` ↔ `README.pt-BR.md`,
  `PROCESS_STARTUP.md` ↔ `PROCESS_STARTUP.pt-BR.md`,
  `docs/ARCHITECTURE.md` ↔ `docs/ARCHITECTURE.pt-BR.md`,
  `src/lib/eom/core/elf/README.md` ↔ `src/lib/eom/core/elf/README.pt-BR.md`. `README-ElfOnMac.md`,
  `docs/ARQUITETURA.md` and the root `PROCESS_STARTUP*.md` are legacy
  redirects/stubs kept for old links — do not add new content there.
- Do not commit build outputs (`build/`, `build2/`, `dist/`), guest
  binaries built during tests, or `/tmp/elfonmac_*` caches; `.gitignore`
  covers the usual suspects — check `git status` before committing anyway.
- Keep CMake's `@loader_path` rpath scheme (`scripts/fixlibs.sh` POST_BUILD step)
  intact; the portable-bundle story depends on it.

## Git

```sh
git status --porcelain        # inspect first; the tree often has WIP
git diff --stat               # review scope before committing
git add -A && git commit -m "..." && git push origin main
```

- Branch is `main`; remote `origin` is
  `git@github.com:Ruaneri-Portela/ElfOnMac.git`.
- Commit messages in this repo are historically PT-BR for ARM64 work
  (`arm64: ...`) — follow the style of recent `git log` entries.
- **Expect a dirty tree**: check `git status` at session start. Uncommitted
  WIP in the files above is the user's work-in-progress — never discard,
  stash, or reset it without being asked. If you are asked to "commit
  and push", include it (after a build/smoke-test pass) and say what was
  included.

---

## Português (BR)

> Este arquivo é o ponto de entrada para agentes de IA (e humanos) que
> trabalham neste repositório. Leia-o antes de alterar código. A
> documentação para usuários está em `README.md` (EN) /
> `README.pt-BR.md` (PT-BR); mantenha os dois sincronizados quando o
> comportamento mudar.

### O que é o projeto

O ElfOnMac carrega **binários ELF64 Linux nativamente no macOS** — sem VM,
sem emulação de CPU, sem recompilar o convidado. Apenas mesma
arquitetura:

- host macOS `arm64` → convidados Linux AArch64 (`src/lib/eom/engine/native/arm64/`)
- host macOS `x86_64` → convidados Linux x86-64 (`src/lib/eom/engine/native/amd64/`)

Apenas os pontos de `syscall` (x86-64) / `svc #0` (ARM64) são patcheados
para trampolines JIT que trocam para a stack/TLS do host, chamam um hook
em C que traduz a syscall Linux para o macOS e retornam restaurando os
registradores do convidado. Todo o resto (loader, VFS, threads, shims
gráficos) está em `README.md` → Project layout.

### Build & execução (não chute caminhos)

```sh
cmake -S . -B build && cmake --build build -j4   # diretório canônico: build/
timeout -k 1 10 ./build/eom ./assets/busybox.elf echo OK        # smoke test ARM64
timeout -k 1 10 ./build/eom ./assets/busybox.elf uname -a
timeout -k 1 10 ./build/eom ./assets/busybox.elf sh -c 'echo abc | tr a-z A-Z'
```

- Diretórios de build locais (`build2/` etc.) são rascunho ignorado pelo
  git; o canônico é `build/`. O `scripts/bundle.sh` é um helper legado de
  empacotamento Intel/MacPorts; veja `docs/USAGE.pt-BR.md` para bundles atuais.
- **Sempre envolva execuções do convidado em `timeout`.** Um convidado
  com falha pode girar para sempre no caminho de recuperação do crash
  handler em `src/lib/eom/core/loader.c` (recuperação de ponteiros / TP-lixo). Uma chamada
  sem `timeout` pode travar a sessão.
- `tests/linux_arm64/hello.elf` atualmente falha/trava no caminho de
  recuperação do loader — fixture conhecida-quebrada, **não** é smoke
  test. Use `assets/busybox.elf`. `tests/linux_arm64/test.elf` espera um loader
  dinâmico (`/lib/ld-linux-aarch64.so.1`) e falha sem o setup de chroot.
- Capstone é necessário nos dois hosts (MacPorts no Intel:
  `sudo port install capstone`; `cmake/ElfOnMac.cmake` procura em
  `/opt/local`, `/opt/homebrew` e `/usr/local`, e `tests/linux_amd64/*.sh`
  usam `ZIG=/opt/local/bin/zig` por padrão). Os dois hosts
  precisam de headers X11 reais para compilar `src/lib/eom/bind/graphics/opengl.c`
  (`brew install libx11` no Apple Silicon, `xorg-libX11` no MacPorts);
  o `CMakeLists.txt` agora rejeita o stub do Tk.framework do SDK, que
  não declara `XOpenDisplay`.

### Chaves de depuração

| Variável | Significado |
|---|---|
| `ELFONMAC_VERBOSE=1` | progresso do loader/JIT, syscalls não mapeadas |
| `ELFONMAC_DEBUG=1` | rastros por syscall + subsistemas (`[DBG]`, `[THR]`, `[RECOVER-TP]`…) |
| `ELFONMAC_LIB_PATH=<dir>` | diretório de shims `.so` do convidado (padrão: `modules/gpu` ao lado do launcher; veja `cmake/GuestModules.cmake`, `src/lib/eom/core/elf/README.pt-BR.md`) |
| `EOM_PTR_RECOVER=1` | liga a recuperação de ponteiros do crash handler em `src/lib/eom/core/loader.c` (desligada por padrão) |
| `EOM_NO_PTR_RECOVER=1` | desliga a recuperação de ponteiro de imagem bruta em `src/lib/eom/syscall/linux_dispatch.c` |
| `EOM_NO_BRIDGE=1` | desliga a ponte de sinais do convidado em `src/lib/eom/syscall/linux_dispatch.c` |
| `EOM_DEBUG_EXEC=1` | rastreia clone/execve/pipe2/dispatch |
| `EOM_DEBUG_ABORT=1` | rastreia o caminho `abort()` do convidado |
| `EOM_CRASH_KEEP_SEGV=1` | mantém o crash handler do ElfOnMac para SIGSEGV/SIGBUS/SIGILL (diagnóstico) |
| `EOM_NO_TP_RECOVER=1` | desliga a recuperação de TP-lixo em `src/lib/eom/core/loader.c` |

Os logs ficam desligados por padrão; não adicione `printf`s incondicionais
em caminhos quentes.

### Mapa de arquitetura (onde mexer)

| Assunto | Arquivos |
|---|---|
| Dispatcher, carregamento ELF, relocações, entrega da stack inicial, crash handler | `src/lib/eom/core/loader.c`, `include/eom/elfonmac.h` |
| Hooks de syscall (ABI convidado → host) | `src/lib/eom/syscall/linux_dispatch.c` (grande; compartilhado), `src/lib/eom/syscall/host_dispatch.c` (implementações do lado host) |
| `/proc` `/sys` `/dev` virtuais | `src/lib/eom/fs/virtual_fs.c` / `include/eom/linuxfs.h` |
| Threads/futex/mutex/condvar | `src/lib/eom/proc/threading.c + threading.h` (caminho x86-64), `src/lib/eom/engine/native/arm64/syscall_hook.c` + `src/lib/eom/syscall/linux_dispatch.c:hook_clone/hook_futex` (ARM64: `__ulock_wait/__ulock_wake` reais, fatias JIT por thread) |
| JIT x86-64 | `src/lib/eom/engine/native/amd64/syscall_hook.c`, `src/lib/eom/engine/native/amd64/emitter.c` — trampolines em bytes, patch de syscall exclusivamente direto `E9 rel32`, fixups de imediatos validados com Capstone com uma passagem opcional do objdump |
| JIT ARM64 | `src/lib/eom/engine/native/arm64/trampoline.s` (assembly) + `src/lib/eom/engine/native/arm64/syscall_hook.c` (slots, patch points). A save frame é montada na stack do convidado e copiada para a fatia de 1 MiB da thread host via `eom_jit_stack_top()` (storage de pthread; cursor em `top-16`). **Não** reintroduza offsets TLS de `__thread` patcheados (o esquema removido `g_thread_jit_sp`): no Darwin o offset de `__thread` vs `TPIDRRO_EL0` difere entre a thread principal e threads criadas via pthread. |
| Convidados dinâmicos / shims | `src/lib/eom/core/elf/dynamic_loader.c/.h` (`DT_NEEDED`, conector de símbolos), `src/lib/eom/bind/x11_shim.c`, `src/lib/eom/bind/gl_shim.c`, host `src/lib/eom/bind/graphics/opengl.c` + `src/lib/eom/bind/graphics/software_renderer.c` (rasterizador de software) |
| Helpers de rede | `src/lib/eom/net/netlink.c`, `src/lib/eom/net/network_helper.c` (fallback nativo `/usr/sbin/traceroute`), `src/lib/eom/fs/dump_helper.c` (caminho nativo de `hexdump`/`xxd`/`od`) |

Invariantes fundamentais:

- As trampolines devem preservar **todos** os registradores/flags do
  convidado exceto o registrador de retorno (`rax`/`x0`) e restaurar o
  `TP`/`FS` do convidado (`TPIDR_EL0` / `arch_prctl`) na saída. O código
  host roda com o TP do host (`g_host_tp`); guardas de TLS do convidado
  usam `tls_guard_enter/restore` — novos retornos antecipados em hooks
  devem passar pelo atributo cleanup, ou o TLS vaza (já foi corrigido
  uma vez; não regreda).
- `clone` no ARM64: a ordem Linux é `clone(flags, stack, ptid, tls, ctid)`
  com dois argumentos extras da trampoline (PC de retorno, ponteiro da
  save frame). `CLONE_CHILD_SETTID` escreve o tid virtual do filho;
  `gettid` devolve `g_guest_tid`. Filhos retomam em `svc+4`, **não** no
  `x30` salvo.
- Sinais: handlers do convidado rodam pela ponte em `src/lib/eom/syscall/linux_dispatch.c`
  com o TP do convidado interrompido; `SIGTRAP` não despacha syscalls x86-64;
  breakpoints legados de TLS e depuração são separados.

### Testes

```sh
# teste unitário de host (apenas src/lib/eom/proc/threading.c)
clang -Iinclude -o /tmp/threading_test tests/threading_test.c src/lib/eom/proc/threading.c -lpthread && /tmp/threading_test

# convidados x86-64 (precisa zig cc -target x86_64-linux-musl; veja tests/linux_amd64/*.sh)
cd tests/linux_amd64 && sh build.sh && cd ../..
timeout -k 1 10 ./build/eom tests/linux_amd64/test_amd64.elf
sh tests/linux_amd64/run_busybox.sh echo hello-from-busybox
sh tests/linux_amd64/sweep.sh        # 401 applets com --help; esperado OK=401 FAIL=0
```

A suíte de regressões portáveis de host (incluindo threading) roda no GitHub
Actions em macOS e Linux com sanitizers, e localmente via
`ctest --test-dir build --output-on-failure` após o build CMake.
O CI nativo macOS também compila as duas arquiteturas e testa ELFs inválidos
além do smoke test BusyBox ARM64. A validação mais ampla de convidados/JIT
continua manual. Informe quando não puder executá-los.

### Convenções

- Comentários/logs existentes misturam PT/EN; comentários novos devem ser
  curtos e factuais. Prefira inglês na documentação nova e mantenha o
  espelho PT-BR atualizado no mesmo commit.
- A documentação é bilíngue por pares: `README.md` ↔ `README.pt-BR.md`,
  `PROCESS_STARTUP.md` ↔ `PROCESS_STARTUP.pt-BR.md`,
  `docs/ARCHITECTURE.md` ↔ `docs/ARCHITECTURE.pt-BR.md`,
  `src/lib/eom/core/elf/README.md` ↔ `src/lib/eom/core/elf/README.pt-BR.md`. `README-ElfOnMac.md`,
  `docs/ARQUITETURA.md` e os `PROCESS_STARTUP*.md` da raiz são
  redirecionamentos/stubs legados mantidos para links antigos — não adicione
  conteúdo novo lá.
- Não commite saídas de build (`build/`, `build2/`, `dist/`), binários
  convidados gerados nos testes nem caches `/tmp/elfonmac_*`; o
  `.gitignore` cobre os casos óbvios — confira `git status` antes de
  commitar mesmo assim.
- Mantenha o esquema de rpath `@loader_path` do CMake (passo POST_BUILD
  com `scripts/fixlibs.sh`); a história do bundle portátil depende dele.

### Git

```sh
git status --porcelain        # inspecione primeiro; a árvore costuma ter WIP
git diff --stat               # revise o escopo antes de commitar
git add -A && git commit -m "..." && git push origin main
```

- A branch é `main`; o remoto `origin` é
  `git@github.com:Ruaneri-Portela/ElfOnMac.git`.
- As mensagens históricas do repo são PT-BR para o trabalho ARM64
  (`arm64: ...`) — siga o estilo de `git log` recente.
- **Espere uma árvore suja**: rode `git status` no início da sessão. WIP
  não commitado nos arquivos acima é trabalho em andamento do usuário —
  nunca descarte, faça stash ou reset sem ser pedido. Se pedirem
  "commit e push", inclua-o (após build/smoke test) e diga o que foi incluído.

### Root/bind and libc fallback

Path translation is in `src/lib/eom/fs/path_resolver.c`; CLI parsing in
`src/lib/eom/core/loader.c` and `src/bin/eom/main.c`; shared path hooks in
`src/lib/eom/syscall/linux_dispatch.c`. Keep binds in execve arguments; binds are
listed in `/proc/mounts` (generated in `src/lib/eom/fs/virtual_fs.c`, because
`proc_refresh` regenerates the file on every open). The libc bridge lives in
`src/lib/eom/bind/libc/` (`bridge.c`, `linker.c`, `startup.S`, `libc_stub*.h`);
never use unrestricted dlsym or Darwin FILE/pthread structures as Linux ABI.
Native CI builds real ELF fixtures on Linux and runs `tests/libc_stub_regression.py`
on both macOS architectures.

### Root/bind e fallback de libc

A tradução de caminhos fica em `src/lib/eom/fs/path_resolver.c`, o parsing de CLI
em `src/lib/eom/core/loader.c` e `src/bin/eom/main.c`, e os hooks de caminho
compartilhados em `src/lib/eom/syscall/linux_dispatch.c`. Preserve binds no execve;
os binds aparecem em `/proc/mounts` (gerado em `src/lib/eom/fs/virtual_fs.c`, pois
`proc_refresh` regenera o arquivo a cada open).
A ponte de libc fica em `src/lib/eom/bind/libc/` (`bridge.c`, `linker.c`,
`startup.S`, `libc_stub*.h`); não use dlsym sem limites
nem estruturas FILE/pthread Darwin como ABI Linux. CI nativo testa ELFs reais
via `tests/libc_stub_regression.py` nas duas arquiteturas.

## Source naming and formatting

Use descriptive English snake_case filenames, grouping runtime code under `src/lib/eom/core`, `src/lib/eom/bind`, `src/lib/eom/engine`, `src/lib/eom/syscall`, `src/lib/eom/fs`, `src/lib/eom/net`, `src/lib/eom/sys` and `src/lib/eom/proc`. Preserve public ABI names and SONAMEs. Use the root `.clang-format` and `.editorconfig`; format changed C code, not unrelated files or imported headers.
