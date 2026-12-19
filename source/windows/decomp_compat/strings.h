// glibc's <strings.h> for the decompiled game sources on Windows: only the
// case-insensitive comparisons the game uses.  Deliberately standalone (it
// must not pull in win_port.h, which the decomp must not see).
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

int strcasecmp(const char* a, const char* b);
int strncasecmp(const char* a, const char* b, size_t n);

#ifdef __cplusplus
}
#endif
