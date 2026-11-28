#ifndef RAMDISK_H
#define RAMDISK_H

#include <stdint.h>

void  ramdisk_init(uint64_t addr, uint64_t size);
int   ramdisk_read_sector(void *dev, uint32_t start_lba_low, uint32_t start_lba_high, uint32_t sector_count, void *buf);
int   ramdisk_write_sector(void *dev, uint32_t start_lba_low, uint32_t start_lba_high, uint32_t sector_count, void *buf);
void* ramdisk_get_device(void);

#endif /* RAMDISK_H */