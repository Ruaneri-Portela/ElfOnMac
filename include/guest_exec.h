#ifndef EOM_GUEST_EXEC_H
#define EOM_GUEST_EXEC_H
#include <stddef.h>
#include <stdint.h>
#define EOM_EXEC_MAX_ARGS 4000
#define EOM_EXEC_MAX_ENV 4096
#define EOM_EXEC_DEPTH 4
#define EOM_EXEC_PATH 4096
typedef const char *(*eom_exec_mapper)(const char *,char *,size_t);
typedef struct {
  const char *target;
  const char *argv[EOM_EXEC_MAX_ARGS+1];
  size_t argc;
  char scripts[EOM_EXEC_DEPTH][256];
} eom_exec_plan;
int eom_exec_prepare(eom_exec_plan *,const char *,const char *const *,
                     uint16_t,eom_exec_mapper);
int eom_exec_env(const char *const *guest,const char *const *host,
                 char **out,size_t cap);
#endif
