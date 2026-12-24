#ifndef EOM_GUEST_PATHS_H
#define EOM_GUEST_PATHS_H
#include <stddef.h>
#define EOM_MAX_BINDS 32
#define EOM_PATH_CAP 4096

/* Startup configuration; immutable while guest threads are running. */
int eom_bind_add(const char *spec);
/* Bind the X11 Unix socket named by DISPLAY under /dev/x11 and return the
 * guest path of the socket (empty when --x11 did not set it up). */
int eom_x11_enable(void);
const char *eom_x11_socket(void);
/* Short :N DISPLAY when the conventional /tmp/.X11-unix socket is exposed
 * (empty when only the /dev/x11 path form is available). */
const char *eom_x11_display(void);
/* Mask Xauthority under /dev/x11 (guest: /dev/x11/Xauthority). */
int eom_x11_authority(const char *host_path);
/* Mask the PulseAudio native socket at /dev/pulseaudio/native and return its
 * guest path; the host socket is exposed for the startup probe. */
int eom_pulseaudio_enable(void);
const char *eom_pulseaudio_socket(void);
const char *eom_pulseaudio_host_socket(void);
/* Expose an extra PulseAudio file (cookie, client.conf) in /dev/pulseaudio. */
int eom_pulseaudio_forward_file(const char *name, const char *host_path);
/* Mask a running Wayland compositor socket (Cocoa-Way by default) under
 * /dev/wayland and return the guest path of the socket. */
int eom_wayland_enable(void);
const char *eom_wayland_socket(void);
const char *eom_wayland_host_socket(void);
/* Lista os nomes mascarados sob um diretorio virtual (/dev/x11,
 * /dev/pulseaudio), um por linha. -1 quando nao ha entradas. */
int eom_mask_dir_list(const char *dir, char *out, size_t cap);
/* Rebuilds the /dev/x11 and /dev/pulseaudio masks after a real exec: the
 * fresh loader has an empty mask table but keeps the EOM_* environment. */
int eom_forwarded_replay(void);
size_t eom_bind_count(void);
const char *eom_bind_spec(size_t i);
const char *eom_bind_source(size_t i);
const char *eom_bind_target(size_t i);
int eom_path_map(const char *root, const char *proc, int dirfd,
                 const char *path, int follow_final, char *out, size_t cap);
int eom_path_reverse(const char *root, const char *proc, const char *host,
                     char *out, size_t cap);
int eom_path_canonicalize(const char *root, const char *proc,
                          const char *guest, char *out, size_t cap);
/* Visao do convidado de um caminho do host. Dentro do chroot a raiz, binds,
 * /dev e /tmp sao rebaseados; o que ficou de fora vira /dev/eom/<nome>. */
int eom_path_guest_view(const char *root, const char *host, char *out, size_t cap);
/* Entra num chroot aninhado: host_root vira a nova raiz do convidado.
 * guest_root e a visao do convidado dessa raiz no namespace atual, usada
 * para rebasear binds e mascaras que vivem abaixo dela. Devolve a nova raiz
 * (valida ate o proximo chroot) ou NULL com errno. */
const char *eom_chroot_enter(const char *host_root, const char *guest_root);
/* Arvore sintetica de /dev para o chroot (devices do host com nomes Linux). */
int eom_dev_init(const char *root);
const char *eom_dev_root(void);
/* Executavel do launcher exposto ao convidado como /dev/eom. */
void eom_launcher_exec_set(const char *path);
/* Blocos visiveis no /dev sintetico (--block): nomes Linux (sda, sdb1)
 * ou "all"/"none". Padrao dentro do chroot: nenhum. */
int eom_block_add(const char *spec);
int eom_block_allowed(const char *name);
/* Chroot nativo do macOS (--chroot-hard MODE), exige root:
 * one-shot (sem ambiente sintetico), userland (ambiente Linux completo)
 * ou macos (executa um binario Mach-O dentro da raiz). */
enum {
  EOM_HARD_NONE = 0,
  EOM_HARD_ONESHOT,
  EOM_HARD_USERLAND,
  EOM_HARD_MACOS
};
int eom_hard_mode_set(const char *mode);
int eom_hard_mode(void);
const char *eom_hard_mode_name(void);
int eom_hard_prepare(const char *root, int mode);
int eom_hard_enter(const char *root);
int eom_hard_entered(void);
/* uid/gid do dono original do rootfs (mapeados para 0 no chroot nativo). */
int eom_hard_owner_uid(void);
int eom_hard_owner_gid(void);
/* /tmp privado (gerado em /tmp ou fixado por --tmp/--tmp_path, estavel
 * entre execs). force != NULL tambem vale dentro do chroot. */
int eom_tmp_init(const char *force);
const char *eom_tmp_root(void);
#endif
