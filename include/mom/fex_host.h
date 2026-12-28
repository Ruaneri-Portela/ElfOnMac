#ifndef MOM_FEX_HOST_H
#define MOM_FEX_HOST_H

#include <stdint.h>

#include "mom/darwin.h"
#include "mom/fex_backend.h"
#include "mom/process.h"

/* Private host services used by the i386 runtime shim through the FEX
 * adapter. Kept separate from Darwin syscalls because these are libc-level
 * conveniences (environment strings, FILE handles, synthetic sysctls) that
 * have no direct syscall equivalent. */
enum {
    MOM_FEX_HOST_GETTIMEOFDAY = 1,
    MOM_FEX_HOST_USLEEP = 2,
    MOM_FEX_HOST_NANOSLEEP = 3,
    MOM_FEX_HOST_OPEN = 4,
    MOM_FEX_HOST_CLOSE = 5,
    MOM_FEX_HOST_READ = 6,
    MOM_FEX_HOST_WRITE = 7,
    MOM_FEX_HOST_LSEEK = 8,
    MOM_FEX_HOST_GETENV = 9,
    MOM_FEX_HOST_SETENV = 10,
    MOM_FEX_HOST_GETCWD = 11,
    MOM_FEX_HOST_CHDIR = 12,
    MOM_FEX_HOST_ACCESS = 13,
    MOM_FEX_HOST_MKDIR = 14,
    MOM_FEX_HOST_UNLINK = 15,
    MOM_FEX_HOST_STAT = 16,
    MOM_FEX_HOST_FSTAT = 17,
    MOM_FEX_HOST_FCHMOD = 18,
    MOM_FEX_HOST_SYSCTL = 19,
    MOM_FEX_HOST_SYSCTLBYNAME = 20,
    MOM_FEX_HOST_TIME = 21,
    MOM_FEX_HOST_GETPID = 22,
    MOM_FEX_HOST_LOG = 23,
    MOM_FEX_HOST_FLOAT_OP = 24,
};

void mom_fex_host_service(mom_process_t *process,
                          mom_personality_t *personality, uint64_t operation,
                          const uint64_t args[8], int argc,
                          mom_fex_syscall_result_t *out);

/* Shared sysctl helpers also used by the i386 libc bridge. Return 0 on
 * success or a negative errno. */
int32_t mom_fex_host_sysctl(mom_process_t *process,
                            mom_personality_t *personality, uint64_t mib_addr,
                            uint64_t namelen, uint64_t old_addr,
                            uint64_t oldlen_addr, uint64_t new_addr,
                            uint64_t newlen);
int32_t mom_fex_host_sysctlbyname(mom_process_t *process, uint64_t name_addr,
                                  uint64_t old_addr, uint64_t oldlen_addr,
                                  uint64_t new_addr, uint64_t newlen);

#endif
