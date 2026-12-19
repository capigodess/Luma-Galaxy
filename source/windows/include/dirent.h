// POSIX directory iteration over the Win32 file APIs.
#pragma once

#include "win_port.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PortDir DIR;

// d_type values (the Win32 file attributes map to these in readdir).
#define DT_UNKNOWN 0
#define DT_DIR 4
#define DT_REG 8
#define DT_LNK 10

struct dirent {
    char d_name[260];  // UTF-8, as the rest of the port spells host paths
    unsigned char d_type;
};

DIR* opendir(const char* path);
struct dirent* readdir(DIR* dir);
int closedir(DIR* dir);

#ifdef __cplusplus
}
#endif
