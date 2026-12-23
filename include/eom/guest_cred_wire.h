#ifndef EOM_GUEST_CRED_WIRE_H
#define EOM_GUEST_CRED_WIRE_H
#include "eom/guest_cred.h"
#define EOM_CRED_KEY "EOM_CRED_STATE"
#define EOM_CRED_WIRE_CAP (3+9*(7+EOM_GROUP_MAX)+1)
int eom_cred_encode(const eom_cred *c,char *out,size_t cap);
int eom_cred_decode(const char *wire,eom_cred *out);
#endif
