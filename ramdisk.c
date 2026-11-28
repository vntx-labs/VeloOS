#include <stddef.h>
#include <stdint.h>
#include "ramdisk.h"

#ifndef NULL
#define NULL ((void*)0)
#endif

static uint8_t *g_ramdisk_addr = NULL;
static uint64_t g_ramdisk_size = 0;

void ramdisk_init(uint64_t addr, uint64_t size) {
    g_ramdisk_addr = (uint8_t *)(uintptr_t)addr;
    g_ramdisk_size = size;
}

int ramdisk_read_sector(void *dev, uint32_t start_lba_low, uint32_t start_lba_high, uint32_t sector_count, void *buf) {
    uint8_t *base = dev ? (uint8_t *)dev : g_ramdisk_addr;
    if (!base || !g_ramdisk_addr || base != g_ramdisk_addr || !buf || sector_count == 0) {
        return 0;
    }

    uint64_t lba = ((uint64_t)start_lba_high << 32) | (uint64_t)start_lba_low;
    if (lba > g_ramdisk_size / 512ULL) {
        return 0;
    }

    uint64_t offset = lba * 512ULL;
    uint64_t bytes = (uint64_t)sector_count * 512ULL;
    if (bytes > g_ramdisk_size - offset) {
        return 0;
    }

    __builtin_memcpy(buf, base + offset, bytes);
    return 1;
}

int ramdisk_write_sector(void *dev, uint32_t start_lba_low, uint32_t start_lba_high, uint32_t sector_count, void *buf) {
    uint8_t *base = dev ? (uint8_t *)dev : g_ramdisk_addr;
    if (!base || !g_ramdisk_addr || base != g_ramdisk_addr || !buf || sector_count == 0) {
        return 0;
    }

    uint64_t lba = ((uint64_t)start_lba_high << 32) | (uint64_t)start_lba_low;
    if (lba > g_ramdisk_size / 512ULL) {
        return 0;
    }

    uint64_t offset = lba * 512ULL;
    uint64_t bytes = (uint64_t)sector_count * 512ULL;
    if (bytes > g_ramdisk_size - offset) {
        return 0;
    }

    __builtin_memcpy(base + offset, buf, bytes);
    return 1;
}

void* ramdisk_get_device(void) {
    return (void *)g_ramdisk_addr;
}