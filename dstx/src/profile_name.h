#ifndef DSTX_PROFILE_NAME_H
#define DSTX_PROFILE_NAME_H
#include <stdbool.h>
#include <string.h>

static inline bool dstx_profile_name_valid(const char *name) {
    if (!name || !*name || strchr(name, '/') || strchr(name, '\\') ||
        strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        return false;
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p)
        if (*p < 0x20 || *p == 0x7f) return false;
    return true;
}
#endif
