#include "elfonmac.h"
#include "linuxfs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef EOM_ENABLE_HVF
#include "src/lib/engine/hvf/arm64/runtime.h"
#endif

static int takes_value(const char *a)
{
    return !strcmp(a, "--root") || !strcmp(a, "--chroot") ||
           !strcmp(a, "--bind") || !strcmp(a, "--net") ||
           !strcmp(a, "--tmp") || !strcmp(a, "--tmp_path") ||
           !strcmp(a, "--block") || !strcmp(a, "--chroot-hard");
}

#ifdef EOM_ENABLE_HVF
static int hvf_set_root(const char *path)
{
    char *real = realpath(path, NULL);
    if (!real) { perror(path); return -1; }
    if (setenv("EOM_HVF_ROOT", real, 1) < 0) { free(real); return -1; }
    free((void *)g_chroot_dir);
    g_chroot_dir = real;
    return 0;
}
#endif

int main(int argc, const char **argv)
{
    const char *eng = "native";
    const char **filt = calloc((size_t)argc + 1, sizeof(*filt));
    if (!filt) return 1;
    int n = 0, guest_start = -1;
    filt[n++] = argv[0];
    for (int i = 1; i < argc;) {
        const char *a = argv[i++];
        if (!strcmp(a, "--") || a[0] != '-') {
            guest_start = n;
            filt[n++] = a;
            if (!strcmp(a, "--")) guest_start++;
            while (i < argc) filt[n++] = argv[i++];
            break;
        }
        if (!strcmp(a, "--backend")) {
            if (i == argc) { fprintf(stderr, "missing --backend value\n"); free(filt); return 2; }
            eng = argv[i++];
            continue;
        }
        if (!strncmp(a, "--backend=", 10)) { eng = a + 10; continue; }
        filt[n++] = a;
        if (takes_value(a)) {
            if (i == argc) { fprintf(stderr, "missing value for %s\n", a); free(filt); return 2; }
            filt[n++] = argv[i++];
        }
    }
    if (guest_start >= 0)
        eom_title_reexec(filt[guest_start], argc, argv);
    if (!strcmp(eng, "native")) {
        int rc = eom_main(n, filt);
        free(filt);
        return rc;
    }
#ifdef EOM_ENABLE_HVF
    if (!strcmp(eng, "hvf")) {
        int end = guest_start < 0 ? n : guest_start;
        if (end > 1 && !strcmp(filt[end-1], "--")) end--;
        for (int i = 1; i < end; i++) {
            const char *a = filt[i], *root = NULL;
            if (!strcmp(a, "--root") || !strcmp(a, "--chroot")) root = filt[++i];
            else if (!strncmp(a, "--root=", 7)) root = a + 7;
            else if (!strncmp(a, "--chroot=", 9)) root = a + 9;
            else if (!strcmp(a, "--net")) {
                if (i + 1 >= end) { fprintf(stderr, "hvf: missing --net value\n"); free(filt); return 2; }
                if (lfs_net_config(filt[++i])) { free(filt); return 2; }
            }
            else if (!strncmp(a, "--net=", 6)) {
                if (lfs_net_config(a + 6)) { free(filt); return 2; }
            }
            else {
                fprintf(stderr, "hvf: unsupported loader option %s\n", a);
                free(filt); return 2;
            }
            if (root && hvf_set_root(root) < 0) { free(filt); return 1; }
        }
        if (!g_chroot_dir || !*g_chroot_dir) {
            const char *root = getenv("EOM_HVF_ROOT");
            if (root && *root && hvf_set_root(root) < 0) { free(filt); return 1; }
        }
        int rc = guest_start < 0 ? eom_hvf_run(0, NULL) :
                 (eom_set_process_title(n, filt, filt[guest_start]),
                  eom_hvf_run(n - guest_start, filt + guest_start));
        free(filt);
        return rc;
    }
#endif
    fprintf(stderr, "[-] unknown or unavailable backend: %s (use native or hvf)\n", eng);
    free(filt);
    return 2;
}
