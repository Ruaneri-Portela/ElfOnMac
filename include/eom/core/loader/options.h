#ifndef EOM_LOADER_OPTIONS_H
#define EOM_LOADER_OPTIONS_H

/* Loader command-line parsing (everything before the guest binary), split
 * out of loader.c. */

typedef struct {
  int exec_mode;      /* internal execve reentry */
  int exec_argv0;     /* reentry carries the caller's argv[0] */
  int kill_mode;      /* --kill: handled by the caller after parsing */
  int enable_x11, x11_mode; /* 0 xquartz, 1 embedded, 2 auto */
  int enable_pulseaudio;
  int enable_wayland;
  int enable_gpu;
  int enable_vaapi;
  const char *tmp_dir;
} eom_loader_options;

/* Consumes loader options from *argc/*argv, leaving the guest command line.
 * Returns 0 to continue, 1 when the caller must exit successfully (help or
 * version was printed), -1 on error (a diagnostic was already printed). */
int eom_parse_loader_options(int *argc, const char ***argv,
                             eom_loader_options *opts, const char *prog);

#endif
