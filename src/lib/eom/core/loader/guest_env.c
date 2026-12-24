/* Guest environment construction, extracted from loader.c. */
#include "eom/core/loader/guest_env.h"

#include "eom/elfonmac.h"
#include "eom/guest_paths.h"

#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

const char **g_guest_envp;
int g_guest_envc;
/* Owned copy of the environment handed to the next guest image. environ can
 * be reallocated by setenv/unsetenv between image setup and arch_enter (apk
 * triggers do exactly that), so a borrowed pointer is not safe. */
const char **eom_env_snapshot(const char *const *src, int count) {
  static const char *snap[4096];
  static char *owned[4096];
  static int owned_n;
  for (int i = 0; i < owned_n; i++)
    free(owned[i]);
  owned_n = 0;
  if (count > 4095)
    count = 4095;
  for (int i = 0; i < count; i++) {
    char *copy = src && src[i] ? strdup(src[i]) : NULL;
    snap[i] = copy ? copy : "";
    if (copy)
      owned[owned_n++] = copy;
  }
  snap[count] = NULL;
  return snap;
}

/* No chroot o ambiente do macOS nao atravessa para o Linux: so variaveis
 * neutras sobrevivem, listas de caminhos sao filtradas pela visao do convidado
 * e identidade/navegacao sao reconstruidas. */
static int guest_env_keep(const char *name) {
  static const char *const keep[] = {
      "TERM", "COLORTERM", "LANG", "LANGUAGE", "TZ", "LESS", "PAGER",
      "EDITOR", "VISUAL", "LP_NUM_THREADS",
      "http_proxy", "https_proxy", "ftp_proxy", "no_proxy", "all_proxy",
      "HTTP_PROXY", "HTTPS_PROXY", "FTP_PROXY", "NO_PROXY", "ALL_PROXY",
      "LD_PRELOAD",
      NULL};
  for (int i = 0; keep[i]; i++)
    if (!strcmp(name, keep[i]))
      return 1;
  if (!strncmp(name, "LC_", 3))
    return 1;
  /* Graphics debugging knobs (Mesa/Zink/GLX) requested by the user. */
  if (!strncmp(name, "MESA_", 5) || !strncmp(name, "GALLIUM_", 8) ||
      !strncmp(name, "ZINK_", 5) || !strncmp(name, "LIBGL_", 6) ||
      !strncmp(name, "EGL_", 4) || !strncmp(name, "SDL_", 4))
    return 1;
  return 0;
}
static int guest_env_path_visible(const char *path, size_t len) {
  char p[EOM_PATH_CAP];
  if (!len || len >= sizeof(p))
    return 0;
  memcpy(p, path, len);
  p[len] = 0;
  if (p[0] != '/')
    return 0;
  for (size_t i = 0; i < eom_bind_count(); i++) {
    const char *t = eom_bind_target(i);
    size_t l = t ? strlen(t) : 0;
    if (l && !strncmp(p, t, l) && (p[l] == '/' || p[l] == 0))
      return 1;
  }
  char host[EOM_PATH_CAP];
  const char *m = map_guest_path(p, host, sizeof(host));
  struct stat st;
  return m && stat(m, &st) == 0;
}
static int guest_env_path_list(const char *value, char *out, size_t cap) {
  size_t k = 0;
  for (const char *p = value; p && *p;) {
    const char *end = strchr(p, ':');
    size_t l = end ? (size_t)(end - p) : strlen(p);
    if (guest_env_path_visible(p, l)) {
      if (k && k + 1 < cap)
        out[k++] = ':';
      size_t c = l < cap - k - 1 ? l : cap - k - 1;
      memcpy(out + k, p, c);
      k += c;
    }
    p = end ? end + 1 : NULL;
  }
  out[k] = 0;
  return (int)k;
}
static int guest_env_add(char **items, int *n, int max, const char *name,
                         const char *value) {
  if (!value || !*value || *n >= max)
    return 0;
  size_t l = strlen(name) + strlen(value) + 2;
  char *s = malloc(l);
  if (!s)
    return -1;
  snprintf(s, l, "%s=%s", name, value);
  items[(*n)++] = s;
  return 0;
}
const char **eom_chroot_env_snapshot(int *count, int x11, int pulse,
                                     int wayland, int vaapi, int gpu,
                                     const char *invocation) {
  extern char **environ;
  enum { ENV_MAX = 4096 };
  static char *items[ENV_MAX];
  int n = 0;
  char path_list[EOM_PATH_CAP] = "", ld_list[EOM_PATH_CAP] = "";
  for (int i = 0; environ && environ[i] && n < ENV_MAX - 16; i++) {
    const char *e = environ[i];
    const char *eq = strchr(e, '=');
    if (!eq)
      continue;
    size_t nl = (size_t)(eq - e);
    char name[64];
    if (nl >= sizeof(name))
      continue;
    memcpy(name, e, nl);
    name[nl] = 0;
    if (!strcmp(name, "PATH"))
      guest_env_path_list(eq + 1, path_list, sizeof(path_list));
    else if (!strcmp(name, "LD_LIBRARY_PATH"))
      guest_env_path_list(eq + 1, ld_list, sizeof(ld_list));
    else if (guest_env_keep(name))
      items[n++] = strdup(e);
  }
  static const char *const chrome_runtime_dirs[] = {
      "/opt/google/runtime/lib/aarch64-linux-gnu",
      "/opt/google/runtime/usr/lib/aarch64-linux-gnu", NULL};
  if (invocation && !strncmp(invocation, "/opt/google/chrome/", 19)) {
    char chrome_runtime[EOM_PATH_CAP] = "";
    for (size_t i = 0; chrome_runtime_dirs[i]; i++) {
      size_t len = strlen(chrome_runtime_dirs[i]);
      if (!guest_env_path_visible(chrome_runtime_dirs[i], len))
        continue;
      size_t used = strlen(chrome_runtime);
      snprintf(chrome_runtime + used, sizeof(chrome_runtime) - used, "%s%s",
               used ? ":" : "", chrome_runtime_dirs[i]);
    }
    char joined[EOM_PATH_CAP];
    if (chrome_runtime[0] &&
        snprintf(joined, sizeof(joined), "%s%s%s", chrome_runtime,
                 ld_list[0] ? ":" : "", ld_list) < (int)sizeof(joined))
      snprintf(ld_list, sizeof(ld_list), "%s", joined);
  }
  if (!path_list[0])
    snprintf(path_list, sizeof(path_list),
             "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin");
  guest_env_add(items, &n, ENV_MAX, "PATH", path_list);
  guest_env_add(items, &n, ENV_MAX, "LD_LIBRARY_PATH", ld_list);
  guest_env_add(items, &n, ENV_MAX, "TMPDIR", "/tmp");
  const char *home = getenv("HOME");
  if (eom_guest_uid() == 0) {
    guest_env_add(items, &n, ENV_MAX, "HOME", "/root");
  } else {
    char hv[EOM_PATH_CAP] = "";
    if (home && !strncmp(home, "/Users", 6) && (!home[6] || home[6] == '/'))
      snprintf(hv, sizeof(hv), "/home%s", home + 6);
    else if (home && !eom_path_guest_view(g_chroot_dir, home, hv, sizeof(hv)) &&
             strcmp(hv, "/dev/eom")) {
      /* ja e um caminho visivel do convidado */
    } else {
      struct passwd *pw = getpwuid((uid_t)eom_guest_uid());
      if (pw && pw->pw_name)
        snprintf(hv, sizeof(hv), "/home/%s", pw->pw_name);
      else
        snprintf(hv, sizeof(hv), "/");
    }
    guest_env_add(items, &n, ENV_MAX, "HOME", hv);
  }
  {
    char cwd[EOM_PATH_CAP], pwd[EOM_PATH_CAP];
    if (getcwd(cwd, sizeof(cwd)) &&
        !eom_path_reverse(g_chroot_dir, NULL, cwd, pwd, sizeof(pwd)))
      guest_env_add(items, &n, ENV_MAX, "PWD", pwd);
    else
      guest_env_add(items, &n, ENV_MAX, "PWD", "/");
  }
  {
    struct passwd *pw = getpwuid((uid_t)eom_guest_uid());
    const char *name = pw ? pw->pw_name : (eom_guest_uid() == 0 ? "root" : "user");
    guest_env_add(items, &n, ENV_MAX, "USER", name);
    guest_env_add(items, &n, ENV_MAX, "LOGNAME", name);
  }
  if (x11) {
    const char *d = eom_x11_display();
    if (!d || !*d)
      d = eom_x11_socket();
    /* TCP displays (e.g. MacXServer on 127.0.0.1:0) have no unix socket:
     * eom_x11_enable() forwards the host display string unchanged. */
    if (!d || !*d)
      d = getenv("DISPLAY");
    guest_env_add(items, &n, ENV_MAX, "DISPLAY", d);
    const char *auth = getenv("XAUTHORITY");
    if (auth && *auth) {
      if (!strcmp(auth, "/dev/x11/Xauthority")) {
        guest_env_add(items, &n, ENV_MAX, "XAUTHORITY", auth);
      } else {
        char view[EOM_PATH_CAP];
        if (!eom_path_guest_view(g_chroot_dir, auth, view, sizeof(view)) &&
            strcmp(view, "/dev/eom"))
          guest_env_add(items, &n, ENV_MAX, "XAUTHORITY", view);
      }
    }
  }
  if (pulse) {
    guest_env_add(items, &n, ENV_MAX, "PULSE_SERVER", getenv("PULSE_SERVER"));
    guest_env_add(items, &n, ENV_MAX, "PULSE_COOKIE", getenv("PULSE_COOKIE"));
    guest_env_add(items, &n, ENV_MAX, "PULSE_CLIENTCONFIG", getenv("PULSE_CLIENTCONFIG"));
  }
  if (wayland)
    guest_env_add(items, &n, ENV_MAX, "WAYLAND_DISPLAY", getenv("WAYLAND_DISPLAY"));
  if (vaapi) {
    guest_env_add(items, &n, ENV_MAX, "LIBVA_DRIVERS_PATH", getenv("LIBVA_DRIVERS_PATH"));
    guest_env_add(items, &n, ENV_MAX, "LIBVA_DRIVER_NAME", getenv("LIBVA_DRIVER_NAME"));
  }
  if (gpu) {
    guest_env_add(items, &n, ENV_MAX, "ELFONMAC_VULKAN_LIBRARY",
                  getenv("ELFONMAC_VULKAN_LIBRARY"));
    /* Explicit ICD choice (MoltenVK or KosmicKrisp manifests) reaches the
     * Vulkan shim inside the guest. */
    guest_env_add(items, &n, ENV_MAX, "VK_ICD_FILENAMES", getenv("VK_ICD_FILENAMES"));
    guest_env_add(items, &n, ENV_MAX, "VK_DRIVER_FILES", getenv("VK_DRIVER_FILES"));
    guest_env_add(items, &n, ENV_MAX, "SDL_VIDEO_FORCE_EGL", getenv("SDL_VIDEO_FORCE_EGL"));
    guest_env_add(items, &n, ENV_MAX, "SDL_VIDEO_DRIVER", getenv("SDL_VIDEO_DRIVER"));
    guest_env_add(items, &n, ENV_MAX, "SDL_VIDEODRIVER", getenv("SDL_VIDEODRIVER"));
  }
  const char **snap = eom_env_snapshot((const char *const *)items, n);
  for (int i = 0; i < n; i++)
    free(items[i]);
  *count = n;
  return snap;
}

/* Reentrada de exec num chroot: environ ja e o ambiente do convidado (o
 * adaptador de exec acrescentou so os controles EOM_* internos). Preserva o
 * que o proprio convidado definiu, sem reintroduzir variaveis do macOS. */
const char **eom_guest_env_reentry(int *count) {
  extern char **environ;
  const char *keep[4096];
  int n = 0;
  for (int i = 0; environ && environ[i] && n < 4095; i++) {
    const char *e = environ[i];
    if (!strncmp(e, "EOM_", 4) || !strncmp(e, "ELFONMAC_", 9) ||
        !strncmp(e, "DYLD_", 5))
      continue;
    keep[n++] = e;
  }
  const char **snap = eom_env_snapshot(keep, n);
  *count = n;
  return snap;
}

/* Select the environment for the next image and register the invocation. */
void eom_guest_env_build(int enable_x11, int enable_pulseaudio,
                         int enable_wayland, int enable_vaapi, int enable_gpu,
                         const char *invocation) {
  /* Relocations such as R_AARCH64_COPY for __environ need the guest
   * environment before the libc stub links the image. */
  {
    extern char **environ;
    extern void eom_libc_set_invocation(char *);
    if (g_chroot_dir && *g_chroot_dir) {
      /* Ambiente do Linux dentro do chroot: nada do macOS atravessa. Os
       * servicos encaminhados sobrevivem ao exec pelos marcadores EOM_*. */
      if (getenv("EOM_GUEST_ENV")) {
        g_guest_envp = eom_guest_env_reentry(&g_guest_envc);
      } else {
        g_guest_envp = eom_chroot_env_snapshot(
            &g_guest_envc, enable_x11 || getenv("EOM_X11"),
            enable_pulseaudio || getenv("EOM_PULSE_HOST_SOCKET"),
            enable_wayland || getenv("EOM_WAYLAND"),
            enable_vaapi || getenv("EOM_VAAPI"), enable_gpu || getenv("EOM_GL"),
            invocation);
        setenv("EOM_GUEST_ENV", "1", 1);
      }
    } else {
      int ne = 0;
      while (environ && environ[ne]) ne++;
      g_guest_envp = eom_env_snapshot((const char *const *)environ, ne);
      g_guest_envc = ne;
      /* TMPDIR do host aponta para fora da visao do convidado (chroot) ou para
       * um /tmp compartilhado; /tmp do convidado e sempre o diretorio gerado.
       * HOME em /Users/<user> vira /home/<user> dentro do chroot. */
      {
        const char *tmpdir = getenv("TMPDIR");
        const char *home = getenv("HOME");
        const char *x11 = NULL;
        if (getenv("EOM_X11")) {
          x11 = eom_x11_display();
          if (!x11 || !*x11)
            x11 = eom_x11_socket();
        }
        int fix_tmp = tmpdir && strcmp(tmpdir, "/tmp") != 0;
        int fix_home = 0;
        static char fixed_home[EOM_PATH_CAP];
        static char fixed_display[EOM_PATH_CAP];
        if (g_chroot_dir && g_chroot_dir[0] && home &&
            !strncmp(home, "/Users", 6) && (!home[6] || home[6] == '/')) {
          snprintf(fixed_home, sizeof(fixed_home), "HOME=/home%s", home + 6);
          fix_home = 1;
        }
        int fix_display = x11 && x11[0] &&
                          snprintf(fixed_display, sizeof(fixed_display), "DISPLAY=%s", x11) <
                              (int)sizeof(fixed_display);
        if (fix_tmp || fix_home || fix_display) {
          static const char fixed_tmp[] = "TMPDIR=/tmp";
          static const char *patched_env[4096];
          int np = 0;
          for (int i = 0; i < ne && np < 4095; i++) {
            if (fix_tmp && !strncmp(environ[i], "TMPDIR=", 7))
              patched_env[np++] = fixed_tmp;
            else if (fix_home && !strncmp(environ[i], "HOME=", 5))
              patched_env[np++] = fixed_home;
            else if (fix_display && !strncmp(environ[i], "DISPLAY=", 8))
              patched_env[np++] = fixed_display;
            else
              patched_env[np++] = environ[i];
          }
          patched_env[np] = NULL;
          g_guest_envp = eom_env_snapshot(patched_env, np);
          g_guest_envc = np;
        }
      }
    }
    eom_libc_set_invocation((char *)invocation);
  }

}
