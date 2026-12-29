#include "eom/elfonmac.h"
#include "eom/unicorn_guest.h"
#include "eom/linuxfs.h"
#include "eom/pointer_lock.h"
#include "eom/x18_abi.h"
#include "eom/core/loader/rosetta_route.h"
#include <CoreFoundation/CoreFoundation.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__arm64__) || defined(__aarch64__)
#include <errno.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <sys/wait.h>
#include <unistd.h>

/* Lives in libdyld but is only declared by the private <mach-o/dyld_priv.h>,
 * which the public SDK does not ship. */
extern uint32_t dyld_get_program_sdk_version(void);

/* Probe the sibling before replacing the process. Never rerun an ELF after
 * it has started: guest side effects may already have occurred. */
static int legacy_launcher(char path[PATH_MAX])
{
    char exe[PATH_MAX], real[PATH_MAX];
    uint32_t size = sizeof(exe);
    if (dyld_get_program_sdk_version() < 0x000d0000 ||
        _NSGetExecutablePath(exe, &size) || !realpath(exe, real))
        return 0;
    char *slash = strrchr(real, '/');
    if (!slash) return 0;
    *slash = '\0';
    if (snprintf(path, PATH_MAX, "%s/eom-legacy", real) >= PATH_MAX ||
        access(path, X_OK))
        return 0;
    pid_t pid = fork();
    if (pid < 0) return 0;
    if (pid == 0) {
        execl(path, path, "--eom-probe-legacy", (char *)NULL);
        _exit(127);
    }
    int status;
    pid_t waited;
    do { waited = waitpid(pid, &status, 0); }
    while (waited < 0 && errno == EINTR);
    return waited == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static const char *x18_request(const char *cli)
{
    const char *v;
    if (cli) return cli;
    if ((v = getenv("EOM_X18_MODE"))) return v;
    if ((v = getenv("EOM_X18_ABI")) && !strcmp(v, "1")) return "custom";
    if (getenv("EOM_X18_CUSTOM")) return "custom";
    if ((v = getenv("EOM_X18_REWRITE")) && !strcmp(v, "1")) return "rewrite";
    return "auto";
}
#endif

#ifdef EOM_ENABLE_HVF
#include "eom/engine/hvf/arm64/runtime.h"
#endif

/* Host syscall hooks run in fork() children. libobjc aborts a child that has
 * to run +initialize for a class that was being initialized by another thread
 * when fork() happened (performForkChildInitialize). The virtual filesystem
 * reaches Foundation/CF from such children (/sys, /proc), so initialize the
 * classes it uses now, while the process is still single-threaded: once a
 * class is initialized, fork children never take that path again. */
static void warm_fork_child_classes(void)
{
    int zero = 0;
    CFStringRef key = CFStringCreateWithCString(NULL, "key", kCFStringEncodingUTF8);
    CFNumberRef num = CFNumberCreate(NULL, kCFNumberIntType, &zero);
    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
        NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (key && num && dict)
        CFDictionarySetValue(dict, key, num);
    /* The immutable classes are the ones IOKit hands back to the VFS. */
    CFDictionaryRef frozen = dict ? CFDictionaryCreateCopy(NULL, dict) : NULL;
    if (frozen) {
        CFArrayRef arr = CFArrayCreate(NULL, (const void **)&frozen, 1,
                                      &kCFTypeArrayCallBacks);
        if (arr) {
            (void)CFArrayGetValueAtIndex(arr, 0);
            CFRelease(arr);
        }
    }
    CFDataRef data = CFDataCreate(NULL, (const UInt8 *)"x", 1);
    if (data)
        CFRelease(data);
    if (frozen)
        CFRelease(frozen);
    if (dict)
        CFRelease(dict);
    if (num)
        CFRelease(num);
    if (key)
        CFRelease(key);
    (void)CFBooleanGetValue(kCFBooleanTrue);
    /* The reported abort was +[NSNumber initialize] itself; message the class
     * so its +initialize is definitely done before any fork. */
    Class nsnumber = objc_getClass("NSNumber");
    if (nsnumber)
        ((id (*)(id, SEL))objc_msgSend)((id)nsnumber, sel_registerName("class"));
}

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
    const char *x18 = NULL;
    int no_rosetta = 0;
    int backend_explicit = 0;
#if defined(__arm64__) || defined(__aarch64__)
    if (argc == 2 && !strcmp(argv[1], "--eom-probe-legacy"))
        return dyld_get_program_sdk_version() < 0x000d0000 &&
               eom_x18_configure("legacy") == 0 ? 0 : 1;
#elif defined(__x86_64__)
    if (argc == 2 && !strcmp(argv[1], "--eom-probe-rosetta"))
        return 0;
#endif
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
            backend_explicit = 1;
            continue;
        }
        if (!strcmp(a, "--usb")) {
            if (setenv("EOM_USB_ENABLED", "1", 1) < 0) {
                perror("EOM_USB_ENABLED");
                free(filt);
                return 1;
            }
            continue;
        }
        if (!strcmp(a, "--no-rosetta")) {
            no_rosetta = 1;
            continue;
        }
        if (!strcmp(a, "--gamepad")) {
            if (setenv("EOM_USB_ENABLED", "1", 1) < 0 ||
                setenv("EOM_GAMEPAD_ENABLED", "1", 1) < 0) {
                perror("EOM_GAMEPAD_ENABLED");
                free(filt);
                return 1;
            }
            continue;
        }
        if (!strcmp(a, "--serial")) {
            if (setenv("EOM_SERIAL_ENABLED", "1", 1) < 0) {
                perror("EOM_SERIAL_ENABLED");
                free(filt);
                return 1;
            }
            continue;
        }
        if (!strncmp(a, "--backend=", 10)) {
            eng = a + 10;
            backend_explicit = 1;
            continue;
        }
        if (!strcmp(a, "--x18")) {
            if (i == argc) { fprintf(stderr, "missing --x18 value\n"); free(filt); return 2; }
            x18 = argv[i++];
            continue;
        }
        if (!strncmp(a, "--x18=", 6)) { x18 = a + 6; continue; }
        filt[n++] = a;
        if (takes_value(a)) {
            if (i == argc) { fprintf(stderr, "missing value for %s\n", a); free(filt); return 2; }
            filt[n++] = argv[i++];
        }
    }
    if (strcmp(eng, "native") && strcmp(eng, "fex") &&
        strcmp(eng, "rosetta") && strcmp(eng, "hvf") && strcmp(eng, "unicorn")) {
        fprintf(stderr, "[-] unknown backend: %s\n", eng);
        free(filt);
        return 2;
    }
    if (backend_explicit && !strcmp(eng, "rosetta") && no_rosetta) {
        fprintf(stderr, "[-] --backend=rosetta conflicts with --no-rosetta\n");
        free(filt);
        return 2;
    }
#if !defined(__arm64__) && !defined(__aarch64__)
    if (backend_explicit && !strcmp(eng, "fex")) {
        fprintf(stderr, "[-] backend 'fex' requires an Apple Silicon host\n");
        free(filt);
        return 2;
    }
#endif
    if (backend_explicit && strcmp(eng, "hvf")) {
        if (setenv("EOM_GUEST_ENGINE", eng, 1) != 0) {
            perror("EOM_GUEST_ENGINE");
            free(filt);
            return 1;
        }
    } else if (!backend_explicit) {
        unsetenv("EOM_GUEST_ENGINE");
    }
    eom_rosetta_route_configure(
        n, filt, no_rosetta,
        !strcmp(eng, "native") || !strcmp(eng, "rosetta"));
    const char *translated_root=NULL;
    int translated_options=1;
    int end=guest_start;
    if(end>1&&!strcmp(filt[end-1],"--"))end--;
    for(int i=1;i<end;i++){
        if((!strcmp(filt[i],"--root")||!strcmp(filt[i],"--chroot"))&&
           i+1<end&&!translated_root)translated_root=filt[++i];
        else translated_options=0;
    }
    if (!strcmp(eng, "unicorn") ||
        (!strcmp(eng, "fex") && guest_start >= 0 &&
         eom_emulated_guest_is_i386_root(filt[guest_start],translated_root))) {
        if (guest_start < 0 || !translated_options || x18) {
            fprintf(stderr, "eom: translated ELF path accepts --root DIR and guest arguments; other loader options are not implemented\n");
            free(filt); return 2;
        }
        int rc = eom_emulated_guest_run_root(n - guest_start, filt + guest_start,
                                        !strcmp(eng, "fex"),translated_root);
        free(filt); return rc;
    }
    warm_fork_child_classes();
    if (!strcmp(eng, "native") || !strcmp(eng, "fex") ||
        !strcmp(eng, "rosetta")) {
        /* Reexec for the process title before probing x18: the reexec replaces
         * the image, so probing first would run the probe twice per launch. */
        if (guest_start >= 0)
            eom_title_reexec(filt[guest_start], argc, argv);
#if defined(__arm64__) || defined(__aarch64__)
        const char *request = x18_request(x18);
        int rc = eom_x18_configure(request);
        if (!strcmp(request, "legacy") && rc != 0) {
            char sibling[PATH_MAX];
            if (legacy_launcher(sibling)) {
                execv(sibling, (char *const *)argv);
                if (getenv("ELFONMAC_VERBOSE")) perror(sibling);
            }
        }
        if (rc != 0) {
            fprintf(stderr, "[-] x18 strategy '%s' is unavailable or failed its startup probe\n", request);
            free(filt);
            return 2;
        }
        /* Preserve a forced CLI choice across guest execve. */
        if (x18 && setenv("EOM_X18_MODE", request, 1) != 0) {
            perror("EOM_X18_MODE");
            free(filt);
            return 1;
        }
#endif
        if (getenv("EOM_POINTER_LOCK"))
            eom_pointer_lock_start();
        int result = eom_main(n, filt);
        free(filt);
        return result;
    }
#ifdef EOM_ENABLE_HVF
    if (!strcmp(eng, "hvf")) {
        if (x18) { fprintf(stderr, "hvf: --x18 is a native backend option\n"); free(filt); return 2; }
        if (guest_start >= 0)
            eom_title_reexec(filt[guest_start], argc, argv);
        int end = guest_start < 0 ? n : guest_start;
        if (end > 1 && !strcmp(filt[end-1], "--")) end--;
        for (int i = 1; i < end; i++) {
            const char *a = filt[i], *root = NULL;
            if (!strcmp(a, "--root") || !strcmp(a, "--chroot")) root = filt[++i];
            else if (!strncmp(a, "--root=", 7)) root = a + 7;
            else if (!strncmp(a, "--chroot=", 9)) root = a + 9;
            else if (!strcmp(a, "--no-root")) g_guest_forward_user = 1;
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
    fprintf(stderr,
            "[-] unknown or unavailable backend: %s "
            "(use native, fex, unicorn, rosetta, or hvf)\n",
            eng);
    free(filt);
    return 2;
}
