#include "elfonmac.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef EOM_ENABLE_HVF
#include "src/lib/engine/hvf/arm64/runtime.h"
#endif

/* Opcoes do loader que consomem o argumento seguinte. */
static int takes_value(const char *a)
{
    return !strcmp(a, "--root") || !strcmp(a, "--chroot") ||
           !strcmp(a, "--bind") || !strcmp(a, "--net") ||
           !strcmp(a, "--tmp") || !strcmp(a, "--tmp_path") ||
           !strcmp(a, "--block");
}

static void hvf_set_root(const char *path)
{
    /* O HVF usa o mesmo VFS/common dispatcher do native: o root precisa
     * estar visivel tanto para o adaptador HVF quanto para g_chroot_dir. */
    char rp[1024];
    const char *real = realpath(path, rp) ? rp : path;
    setenv("EOM_HVF_ROOT", real, 1);
    free((void *)g_chroot_dir);
    g_chroot_dir = strdup(real);
}

int main(int argc, const char **argv)
{
    /* --backend native|hvf (ou --backend=...) em qualquer posicao entre as
     * opcoes do loader. --root e respeitado pelo HVF via EOM_HVF_ROOT. */
    const char *eng = NULL;
    const char *filt[256];
    int n = 0;
    for (int i = 1; i < argc && n < 255;) {
        const char *a = argv[i];
        if (!strcmp(a, "--") || a[0] != '-') { /* resto e do convidado */
            while (i < argc && n < 255) filt[n++] = argv[i++];
            break;
        }
        if (!strcmp(a, "--backend")) {
            if (i + 1 < argc) eng = argv[i + 1];
            i += 2;
            continue;
        }
        if (!strncmp(a, "--backend=", 10)) {
            eng = a + 10;
            i++;
            continue;
        }
        filt[n++] = a;
        i++;
        if (takes_value(a) && i < argc) filt[n++] = argv[i++];
    }
    if (!eng || !strcmp(eng, "native")) {
        const char *nav[256];
        int k = 0;
        nav[k++] = argv[0];
        for (int i = 0; i < n; i++) nav[k++] = filt[i];
        return eom_main(k, nav);
    }
#ifdef EOM_ENABLE_HVF
    if (!strcmp(eng, "hvf")) {
        const char *hav[256];
        int k = 0;
        for (int i = 0; i < n && k < 255; i++) {
            const char *a = filt[i];
            if ((!strcmp(a, "--root") || !strcmp(a, "--chroot")) && i + 1 < n) {
                hvf_set_root(filt[++i]);
            } else if ((!strcmp(a, "--net") || !strcmp(a, "--block") ||
                        !strcmp(a, "--tmp") || !strcmp(a, "--tmp_path") ||
                        !strcmp(a, "--bind")) &&
                       i + 1 < n) {
                i++; /* o HVF experimental nao usa rede/blocos/tmp/binds */
            } else if (!strncmp(a, "--root=", 7)) {
                hvf_set_root(a + 7);
            } else if (!strncmp(a, "--chroot=", 9)) {
                hvf_set_root(a + 9);
            } else if (!strncmp(a, "--net=", 6) || !strncmp(a, "--block=", 8) ||
                       !strncmp(a, "--tmp=", 6) || !strncmp(a, "--bind=", 7)) {
                /* idem, formas inline */
            } else {
                hav[k++] = a;
            }
        }
        return eom_hvf_run(k, hav);
    }
#endif
    fprintf(stderr, "[-] unknown backend: %s (use native or hvf)\n", eng);
    return 2;
}
