# Paridade de recursos do elfuse

A comparação abaixo registra o escopo da paridade com elfuse. A matriz atual de hosts e motores está em [Motores](ENGINES.pt-BR.md).

[English](ELFUSE_PARITY.md) · **Português (BR)** · [Compatibilidade](COMPATIBILITY.pt-BR.md)

Esta matriz compara o conjunto de recursos solicitado do
[elfuse](https://github.com/sysprog21/elfuse) com o ElfOnMac. “Parcial”
significa que existe uma implementação, mas ela não cumpre todo o comportamento
ou toda a evidência descritos pelo alvo. Suporte no backend nativo não implica
o mesmo suporte no HVF.

| Recurso solicitado | Estado no ElfOnMac |
| --- | --- |
| Um único binário macOS assinado com menos de 1 MiB; sem daemon ou imagem de disco obrigatórios | Não atendido pelo `build/eom` ARM64 medido em 2026-12-23: ele é um launcher assinado ad-hoc de 37.056 bytes com uma dylib de runtime separada de 2.509.968 bytes. A verificação codesign passa, mas o launcher não é autocontido. Não exige daemon host nem imagem de disco. |
| Inicialização da VM em milissegundos e syscall em microssegundos | Não demonstrado para HVF. Neste host M4 Pro/macOS 27.3.1, `tests/bench.py` mediu startup ARM64 nativo em 41,1 ms (mediana, AOT desligado) e operações guest getpid/read/futex em 388 ns/1,74 us/4,18 us. São medições do EOM nativo, não do startup/syscalls do HVF; a execução x86-64 foi ignorada porque `build-x64/eom` não existe. |
| Execução em Apple Silicon via Hypervisor.framework | Parcial. Existe um backend ARM64 HVF experimental; veja [resultados e limites do HVF](../src/lib/eom/engine/hvf/arm64/README.md). |
| ELFs Linux AArch64 estáticos e dinâmicos | Parcial no HVF. Os caminhos estáticos e de interpretador dinâmico/`DT_NEEDED` rodam, mas a compatibilidade ampla de TLS/IFUNC dinâmicos ainda está incompleta. |
| ELFs Linux x86-64 via Rosetta, detecção automática do ELF e `--no-rosetta` | Parcial. No Apple Silicon, um launcher ARM64 detecta um ELF x86-64 e reexecuta sua fatia x86-64 sob Rosetta; `--no-rosetta` desativa isso. Um launcher universal temporário foi exercitado com Rosetta instalado: os quatro casos x86-64 BusyBox da suíte de aceitação passaram e produziram a saída esperada. Isso não comprova compatibilidade completa de ELFs nem valida um bundle de release. |
| Processos, até 64 threads HVF, sinais, timers, futex PI e polling | Parcial no HVF. O runner tem 64 slots de threads e sinais, timers, polling e operações PI de lock/requeue testados via implementação compartilhada de futex. `fork` ainda retorna ENOSYS; o aumento de prioridade pelo escalonador host e a semântica completa de morte robusta do dono não são modelados. |
| Acesso direto ao sistema de arquivos macOS sem overlay ou camada de volumes | Implementado por chamadas traduzidas ao sistema de arquivos host, caminhos root e binds; não se afirma comportamento de caminho idêntico ao elfuse. |
| Nomes Linux byte-exatos sob `--sysroot`, inclusive colisões de maiúsculas/minúsculas no APFS case-folding | Não implementado nem validado. |
| `/proc` sintético e `/dev` selecionado | Parcial. EOM nativo e HVF expõem visões sintéticas; arquivos e comportamentos disponíveis não são idênticos aos do elfuse. |
| Passthrough USB via IOKit e usbdevfs, incluindo enumeração, transferências e URBs | Parcial. `--usb` opt-in enumera dispositivos USB e implementa caminhos usbdevfs de control/bulk/interrupt/isochronous e URBs, com regressão por backend falso. O funcionamento em dispositivos físicos não foi verificado; a captura pode falhar e `DISCARDURB` não garante cancelamento individual no hardware. |
| Controles USB expostos como dispositivos Linux de entrada | Parcial. `--gamepad` opt-in mapeia botões, eixos e direcional HID compatíveis para `/dev/input/eventN`; o fluxo joydev em `/dev/input/jsN` escala intervalos dos eixos para valores com sinal de 16 bits e oferece ioctls de metadados/mapas. Também ativa `--usb`. Mapeamento completo de capacidades/calibração e validação com controles físicos ainda faltam. |
| Passthrough de portas seriais USB | Parcial. `--serial` opt-in mapeia nomes reconhecidos de `/dev/cu.*` do host para nós Linux `ttyUSB`/`ttyACM`, lista os nós virtuais em `/dev` do convidado e traduz flags Linux de abertura. A enumeração é um snapshot na inicialização com identificação por nome; nenhum hardware serial foi validado. |
| FUSE interno do convidado (`/dev/fuse`, `mount("fuse")`) | Parcial no caminho de syscalls nativo. Um `/dev/fuse` baseado em socketpair suporta INIT, LOOKUP, GETATTR, ACCESS, STATFS, SETATTR (modo, dono/grupo, horários e tamanho), CREATE (para `open(O_CREAT)`), MKDIR, MKNOD, UNLINK, RMDIR, RENAME/RENAME2 (NOREPLACE e EXCHANGE), LINK, SYMLINK, READLINK, OPEN, READ/WRITE com append, posicionais e vetoriais, locks POSIX/flock, FALLOCATE, SEEK_DATA/SEEK_HOLE, SET/GET/LIST/REMOVE XATTR, FLUSH, FSYNC/FSYNCDIR, OPENDIR, READDIR, RELEASE, RELEASEDIR e FORGET. Alvos relativos e absolutos dentro do mount são seguidos com detecção de loops; caminhos que saem do mount não são resolvidos entre filesystems. Os headers FUSE carregam os IDs efetivos do convidado; ACCESS escolhe IDs reais ou efetivos conforme `AT_EACCESS`. Semântica mais ampla de permissões/credenciais e mais opções de montagem não estão implementadas; nenhum ELF convidado foi validado ponta a ponta. |
| Servidor GDB Remote Serial Protocol embutido | Não implementado. Controles existentes do crash handler não fornecem um servidor RSP. |
| Matriz diferencial QEMU e suíte Rosetta de aceitação separada | Existe o harness JSONL independente `tests/elfuse_acceptance.py`. Na execução mais recente, os quatro casos BusyBox nativos e os quatro via Rosetta passaram, com correspondência de saída nos quatro pares; QEMU foi ignorado porque não foi configurado rootfs. Os cinco self-checks dos helpers passaram. Rosetta usou launcher/runtime universal temporário, não um bundle de release. |

## Trabalho incremental atual

O HVF agora encaminha `FUTEX_LOCK_PI`, `FUTEX_UNLOCK_PI`,
`FUTEX_TRYLOCK_PI`, `FUTEX_WAIT_REQUEUE_PI` e `FUTEX_CMP_REQUEUE_PI` à
implementação compartilhada de futex do EOM após validar os intervalos de
memória do convidado. Isso fornece a mesma semântica emulada de propriedade e
handoff do backend nativo; não aumenta a prioridade da thread host.
`hvf_pi_futex_regression` e `hvf_pi_requeue_regression` exercitam o novo
caminho quando o toolchain de convidados AArch64 e o entitlement HVF estão
disponíveis.

O trabalho de I/O nativo adiciona regressões com backend falso para
transferências usbdevfs, listagens USB virtuais, mapeamento serial e entrega
de eventos de entrada Linux. Esses testes validam a ABI visível ao convidado
sem hardware conectado; não certificam a captura por IOKit nem o
comportamento físico de USB/serial/controles.

O backend FUSE é uma ponte de protocolo in-process: o daemon FUSE do convidado
lê e escreve em `/dev/fuse`, enquanto as requisições do filesystem são
encaminhadas por socketpair. Os locks POSIX e BSD são negociados somente quando
o daemon e a versão do protocolo os suportam. `fuse_fs_regression` usa um
daemon convidado falso para exercitar o subconjunto implementado, tradução de
intervalos de lock, liberação de flock, `open(O_CREAT)`/`O_EXCL`,
mkdir/unlink/rmdir, modo/umask e encerramento; não demonstra um ELF de
filesystem FUSE real nem compatibilidade Linux FUSE completa.

Estas notas descrevem o estado da implementação, não uma certificação de
compatibilidade Linux ou desempenho. Veja [Compatibilidade](COMPATIBILITY.pt-BR.md)
para a política de evidências e a validação atual por plataforma.
