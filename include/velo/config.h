#ifndef VELO_CONFIG_H
#define VELO_CONFIG_H

#include <stdint.h>

typedef struct __attribute__((packed)) {
    char magic[8];
    char username[32];
    char password[32];
    char pcname[32];
    uint32_t timezone_idx;
    uint32_t dst_auto;
    uint32_t lang;
    uint32_t avatar;
    uint32_t setup_completed;
    char password_hash[96];
} SystemConfig;

#endif
