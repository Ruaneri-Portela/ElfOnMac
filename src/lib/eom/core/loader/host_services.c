/* Host service bring-up (X11, audio, Wayland, GPU, VA-API), extracted
 * from loader.c. */
#include "eom/core/loader/host_services.h"

#include "eom/elfonmac.h"
#include "eom/guest_paths.h"
#include "eom/gpu_interop.h"
#include "eom/opengl.h"
#include "eom/x11_window.h"

#include <OpenGL/OpenGL.h>
#include <X11/Xlib.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <spawn.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

/* Coloca o processo no grupo de primeiro plano do terminal: com isso o
 * ash do convidado mantem job control e nao reimprime a linha digitada. */
void eom_setup_tty(void) {
  if (!isatty(0))
    return;
  pid_t fg = tcgetpgrp(0);
  if (fg > 0 && fg != getpgrp())
    setpgid(0, fg);
}

static int wait_graphics_probe(pid_t pid) {
  /* A stalled display or audio server must not hang guest startup. */
  const struct timespec pause = {0, 20 * 1000 * 1000};
  for (unsigned i = 0; i < 150; i++) {
    int status;
    pid_t result = waitpid(pid, &status, WNOHANG);
    if (result == pid) {
      if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
        return 0;
      errno = ECONNREFUSED;
      return -1;
    }
    if (result < 0 && errno != EINTR)
      return -1;
    nanosleep(&pause, NULL);
  }
  kill(pid, SIGKILL);
  while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
  errno = ETIMEDOUT;
  return -1;
}

/* Forward a host file into the guest under a fixed guest path. Binding to
 * the host path itself is not enough: /tmp and /Users are rewritten inside
 * the guest namespace, so the guest would look for the file elsewhere. */
static int forward_config_file(const char *name, const char *path, int rooted,
                               const char *guest_target) {
  if (!path || !*path)
    return 0;
  char resolved[EOM_PATH_CAP];
  if (!realpath(path, resolved) || access(resolved, R_OK))
    return -1;
  if (rooted) {
    struct stat st;
    if (stat(resolved, &st))
      return -1;
    if (!S_ISREG(st.st_mode) || !guest_target) {
      errno = EINVAL;
      return -1;
    }
    char spec[2 * EOM_PATH_CAP + 2];
    if (snprintf(spec, sizeof(spec), "%s:%s", resolved, guest_target) >=
        (int)sizeof(spec)) {
      errno = ENAMETOOLONG;
      return -1;
    }
    if (eom_bind_add(spec) != 0)
      return -1;
    return setenv(name, guest_target, 1);
  }
  return setenv(name, resolved, 1);
}

/* ---- Embedded X server (eomxserver) ---------------------------------
 * The MacXServer-derived eomxserver is started on demand and shared: the
 * first ElfOnMac binds /tmp/.X11-unix/XN, later runs connect to it, and the
 * server exits by itself once no client has been connected for a while
 * (--idle-exit, default 20s). The display number defaults to 9 so it never
 * fights XQuartz's :0; EOM_XSERVER_DISPLAY overrides it. */

static int sibling_shim_dir(char *out, size_t capacity, const char *name);

static int xserver_socket_ready(const char *path) {
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0)
    return 0;
  struct sockaddr_un addr;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  addr.sun_len = (unsigned char)sizeof(addr);
  int ready = 0;
  if (strlen(path) < sizeof(addr.sun_path)) {
    strlcpy(addr.sun_path, path, sizeof(addr.sun_path));
    ready = connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0;
  }
  close(fd);
  return ready;
}

int eom_find_eomxserver(char *out, size_t capacity) {
  const char *env = getenv("EOM_XSERVER");
  if (env && *env) {
    if (snprintf(out, capacity, "%s", env) < (int)capacity && access(out, X_OK) == 0)
      return 0;
  }
  static const char *const beside[] = {"eomxserver", "modules/eomxserver"};
  for (size_t i = 0; i < sizeof(beside) / sizeof(beside[0]); i++) {
    if (!sibling_shim_dir(out, capacity, beside[i]) && access(out, X_OK) == 0)
      return 0;
  }
  /* App bundle: Contents/MacOS/ElfOnMac -> Contents/Resources/eomxserver. */
  const char *exe = g_loader_abs;
  const char *slash = exe ? strrchr(exe, '/') : NULL;
  if (slash &&
      snprintf(out, capacity, "%.*s/../Resources/eomxserver", (int)(slash - exe), exe) <
          (int)capacity &&
      access(out, X_OK) == 0)
    return 0;
  const char *path = getenv("PATH");
  while (path && *path) {
    const char *end = strchr(path, ':');
    size_t len = end ? (size_t)(end - path) : strlen(path);
    if (len && snprintf(out, capacity, "%.*s/eomxserver", (int)len, path) < (int)capacity &&
        access(out, X_OK) == 0)
      return 0;
    if (!end)
      break;
    path = end + 1;
  }
  errno = ENOENT;
  return -1;
}

static int start_eomxserver(const char *exe, int display, const char *socket_path) {
  if (mkdir("/tmp/.X11-unix", 0777) && errno != EEXIST)
    return -1;
  const char *tmp = eom_tmp_root();
  char log_path[EOM_PATH_CAP];
  if (tmp && *tmp) {
    if (snprintf(log_path, sizeof(log_path), "%s/eomxserver.log", tmp) >=
        (int)sizeof(log_path)) {
      errno = ENAMETOOLONG;
      return -1;
    }
  } else if (snprintf(log_path, sizeof(log_path), "/tmp/eomxserver.log") >=
             (int)sizeof(log_path)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  char display_string[16], idle_string[16];
  const char *idle = getenv("EOM_XSERVER_IDLE_EXIT");
  snprintf(display_string, sizeof(display_string), "%d", display);
  snprintf(idle_string, sizeof(idle_string), "%s", idle && *idle ? idle : "20");

  pid_t pid = fork();
  if (pid < 0)
    return -1;
  if (pid == 0) {
    setsid();
    /* Double fork: the server is reparented to launchd, so it outlives this
     * ElfOnMac process and never becomes a zombie in our process table. */
    pid_t grandchild = fork();
    if (grandchild < 0)
      _exit(127);
    if (grandchild > 0)
      _exit(0);
    int devnull = open("/dev/null", O_RDONLY);
    int log = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (devnull >= 0) {
      dup2(devnull, 0);
      if (devnull > 2)
        close(devnull);
    }
    if (log >= 0) {
      dup2(log, 1);
      dup2(log, 2);
      if (log > 2)
        close(log);
    }
    execl(exe, "eomxserver", "--unix", socket_path, "--display", display_string,
          "--idle-exit", idle_string, "--accessory", (char *)NULL);
    _exit(127);
  }
  int status;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
  const struct timespec pause = {0, 20 * 1000 * 1000};
  for (int i = 0; i < 250; i++) {
    if (xserver_socket_ready(socket_path))
      return 0;
    nanosleep(&pause, NULL);
  }
  errno = ETIMEDOUT;
  return -1;
}

static int ensure_eomxserver(void) {
  /* One per-user SysV shm namespace for X11: the guest creates segments here
   * and eomxserver (a separate process, possibly shared by several guests)
   * attaches them through MIT-SHM. Path depends only on uid, so every
   * session and the server agree on it. */
  char ipc_root[128];
  if (snprintf(ipc_root, sizeof(ipc_root), "/tmp/.eom-x11-ipc-%u",
               (unsigned)getuid()) >= (int)sizeof(ipc_root)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  if (mkdir(ipc_root, 0700) && errno != EEXIST)
    return -1;
  if (setenv("EOM_IPC_ROOT", ipc_root, 1))
    return -1;
  int display = 9;
  const char *env = getenv("EOM_XSERVER_DISPLAY");
  if (env && *env) {
    char *end = NULL;
    long value = strtol(env, &end, 10);
    if (end && end != env && !*end && value >= 0 && value < 1024)
      display = (int)value;
  }
  char socket_path[64];
  if (snprintf(socket_path, sizeof(socket_path), "/tmp/.X11-unix/X%d", display) >=
      (int)sizeof(socket_path)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  if (mkdir("/tmp/.X11-unix", 0777) && errno != EEXIST)
    return -1;
  /* Serialize launchers: the stale-socket probe/unlink/bind sequence in
   * eomxserver is not atomic between processes. One lock per display. */
  char lock_path[96];
  if (snprintf(lock_path, sizeof(lock_path), "/tmp/.X11-unix/.eom-xserver-%d.lock",
               display) >= (int)sizeof(lock_path)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  int lock_fd = open(lock_path, O_RDWR | O_CREAT, 0600);
  if (lock_fd < 0)
    return -1;
  while (flock(lock_fd, LOCK_EX) < 0) {
    if (errno != EINTR) {
      int saved = errno;
      close(lock_fd);
      errno = saved;
      return -1;
    }
  }
  int result = 0;
  if (!xserver_socket_ready(socket_path)) {
    char exe[EOM_PATH_CAP];
    if (eom_find_eomxserver(exe, sizeof(exe)) || start_eomxserver(exe, display, socket_path))
      result = -1;
  }
  char display_string[32];
  if (!result &&
      snprintf(display_string, sizeof(display_string), ":%d", display) >=
          (int)sizeof(display_string)) {
    errno = ENAMETOOLONG;
    result = -1;
  }
  if (!result && setenv("DISPLAY", display_string, 1))
    result = -1;
  int saved = errno;
  flock(lock_fd, LOCK_UN);
  close(lock_fd);
  errno = saved;
  return result;
}

int eom_enable_guest_x11(int rooted, int embedded) {
  if (embedded && ensure_eomxserver())
    return -1;
  const char *display = getenv("DISPLAY");
  if (!display || !*display) {
    errno = ENOENT;
    return -1;
  }
  char local[64];
  const char *number = NULL;
  if (display[0] == '/' || display[0] == ':' || !strncmp(display, "unix:", 5))
    number = strrchr(display, ':');
  if (number && number[1]) {
    int n = snprintf(local, sizeof(local), "unix/%s", number);
    if (n < 0 || (size_t)n >= sizeof(local)) {
      errno = EINVAL;
      return -1;
    }
    display = local;
  }
  pid_t probe = fork();
  if (probe < 0)
    return -1;
  if (probe == 0) {
    Display *connection = XOpenDisplay(display);
    _exit(connection ? 0 : 1);
  }
  if (wait_graphics_probe(probe))
    return -1;
  /* Open the host connection now: once the guest VFS is active its path
   * translation would hide /tmp/.X11-unix from host Xlib. */
  Display *host_display = NULL;
  if (rooted) {
    XInitThreads();
    host_display = XOpenDisplay(display);
  }
  /* The bind uses the original display socket path; the rewritten
   * unix/:N form is only for the host Xlib below. */
  if ((rooted && eom_x11_enable()) || setenv("DISPLAY", display, 1))
    return -1;
  if (!embedded) {
    const char *authority = getenv("XAUTHORITY");
    char default_authority[EOM_PATH_CAP];
    const char *home = getenv("HOME");
    if ((!authority || !*authority) && home) {
      int n = snprintf(default_authority, sizeof(default_authority), "%s/.Xauthority", home);
      if (n > 0 && (size_t)n < sizeof(default_authority) && !access(default_authority, R_OK))
        authority = default_authority;
    }
    if (rooted) {
      if (authority && *authority) {
        if (eom_x11_authority(authority) || setenv("XAUTHORITY", "/dev/x11/Xauthority", 1))
          return -1;
      }
    } else if (forward_config_file("XAUTHORITY", authority, 0, NULL)) {
      return -1;
    }
  }
  if (host_display)
    eom_gl_set_host_display(host_display);
  /* --x11 forwards X11: keep SDL from probing (and half-initializing)
   * Wayland first, which leaves some apps unable to create a window. */
  setenv("SDL_VIDEODRIVER", "x11", 0);
  setenv("SDL_VIDEO_DRIVER", "x11", 0);
  return setenv("EOM_X11", "1", 1);
}

int eom_enable_guest_pulseaudio(int rooted) {
  /* The native socket is exposed at /dev/pulseaudio in the guest VFS:
   * no network interface (not even loopback) has to be opened. */
  if (eom_pulseaudio_enable())
    return -1;
  const char *host_server = eom_pulseaudio_host_socket();
  char probe_server[EOM_PATH_CAP + 8];
  if (snprintf(probe_server, sizeof(probe_server), "unix:%s", host_server) >=
      (int)sizeof(probe_server)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  if (setenv("PULSE_SERVER", probe_server, 1))
    return -1;
  const char *cookie = getenv("PULSE_COOKIE");
  char default_cookie[EOM_PATH_CAP];
  if (!cookie || !*cookie) {
    const char *config = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    int n = config && *config
                ? snprintf(default_cookie, sizeof(default_cookie), "%s/pulse/cookie", config)
                : home ? snprintf(default_cookie, sizeof(default_cookie),
                                  "%s/.config/pulse/cookie", home) : -1;
    if (n > 0 && (size_t)n < sizeof(default_cookie) && !access(default_cookie, R_OK))
      cookie = default_cookie;
  }
  char *args[] = {"pactl", "get-default-sink", NULL};
  posix_spawn_file_actions_t actions;
  int err = posix_spawn_file_actions_init(&actions);
  if (err) {
    errno = err;
    return -1;
  }
  err = posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
  pid_t probe;
  extern char **environ;
  if (!err)
    err = posix_spawnp(&probe, args[0], &actions, NULL, args, environ);
  posix_spawn_file_actions_destroy(&actions);
  if (err) {
    errno = err;
    return -1;
  }
  if (wait_graphics_probe(probe))
    return -1;
  /* The probe uses the host paths; only now point the guest variables at
   * the masked copies under /dev/pulseaudio. Without --root the guest runs
   * in the host namespace and child execs do not carry --pulseaudio, so the
   * real host paths are used instead. */
  const char *clientconf = getenv("PULSE_CLIENTCONFIG");
  if (!rooted)
    return forward_config_file("PULSE_COOKIE", cookie, 0, NULL) ||
                   forward_config_file("PULSE_CLIENTCONFIG", clientconf, 0, NULL)
               ? -1
               : setenv("PULSE_SERVER", probe_server, 1);
  if (cookie && *cookie) {
    if (eom_pulseaudio_forward_file("cookie", cookie) ||
        setenv("PULSE_COOKIE", "/dev/pulseaudio/cookie", 1) ||
        setenv("EOM_PULSE_HOST_COOKIE", cookie, 1))
      return -1;
  }
  if (clientconf && *clientconf) {
    if (eom_pulseaudio_forward_file("client.conf", clientconf) ||
        setenv("PULSE_CLIENTCONFIG", "/dev/pulseaudio/client.conf", 1) ||
        setenv("EOM_PULSE_HOST_CLIENTCONF", clientconf, 1))
      return -1;
  }
  return setenv("PULSE_SERVER", eom_pulseaudio_socket(), 1);
}

int eom_enable_guest_wayland(void) {
  if (eom_wayland_enable())
    return -1;
  const char *guest = eom_wayland_socket();
  if (!guest || !*guest)
    return errno = ENOENT, -1;
  /* WAYLAND_DISPLAY is an absolute guest path, so libwayland connects
   * without touching XDG_RUNTIME_DIR. */
  if (setenv("WAYLAND_DISPLAY", guest, 1))
    return -1;
  /* SDL2 has a Wayland video driver; keep an explicit user choice. */
  setenv("SDL_VIDEODRIVER", "wayland", 0);
  setenv("SDL_VIDEO_DRIVER", "wayland", 0);
  return setenv("EOM_WAYLAND", "1", 1);
}

static int prepend_guest_shims(const char *path, const char *mount, int rooted) {
  const char *guest = path;
  if (rooted) {
    char spec[2 * EOM_PATH_CAP + 2];
    if (snprintf(spec, sizeof(spec), "%s:%s", path, mount) >= (int)sizeof(spec)) {
      errno = ENAMETOOLONG;
      return -1;
    }
    if (eom_bind_add(spec))
      return -1;
    guest = mount;
  }
  const char *old = getenv("LD_LIBRARY_PATH");
  char joined[2 * EOM_PATH_CAP];
  if (snprintf(joined, sizeof(joined), "%s%s%s", guest,
               old && *old ? ":" : "", old ? old : "") >= (int)sizeof(joined)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  return setenv("LD_LIBRARY_PATH", joined, 1);
}

static int shim_present(const char *directory, const char *name) {
  char file[EOM_PATH_CAP];
  struct stat st;
  if (snprintf(file, sizeof(file), "%s/%s", directory, name) >= (int)sizeof(file)) {
    errno = ENAMETOOLONG;
    return 0;
  }
  if (stat(file, &st))
    return 0;
  if (!S_ISREG(st.st_mode)) {
    errno = EINVAL;
    return 0;
  }
  return 1;
}

static int sibling_shim_dir(char *out, size_t capacity, const char *name) {
  const char *exe = g_loader_abs;
  const char *last_slash = exe ? strrchr(exe, '/') : NULL;
  if (!last_slash) {
    errno = ENOENT;
    return -1;
  }
  if (snprintf(out, capacity, "%.*s/%s", (int)(last_slash - exe), exe, name) >= (int)capacity) {
    errno = ENAMETOOLONG;
    return -1;
  }
  return 0;
}

/* Create CGL contexts lazily, after guest exec, because CGL is not fork-safe. */
/* Guest modules live beside the launcher. The universal app bundle keeps one
 * set per guest ISA (modules/<isa>/<kind>); single-architecture builds use the
 * flat CMake output (modules/<kind>). */
static const char *guest_isa_name(void) {
#if defined(__aarch64__) || defined(__arm64__)
  return "aarch64";
#else
  return "x86_64";
#endif
}

static int find_module_dir(char *out, size_t capacity, const char *kind, const char *file) {
  char name[64];
  if (snprintf(name, sizeof(name), "modules/%s/%s", guest_isa_name(), kind) <
          (int)sizeof(name) &&
      !sibling_shim_dir(out, capacity, name) && shim_present(out, file))
    return 0;
  if (snprintf(name, sizeof(name), "modules/%s", kind) < (int)sizeof(name) &&
      !sibling_shim_dir(out, capacity, name) && shim_present(out, file))
    return 0;
  /* App bundle: Contents/MacOS/ElfOnMac -> Contents/Resources/modules. */
  const char *exe = g_loader_abs;
  const char *slash = exe ? strrchr(exe, '/') : NULL;
  char candidate[EOM_PATH_CAP];
  if (slash &&
      snprintf(candidate, sizeof(candidate), "%.*s/../Resources/modules/%s/%s",
               (int)(slash - exe), exe, guest_isa_name(), kind) < (int)sizeof(candidate)) {
    char resolved[EOM_PATH_CAP];
    if (realpath(candidate, resolved) && shim_present(resolved, file) &&
        snprintf(out, capacity, "%s", resolved) < (int)capacity)
      return 0;
  }
  return -1;
}

int eom_enable_guest_gpu(int rooted) {
  char sibling[EOM_PATH_CAP];
  const char *shim = getenv("ELFONMAC_LIB_PATH");
  if (!shim || !*shim) {
    if (find_module_dir(sibling, sizeof(sibling), "gpu", "libGL.so.1"))
      return -1;
    shim = sibling;
  }
  if (!shim_present(shim, "libGL.so.1") || prepend_guest_shims(shim, "/run/eom/gl", rooted))
    return -1;
  const char *mvk = getenv("ELFONMAC_VULKAN_LIBRARY");
  const char *icd_choice = getenv("VK_ICD_FILENAMES");
  if (!icd_choice || !*icd_choice)
    icd_choice = getenv("VK_DRIVER_FILES");
  /* An explicit ICD manifest (MoltenVK or KosmicKrisp) wins over the
   * default MoltenVK library; the shim reads the same variables. */
  if ((!mvk || !*mvk) && (!icd_choice || !*icd_choice)) {
    char candidate[EOM_PATH_CAP];
    const char *found = NULL;
    /* The bundle's copy wins over whatever is installed on the host, so
     * the shipped MoltenVK is what actually runs. */
    if (!sibling_shim_dir(candidate, sizeof(candidate), "libMoltenVK.dylib") &&
        access(candidate, R_OK) == 0) {
      found = candidate;
    } else if (!sibling_shim_dir(candidate, sizeof(candidate), "lib/libMoltenVK.dylib") &&
               access(candidate, R_OK) == 0) {
      found = candidate;
    } else {
      /* App bundle: Contents/MacOS/ElfOnMac -> Contents/Frameworks. */
      const char *exe = g_loader_abs;
      const char *slash = exe ? strrchr(exe, '/') : NULL;
      if (slash &&
          snprintf(candidate, sizeof(candidate), "%.*s/../Frameworks/libMoltenVK.dylib",
                   (int)(slash - exe), exe) < (int)sizeof(candidate) &&
          access(candidate, R_OK) == 0)
        found = candidate;
    }
    if (!found) {
      static const char *const host_paths[] = {
          "/opt/homebrew/opt/molten-vk/lib/libMoltenVK.dylib",
          "/usr/local/opt/molten-vk/lib/libMoltenVK.dylib",
          "/opt/local/lib/libMoltenVK.dylib"};
      for (size_t i = 0; i < sizeof(host_paths) / sizeof(host_paths[0]); i++) {
        if (access(host_paths[i], R_OK) == 0) {
          found = host_paths[i];
          break;
        }
      }
    }
    if (found)
      setenv("ELFONMAC_VULKAN_LIBRARY", found, 1);
  }
  /* Force the host GPU path in the OpenGL module. Vulkan (MoltenVK) and
   * GLES shims in the same directory are exposed to the guest by the
   * LD_LIBRARY_PATH entry above. */
  if (setenv("EOM_GL_HARDWARE", "1", 1) || setenv("EOM_GL", "1", 1))
    return -1;
  /* SDL defaults to EGL; the shim provides GLX, so let SDL use it unless the
   * caller asked for EGL explicitly. */
  if (!getenv("SDL_VIDEO_FORCE_EGL"))
    setenv("SDL_VIDEO_FORCE_EGL", "0", 1);
  return 0;
}

int eom_enable_guest_vaapi(int rooted) {
  static const char mount[] = "/run/eom/vaapi";
  char sibling[EOM_PATH_CAP];
  const char *shim = getenv("ELFONMAC_VAAPI_LIB_PATH");
  if (!shim || !*shim) {
    if (find_module_dir(sibling, sizeof(sibling), "va", "elfonmac_drv_video.so"))
      return -1;
    shim = sibling;
  }
  char absolute[EOM_PATH_CAP];
  if (!realpath(shim, absolute) || !shim_present(absolute, "elfonmac_drv_video.so") ||
      !shim_present(absolute, "libva-drm.so.2") || prepend_guest_shims(absolute, mount, rooted))
    return -1;
  if (setenv("LIBVA_DRIVERS_PATH", rooted ? mount : absolute, 1) ||
      setenv("LIBVA_DRIVER_NAME", "elfonmac", 1) || setenv("EOM_VAAPI", "1", 1))
    return -1;
  return 0;
}

