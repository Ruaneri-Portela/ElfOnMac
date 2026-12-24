# Paridade de recursos do elfuse

[English](ELFUSE_PARITY.md) · **Português (BR)** · [Compatibilidade](COMPATIBILITY.pt-BR.md)

Esta matriz compara o conjunto de recursos solicitado do
[elfuse](https://github.com/sysprog21/elfuse) com o ElfOnMac. “Parcial”
significa que existe uma implementação, mas ela não cumpre todo o comportamento
ou toda a evidência descritos pelo alvo. Suporte no backend nativo não implica
o mesmo suporte no HVF.

| Recurso solicitado | Estado no ElfOnMac |
| --- | --- |
| Um único binário macOS assinado com menos de 1 MiB; sem daemon ou imagem de disco obrigatórios | Não atendido pelo build ARM64 atual: ele gera um launcher de 36.976 bytes e uma dylib de runtime separada de 2.348.384 bytes. O launcher passa na verificação de assinatura ad-hoc, mas não é um artefato autocontido. Não exige daemon nem imagem de disco. |
| Inicialização da VM em milissegundos e syscall em microssegundos | Não verificado para HVF. `tests/bench.py` mede workloads dos launchers nativos ARM64 e x86-64, não a inicialização de VM ou o caminho de syscall do HVF. |
| Execução em Apple Silicon via Hypervisor.framework | Parcial. Existe um backend ARM64 HVF experimental; veja [resultados e limites do HVF](../src/lib/eom/engine/hvf/arm64/README.md). |
| ELFs Linux AArch64 estáticos e dinâmicos | Parcial no HVF. Os caminhos estáticos e de interpretador dinâmico/`DT_NEEDED` rodam, mas a compatibilidade ampla de TLS/IFUNC dinâmicos ainda está incompleta. |
| ELFs Linux x86-64 via Rosetta, detecção automática do ELF e `--no-rosetta` | Parcial por outro caminho. Um launcher EOM x86-64 pode rodar sob o Rosetta do macOS, mas um launcher ARM64 ainda não escolhe um convidado Linux x86-64 pelo cabeçalho ELF; `--no-rosetta` não existe. |
| Processos, até 64 threads HVF, sinais, timers, futex PI e polling | Parcial no HVF. Existem ciclo de vida de processos, 64 slots de threads, entrega de sinais ao convidado, timers e polling. Operações PI de lock/requeue agora usam a implementação compartilhada de futex; o aumento de prioridade pelo escalonador host e a semântica completa de morte robusta do dono não são modelados. |
| Acesso direto ao sistema de arquivos macOS sem overlay ou camada de volumes | Implementado por chamadas traduzidas ao sistema de arquivos host, caminhos root e binds; não se afirma comportamento de caminho idêntico ao elfuse. |
| Nomes Linux byte-exatos sob `--sysroot`, inclusive colisões de maiúsculas/minúsculas no APFS case-folding | Não implementado nem validado. |
| `/proc` sintético e `/dev` selecionado | Parcial. EOM nativo e HVF expõem visões sintéticas; arquivos e comportamentos disponíveis não são idênticos aos do elfuse. |
| Passthrough USB via IOKit e usbdevfs, incluindo enumeração, transferências e URBs | Parcial. `--usb` opt-in enumera dispositivos USB e implementa caminhos usbdevfs de control/bulk/interrupt/isochronous e URBs, com regressão por backend falso. O funcionamento em dispositivos físicos não foi verificado; a captura pode falhar e `DISCARDURB` não garante cancelamento individual no hardware. |
| Controles USB expostos como dispositivos Linux de entrada | Parcial. `--gamepad` opt-in mapeia botões, eixos e direcional HID compatíveis para eventos `/dev/input/eventN`; também ativa `--usb`. A API legada `/dev/input/jsN` e a validação com controles físicos estão ausentes. |
| Passthrough de portas seriais USB | Parcial. `--serial` opt-in mapeia nomes reconhecidos de `/dev/cu.*` do host para nós Linux `ttyUSB`/`ttyACM` e traduz flags Linux de abertura. A enumeração é um snapshot na inicialização com identificação por nome; nenhum hardware serial foi validado. |
| FUSE interno do convidado (`/dev/fuse`, `mount("fuse")`) | Não implementado. |
| Servidor GDB Remote Serial Protocol embutido | Não implementado. Controles existentes do crash handler não fornecem um servidor RSP. |
| Matriz diferencial QEMU e suíte Rosetta de aceitação separada | Ainda não existe como matriz autocontida. Os testes nativos/por arquitetura estão documentados em [Testes](TESTING.pt-BR.md). |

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

Estas notas descrevem o estado da implementação, não uma certificação de
compatibilidade Linux ou desempenho. Veja [Compatibilidade](COMPATIBILITY.pt-BR.md)
para a política de evidências e a validação atual por plataforma.
