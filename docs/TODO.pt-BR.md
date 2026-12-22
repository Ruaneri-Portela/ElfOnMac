# TODO

Trabalho em aberto nesta árvore. A [Compatibilidade](COMPATIBILITY.pt-BR.md)
continua sendo a matriz canônica de suporte; esta página só acompanha
pendências acionáveis. Mantenha as duas versões de idioma em sincronia.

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
- [ ] Rever os serviços encaminhados com o XQuartz aberto (`--x11`):
      `DISPLAY`, `XAUTHORITY` e entradas de `/dev/x11`.
- [ ] Validar `--chroot-hard macos` e `sudo --no-root` num chroot real
      (encaminhamento de `SUDO_UID`/`SUDO_GID`); ambos exigem root.
- [ ] Auditar as superfícies restantes do kernel por caminhos do host
      (`/proc/net/*`, netlink, `SO_PEERCRED`, `SCM_CREDENTIALS`) com serviços
      ligados.

## `--no-root`

- [x] Encaminhar uid/gid/grupos, nomes de passwd/group, status do `/proc`,
      dono de arquivos, `si_uid` de sinais, shm SysV e helpers de BPF.
- [x] Sobreviver a exec em processo e exec real; o backend HVF aceita a opção.
- [ ] As expectativas do `bb_functional.py` em modo root para `whoami`/`groups`
      são anteriores à camada de credenciais virtuais (já falhavam antes do
      `--no-root`).
- [ ] `getgroups` ainda não é suportado no HVF.

## Firefox

- [x] O ambiente definido pelo convidado sobrevive ao exec nos processos
      filhos.
- [x] O filho do fork não toca mais nos locks do registro compartilhado antes
      de retornar.
- [ ] A inicialização headless ainda gira depois do lançamento do processo de
      conteúdo (`about:blank` nunca termina); o handshake de exec-info do
      fork server falha de forma intermitente.
- [ ] O teste VA-API do convidado não abre o render node (`renderDeviceFD`).

## Documentação

- [x] `USAGE`, `TESTING` e `X11_PULSEAUDIO` atualizados em EN/PT-BR.
- [x] `tests/no_root_identity_smoke.py` cobre o encaminhamento de identidade
      e a ocultação de caminhos do host.
- [ ] Manter as expectativas do `bb_functional.py` alinhadas ao ambiente
      sanitizado do chroot (`PATH`, `USER`, `HOME`).
