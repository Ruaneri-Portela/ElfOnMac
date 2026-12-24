#ifndef EOM_APK_METADATA_H
#define EOM_APK_METADATA_H

#include <sys/stat.h>

int eom_apk_metadata_apply(const char *root, const char *path, struct stat *st);

#endif
