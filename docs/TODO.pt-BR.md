# TODO

Trabalho em aberto nesta árvore. A [Compatibilidade](COMPATIBILITY.pt-BR.md)
continua sendo a matriz canônica de suporte; esta página só acompanha
pendências acionáveis. Mantenha as duas versões de idioma em sincronia.

## Paridade dos motores

Referência: [Motores](ENGINES.pt-BR.md).

- [ ] Validar Unicorn i386/PPC32/PPC64 e FEX i386/x86-64 nos hosts aplicáveis.
- [ ] Integrar caminhos EOM estáticos com memória, VFS, rootfs, ABI de estruturas e linker dinâmico.
- [ ] Implementar relocations, dyld e thunks PPC32/PPC64 do MOM, incluindo endianness, TLS e Mach IPC.
- [ ] Cobrir apps PPC reais, frameworks e gráficos com testes de aceitação.
- [ ] Ampliar endereçamento PPC64 além da janela limitada e testar ELFv1/ELFv2 e estados de CPU.


## Máscara de caminhos no chroot

- [x] `/proc/mounts` e `mountinfo`: raiz e binds reportam `/dev/eom`.
- [x] `/proc/<pid>/maps` e `smaps`: caminhos são rebaseados na raiz do
      convidado; o que está fora vira `/dev/eom`.
- [x] `/proc/<pid>/{cwd,root,exe,fd,cmdline,environ}` seguem a visão do
      convidado.
- [x] `/dev/eom` é o executável do launcher (hardlink) e pode ser executado.
- [x] O ambiente do macOS não é encaminhado para o convidado no chroot.
- [x] Lançamento aninhado por `/dev/eom` herda raiz, binds e credenciais:
      `/dev/eom /bin/sh` executa o shell do rootfs, nunca o do macOS.
- [x] Rever os serviços encaminhados com o XQuartz aberto (`--x11`):
      `DISPLAY`, `XAUTHORITY`, entradas de `/dev/x11` e conexão do convidado
      passaram em `tests/x11_forwarding_smoke.py`.
- [ ] Validar `--chroot-hard macos` e `sudo --no-root` num chroot real
      (encaminhamento de `SUDO_UID`/`SUDO_GID`); ambos exigem root. O teste
      privilegiado agora cobre os dois caminhos.
- [x] Auditar as superfícies restantes do kernel por caminhos do host
      (`/proc/net/*`, netlink, `SO_PEERCRED`, `SCM_CREDENTIALS`) com serviços
      ligados. As visões `/proc/net` são sintetizadas, interfaces e rotas
      seguem a allowlist de rede, e credenciais peer usam uid/gid virtuais;
      testes de VFS, política de rede e XQuartz passaram.

## `--no-root`

- [x] Encaminhar uid/gid/grupos, nomes de passwd/group, status do `/proc`,
      dono de arquivos, `si_uid` de sinais, shm SysV e helpers de BPF.
- [x] Sobreviver a exec em processo e exec real; o backend HVF aceita a opção.
- [x] As expectativas do `bb_functional.py` em modo root para `whoami`/`groups`,
      `PATH`, `USER` e `HOME` correspondem à camada de credenciais virtuais e
      ao ambiente sanitizado do chroot.
- [x] O despacho HVF de `getgroups` foi implementado e é coberto por
      `hvf_smoke.py`.

## Firefox

- [x] O ambiente definido pelo convidado sobrevive ao exec nos processos
      filhos.
- [x] O filho do fork não toca mais nos locks do registro compartilhado antes
      de retornar.
- [ ] A inicialização headless ainda falha após lançar o processo de conteúdo.
      O convidado Alpine reproduz `ForkServer: SubprocessExecInfo receive
      error` e SIGSEGV de um filho em `libxul`; forçar exec in-process evita
      essa mensagem, mas não gera screenshot.
- [ ] O teste VA-API do convidado não abre o render node (`renderDeviceFD`).
      Este host não tem render node em `/dev/dri`, então a validação de
      hardware continua indisponível.

## Documentação

- [x] `USAGE`, `TESTING` e `X11_PULSEAUDIO` atualizados em EN/PT-BR.
- [x] `tests/no_root_identity_smoke.py` cobre encaminhamento de identidade,
      exec aninhado, filtragem do ambiente interno e ocultação de caminhos do
      host; o teste faz parte do CTest.
- [x] As expectativas do `bb_functional.py` correspondem ao ambiente
      sanitizado do chroot (`PATH`, `USER`, `HOME`).
