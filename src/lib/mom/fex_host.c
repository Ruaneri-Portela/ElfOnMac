#include "mom/fex_host.h"

#include "i386_frameworks.h"
#include "mom/fd_table.h"
#include "mrc/log.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

/* Return convention for private host traps: non-negative success value or
 * -errno.  The shim wrapper stores it in its own errno and returns -1. */
static uint64_t host_result(int64_t value) {
    return (uint64_t)(uint32_t)(int32_t)value;
}

static uint64_t host_error(int error) {
    if (error <= 0) error = EIO;
    return (uint64_t)(uint32_t)(-(int32_t)error);
}

static void *guest_pointer(mom_process_t *process, uint64_t address,
                           size_t size, int write) {
    if (!address) return NULL;
    if (!mom_process_check_range(process, address, size, write)) return NULL;
    uint64_t host = mom_process_guest_to_host(process, address);
    if (host < address || host > UINT64_MAX - size) return NULL;
    return (void *)(uintptr_t)host;
}

static int guest_string(mom_process_t *process, uint64_t address, char *out,
                        size_t capacity) {
    if (!address || !capacity) return EFAULT;
    for (size_t i = 0; i < capacity; i++) {
        if (address > UINT64_MAX - i) return EFAULT;
        char *p = guest_pointer(process, address + i, 1, 0);
        if (!p) return EFAULT;
        out[i] = *p;
        if (!out[i]) return 0;
    }
    out[capacity - 1] = '\0';
    return ENAMETOOLONG;
}

static int get_fd(mom_personality_t *personality, uint64_t guest_fd) {
    int fd = mom_fd_table_get(mom_personality_fds(personality),
                              (int)guest_fd);
    return fd < 0 ? -EBADF : fd;
}

static int32_t do_gettimeofday(mom_process_t *process, uint64_t tv_addr,
                               uint64_t tz_addr) {
    struct timeval tv = {0, 0};
    if (gettimeofday(&tv, NULL) != 0) return -errno;
    if (tv_addr) {
        int32_t raw[2] = {(int32_t)tv.tv_sec, (int32_t)tv.tv_usec};
        void *p = guest_pointer(process, tv_addr, sizeof(raw), 1);
        if (!p) return -EFAULT;
        memcpy(p, raw, sizeof(raw));
    }
    if (tz_addr) {
        int32_t zone[2] = {0, 0};
        void *p = guest_pointer(process, tz_addr, sizeof(zone), 1);
        if (p) memcpy(p, zone, sizeof(zone));
    }
    return 0;
}

static int32_t do_open(mom_process_t *process, mom_personality_t *personality,
                       uint64_t path_addr, uint64_t flags, uint64_t mode) {
    char path[PATH_MAX];
    int error = guest_string(process, path_addr, path, sizeof(path));
    if (error) return -error;
    int host = open(path, (int)flags, (mode_t)mode);
    if (host < 0) return -errno;
    mom_fd_flags_t fd_flags = {
        .cloexec = ((int)flags & O_CLOEXEC) != 0,
        .nonblock = ((int)flags & O_NONBLOCK) != 0,
    };
    int guest = mom_fd_table_install(mom_personality_fds(personality), host,
                                     &fd_flags);
    if (guest < 0) {
        int saved = errno;
        close(host);
        return -saved;
    }
    return guest;
}

static int32_t do_read(mom_process_t *process, mom_personality_t *personality,
                       uint64_t guest_fd, uint64_t buffer_addr, uint64_t size) {
    int fd = get_fd(personality, guest_fd);
    if (fd < 0) return fd;
    if (size > INT_MAX) size = INT_MAX;
    void *buffer = guest_pointer(process, buffer_addr, (size_t)size, 1);
    if (size && !buffer) return -EFAULT;
    ssize_t got = read(fd, buffer, (size_t)size);
    return got < 0 ? -errno : (int32_t)got;
}

static int32_t do_write(mom_process_t *process, mom_personality_t *personality,
                        uint64_t guest_fd, uint64_t buffer_addr,
                        uint64_t size) {
    int fd = get_fd(personality, guest_fd);
    if (fd < 0) return fd;
    if (size > INT_MAX) size = INT_MAX;
    const void *buffer =
        guest_pointer(process, buffer_addr, (size_t)size, 0);
    if (size && !buffer) return -EFAULT;
    ssize_t wrote = write(fd, buffer, (size_t)size);
    return wrote < 0 ? -errno : (int32_t)wrote;
}

static int32_t do_close(mom_personality_t *personality, uint64_t guest_fd) {
    if (mom_fd_table_close(mom_personality_fds(personality), (int)guest_fd) < 0)
        return -errno;
    return 0;
}

static int32_t do_lseek(mom_personality_t *personality, uint64_t guest_fd,
                        uint64_t low, uint64_t high, uint64_t whence) {
    int fd = get_fd(personality, guest_fd);
    if (fd < 0) return fd;
    int64_t offset = (int64_t)(((uint64_t)(uint32_t)high << 32) |
                               (uint64_t)(uint32_t)low);
    off_t result = lseek(fd, (off_t)offset, (int)whence);
    if (result < 0) return -errno;
    return (int32_t)result;
}

static uint32_t read_u32(mom_process_t *process, uint64_t address, int *ok) {
    uint32_t value = 0;
    void *p = guest_pointer(process, address, sizeof(value), 0);
    if (!p) {
        *ok = 0;
        return 0;
    }
    memcpy(&value, p, sizeof(value));
    *ok = 1;
    return value;
}

static void write_u32(mom_process_t *process, uint64_t address, uint32_t value,
                      int *ok) {
    void *p = guest_pointer(process, address, sizeof(value), 1);
    if (!p) {
        if (ok) *ok = 0;
        return;
    }
    memcpy(p, &value, sizeof(value));
}

static int32_t write_guest_value(mom_process_t *process, uint64_t address,
                                 const void *value, size_t size,
                                 uint64_t *length_addr) {
    void *p = guest_pointer(process, address, size, 1);
    if (!p) return -EFAULT;
    memcpy(p, value, size);
    if (length_addr) {
        int ok = 1;
        write_u32(process, *length_addr, (uint32_t)size, &ok);
        if (!ok) return -EFAULT;
    }
    return 0;
}

int32_t mom_fex_host_sysctl(mom_process_t *process,
                            mom_personality_t *personality, uint64_t mib_addr,
                            uint64_t namelen, uint64_t old_addr,
                            uint64_t oldlen_addr, uint64_t new_addr,
                            uint64_t newlen) {
    (void)new_addr;
    (void)newlen;
    if (!mib_addr || namelen == 0 || namelen > CTL_MAXNAME || !oldlen_addr)
        return -EINVAL;
    int mib[CTL_MAXNAME];
    void *mib_guest = guest_pointer(process, mib_addr,
                                    (size_t)namelen * sizeof(int), 0);
    if (!mib_guest) return -EFAULT;
    memcpy(mib, mib_guest, (size_t)namelen * sizeof(int));
    int ok = 1;
    uint32_t capacity = read_u32(process, oldlen_addr, &ok);
    if (!ok) return -EFAULT;

    /* Synthetic CPU clock values used by tier0's CPU frequency probe. */
    if (namelen == 2 && mib[0] == CTL_HW && mib[1] == 15) {
        uint64_t frequency = UINT64_C(3000000000);
        if (old_addr) {
            if (capacity < sizeof(frequency)) return -ENOMEM;
            int32_t err = write_guest_value(process, old_addr, &frequency,
                                            sizeof(frequency), NULL);
            if (err) return err;
        }
        write_u32(process, oldlen_addr, (uint32_t)sizeof(frequency), &ok);
        return ok ? 0 : -EFAULT;
    }
    if (namelen == 2 && mib[0] == CTL_HW && mib[1] == HW_MACHINE) {
        const char machine[] = "i386";
        if (old_addr) {
            if (capacity < sizeof(machine)) return -ENOMEM;
            int32_t err = write_guest_value(process, old_addr, machine,
                                            sizeof(machine), NULL);
            if (err) return err;
        }
        write_u32(process, oldlen_addr, (uint32_t)sizeof(machine), &ok);
        return ok ? 0 : -EFAULT;
    }

    void *old_value = NULL;
    size_t old_length = capacity;
    if (old_addr) {
        if (capacity > 4 * 1024 * 1024) return -ENOMEM;
        old_value = malloc(capacity ? capacity : 1);
        if (!old_value) return -ENOMEM;
        if (!guest_pointer(process, old_addr, capacity, 1)) {
            free(old_value);
            return -EFAULT;
        }
    }
    int result = sysctl(mib, (u_int)namelen, old_value, &old_length, NULL, 0);
    int saved = errno;
    if (result != 0) {
        free(old_value);
        return -saved;
    }
    if (old_addr && old_length > capacity) {
        free(old_value);
        return -ENOMEM;
    }
    if (old_addr && old_length) {
        void *p = guest_pointer(process, old_addr, old_length, 1);
        if (!p) {
            free(old_value);
            return -EFAULT;
        }
        memcpy(p, old_value, old_length);
    }
    free(old_value);
    write_u32(process, oldlen_addr, (uint32_t)old_length, &ok);
    return ok ? 0 : -EFAULT;
}

int32_t mom_fex_host_sysctlbyname(mom_process_t *process, uint64_t name_addr,
                                  uint64_t old_addr, uint64_t oldlen_addr,
                                  uint64_t new_addr, uint64_t newlen) {
    (void)new_addr;
    (void)newlen;
    char name[256];
    if (!name_addr || !oldlen_addr) return -EINVAL;
    int error = guest_string(process, name_addr, name, sizeof(name));
    if (error) return -error;
    int ok = 1;
    uint32_t capacity = read_u32(process, oldlen_addr, &ok);
    if (!ok) return -EFAULT;

    if (!strcmp(name, "hw.cpufrequency") ||
        !strcmp(name, "hw.cpufrequency_max")) {
        uint64_t frequency = UINT64_C(3000000000);
        if (old_addr) {
            if (capacity < sizeof(frequency)) return -ENOMEM;
            int32_t err = write_guest_value(process, old_addr, &frequency,
                                            sizeof(frequency), NULL);
            if (err) return err;
        }
        write_u32(process, oldlen_addr, (uint32_t)sizeof(frequency), &ok);
        return ok ? 0 : -EFAULT;
    }
    if (!strcmp(name, "hw.cpufrequency_min")) {
        uint64_t frequency = UINT64_C(2400000000);
        if (old_addr) {
            if (capacity < sizeof(frequency)) return -ENOMEM;
            int32_t err = write_guest_value(process, old_addr, &frequency,
                                            sizeof(frequency), NULL);
            if (err) return err;
        }
        write_u32(process, oldlen_addr, (uint32_t)sizeof(frequency), &ok);
        return ok ? 0 : -EFAULT;
    }
    if (!strcmp(name, "hw.machine")) {
        const char machine[] = "i386";
        if (old_addr) {
            if (capacity < sizeof(machine)) return -ENOMEM;
            int32_t err = write_guest_value(process, old_addr, machine,
                                            sizeof(machine), NULL);
            if (err) return err;
        }
        write_u32(process, oldlen_addr, (uint32_t)sizeof(machine), &ok);
        return ok ? 0 : -EFAULT;
    }

    void *old_value = NULL;
    size_t old_length = capacity;
    if (old_addr) {
        if (capacity > 4 * 1024 * 1024) return -ENOMEM;
        old_value = malloc(capacity ? capacity : 1);
        if (!old_value) return -ENOMEM;
        if (!guest_pointer(process, old_addr, capacity, 1)) {
            free(old_value);
            return -EFAULT;
        }
    }
    int result = sysctlbyname(name, old_value, &old_length, NULL, 0);
    int saved = errno;
    if (result != 0) {
        free(old_value);
        return -saved;
    }
    if (old_addr && old_length > capacity) {
        free(old_value);
        return -ENOMEM;
    }
    if (old_addr && old_length) {
        void *p = guest_pointer(process, old_addr, old_length, 1);
        if (!p) {
            free(old_value);
            return -EFAULT;
        }
        memcpy(p, old_value, old_length);
    }
    free(old_value);
    write_u32(process, oldlen_addr, (uint32_t)old_length, &ok);
    return ok ? 0 : -EFAULT;
}

static int32_t do_getenv(mom_process_t *process, uint64_t name_addr,
                         uint64_t out_addr, uint64_t capacity) {
    char name[512];
    if (!name_addr || !out_addr || !capacity) return -EINVAL;
    int error = guest_string(process, name_addr, name, sizeof(name));
    if (error) return -error;
    const char *value = getenv(name);
    if (!value) return -1;
    size_t length = strlen(value) + 1;
    if (length > capacity) length = (size_t)capacity;
    void *out = guest_pointer(process, out_addr, length, 1);
    if (!out) return -EFAULT;
    memcpy(out, value, length);
    if (capacity) ((char *)out)[length - 1] = '\0';
    return (int32_t)length;
}

static int32_t do_setenv(mom_process_t *process, uint64_t name_addr,
                         uint64_t value_addr, uint64_t overwrite) {
    char name[512], value[4096];
    int error = guest_string(process, name_addr, name, sizeof(name));
    if (error) return -error;
    error = guest_string(process, value_addr, value, sizeof(value));
    if (error) return -error;
    if (setenv(name, value, (int)overwrite) != 0) return -errno;
    return 0;
}

static int32_t do_getcwd(mom_process_t *process, uint64_t buffer_addr,
                         uint64_t size) {
    if (!buffer_addr || !size) return -EINVAL;
    if (size > PATH_MAX) size = PATH_MAX;
    char path[PATH_MAX];
    if (!getcwd(path, sizeof(path))) return -errno;
    size_t length = strlen(path) + 1;
    if (length > size) return -ERANGE;
    void *out = guest_pointer(process, buffer_addr, length, 1);
    if (!out) return -EFAULT;
    memcpy(out, path, length);
    return (int32_t)length;
}

static int32_t do_path_op(mom_process_t *process, uint64_t path_addr,
                          uint64_t arg, int which) {
    char path[PATH_MAX];
    int error = guest_string(process, path_addr, path, sizeof(path));
    if (error) return -error;
    int result = -1;
    switch (which) {
    case MOM_FEX_HOST_CHDIR:
        result = chdir(path);
        break;
    case MOM_FEX_HOST_ACCESS:
        result = access(path, (int)arg);
        break;
    case MOM_FEX_HOST_MKDIR:
        result = mkdir(path, (mode_t)arg);
        break;
    case MOM_FEX_HOST_UNLINK:
        result = unlink(path);
        break;
    default:
        return -EINVAL;
    }
    return result == 0 ? 0 : -errno;
}

static void fill_stat64(void *guest_out, const struct stat *st) {
    /* Darwin i386 struct stat64 (64-bit inode variant). */
    memset(guest_out, 0, 108);
    uint8_t *p = guest_out;
    int32_t dev = (int32_t)st->st_dev;
    uint16_t mode = (uint16_t)st->st_mode;
    uint16_t nlink = (uint16_t)st->st_nlink;
    uint64_t ino = (uint64_t)st->st_ino;
    uint32_t uid = (uint32_t)st->st_uid;
    uint32_t gid = (uint32_t)st->st_gid;
    int32_t rdev = (int32_t)st->st_rdev;
    int32_t times[8] = {
        (int32_t)st->st_atimespec.tv_sec, (int32_t)st->st_atimespec.tv_nsec,
        (int32_t)st->st_mtimespec.tv_sec, (int32_t)st->st_mtimespec.tv_nsec,
        (int32_t)st->st_ctimespec.tv_sec, (int32_t)st->st_ctimespec.tv_nsec,
        (int32_t)st->st_birthtimespec.tv_sec,
        (int32_t)st->st_birthtimespec.tv_nsec,
    };
    int64_t size = (int64_t)st->st_size;
    int64_t blocks = (int64_t)st->st_blocks;
    int32_t blksize = (int32_t)st->st_blksize;
    uint32_t flags = (uint32_t)st->st_flags;
    uint32_t gen = (uint32_t)st->st_gen;
    memcpy(p + 0, &dev, 4);
    memcpy(p + 4, &mode, 2);
    memcpy(p + 6, &nlink, 2);
    memcpy(p + 8, &ino, 8);
    memcpy(p + 16, &uid, 4);
    memcpy(p + 20, &gid, 4);
    memcpy(p + 24, &rdev, 4);
    memcpy(p + 28, times, 32);
    memcpy(p + 60, &size, 8);
    memcpy(p + 68, &blocks, 8);
    memcpy(p + 76, &blksize, 4);
    memcpy(p + 80, &flags, 4);
    memcpy(p + 84, &gen, 4);
}

static int32_t do_stat(mom_process_t *process, uint64_t path_addr,
                       uint64_t out_addr) {
    char path[PATH_MAX];
    int error = guest_string(process, path_addr, path, sizeof(path));
    if (error) return -error;
    struct stat st;
    if (stat(path, &st) != 0) return -errno;
    void *out = guest_pointer(process, out_addr, 108, 1);
    if (!out) return -EFAULT;
    fill_stat64(out, &st);
    return 0;
}

static int32_t do_fstat(mom_process_t *process, mom_personality_t *personality,
                        uint64_t guest_fd, uint64_t out_addr) {
    int fd = get_fd(personality, guest_fd);
    if (fd < 0) return fd;
    struct stat st;
    if (fstat(fd, &st) != 0) return -errno;
    void *out = guest_pointer(process, out_addr, 108, 1);
    if (!out) return -EFAULT;
    fill_stat64(out, &st);
    return 0;
}

static int32_t do_fchmod(mom_personality_t *personality, uint64_t guest_fd,
                         uint64_t mode) {
    int fd = get_fd(personality, guest_fd);
    if (fd < 0) return fd;
    return fchmod(fd, (mode_t)mode) == 0 ? 0 : -errno;
}

static double read_double(const uint64_t args[8], size_t word) {
    uint64_t bits = (args[word] & UINT64_C(0xffffffff)) |
                    ((args[word + 1] & UINT64_C(0xffffffff)) << 32);
    double value = 0;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static uint64_t write_double_result(double value) {
    uint64_t bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

void mom_fex_host_service(mom_process_t *process,
                          mom_personality_t *personality, uint64_t operation,
                          const uint64_t args[8], int argc,
                          mom_fex_syscall_result_t *out) {
    (void)argc;
    int64_t value = -ENOSYS;
    switch (operation) {
    case MOM_FEX_HOST_GETTIMEOFDAY:
        value = do_gettimeofday(process, args[0], args[1]);
        break;
    case MOM_FEX_HOST_USLEEP:
        if (usleep((useconds_t)args[0]) != 0) value = -errno;
        else value = 0;
        break;
    case MOM_FEX_HOST_NANOSLEEP: {
        struct timespec ts;
        ts.tv_sec = (time_t)(int32_t)args[0];
        ts.tv_nsec = (long)(int32_t)args[1];
        if (nanosleep(&ts, NULL) != 0) value = -errno;
        else value = 0;
        break;
    }
    case MOM_FEX_HOST_OPEN:
        value = do_open(process, personality, args[0], args[1], args[2]);
        break;
    case MOM_FEX_HOST_CLOSE:
        value = do_close(personality, args[0]);
        break;
    case MOM_FEX_HOST_READ:
        value = do_read(process, personality, args[0], args[1], args[2]);
        break;
    case MOM_FEX_HOST_WRITE:
        value = do_write(process, personality, args[0], args[1], args[2]);
        break;
    case MOM_FEX_HOST_LSEEK:
        value = do_lseek(personality, args[0], args[1], args[2], args[3]);
        break;
    case MOM_FEX_HOST_GETENV:
        value = do_getenv(process, args[0], args[1], args[2]);
        break;
    case MOM_FEX_HOST_SETENV:
        value = do_setenv(process, args[0], args[1], args[2]);
        break;
    case MOM_FEX_HOST_GETCWD:
        value = do_getcwd(process, args[0], args[1]);
        break;
    case MOM_FEX_HOST_CHDIR:
    case MOM_FEX_HOST_ACCESS:
    case MOM_FEX_HOST_MKDIR:
    case MOM_FEX_HOST_UNLINK:
        value = do_path_op(process, args[0], args[1], (int)operation);
        break;
    case MOM_FEX_HOST_STAT:
        value = do_stat(process, args[0], args[1]);
        break;
    case MOM_FEX_HOST_FSTAT:
        value = do_fstat(process, personality, args[0], args[1]);
        break;
    case MOM_FEX_HOST_FCHMOD:
        value = do_fchmod(personality, args[0], args[1]);
        break;
    case MOM_FEX_HOST_SYSCTL:
        value = mom_fex_host_sysctl(process, personality, args[0], args[1],
                                    args[2], args[3], args[4], args[5]);
        break;
    case MOM_FEX_HOST_SYSCTLBYNAME:
        value = mom_fex_host_sysctlbyname(process, args[0], args[1], args[2],
                                          args[3], args[4]);
        break;
    case MOM_FEX_HOST_TIME: {
        time_t now = time(NULL);
        if (args[0]) {
            int32_t time32 = (int32_t)now;
            int err = write_guest_value(process, args[0], &time32,
                                        sizeof(time32), NULL);
            if (err) {
                value = err;
                break;
            }
        }
        value = (int32_t)now;
        break;
    }
    case MOM_FEX_HOST_GETPID:
        value = (int32_t)getpid();
        break;
    case MOM_FEX_HOST_LOG: {
        char message[4096];
        size_t length = args[1] ? (size_t)args[1] : 0;
        if (!length) {
            if (guest_string(process, args[0], message, sizeof(message)) != 0)
                strcpy(message, "<bad log string>");
            length = strlen(message);
        } else {
            if (length >= sizeof(message)) length = sizeof(message) - 1;
            void *p = guest_pointer(process, args[0], length, 0);
            if (!p) length = 0;
            else memcpy(message, p, length);
        }
        message[length] = '\0';
        fprintf(stderr, "[momfex][guest] %s\n", message);
        value = 0;
        break;
    }
    case MOM_FEX_HOST_FLOAT_OP: {
        /* args[0] selects the operation; double operands are supplied as
         * raw 64-bit halves in args[1..4] and the result is stored through
         * the guest pointer in args[5]. */
        double a = read_double(args, 1);
        double b = read_double(args, 3);
        double r = 0.0;
        switch (args[0]) {
        case 1: r = sin(a); break;
        case 2: r = cos(a); break;
        case 3: r = atan(a); break;
        case 4: r = atan2(a, b); break;
        case 5: r = pow(a, b); break;
        case 6: r = floor(a); break;
        case 7: r = ceil(a); break;
        case 8: r = sqrt(a); break;
        case 9: r = scalbn(a, (int)(int32_t)b); break;
        case 10: r = (double)(int64_t)a; break;
        case 11: r = fabs(a); break;
        case 12: r = log(a); break;
        case 13: r = exp(a); break;
        case 14: r = tan(a); break;
        case 15: r = fmod(a, b); break;
        default: r = 0.0; break;
        }
        uint64_t bits = write_double_result(r);
        value = write_guest_value(process, args[5], &bits, sizeof(bits),
                                  NULL);
        break;
    }
    default:
        if (operation >= MOM_I386_FRAMEWORK_FIRST_OP)
            value = mom_i386_framework_call(process, personality, operation, args);
        else
            MRC_LOGW("fexhost", "unknown host service %llu",
                      (unsigned long long)operation);
        break;
    }
    out->value = host_result(value);
    out->error = 0;
    out->is_mach = 1;
    out->exited = value == MOM_I386_THREADS_DONE;
    out->exit_code = 0;
}
