#ifndef NVME_H
#define NVME_H

#include <stdint.h>

#ifndef UINT32
typedef uint8_t   UINT8;
typedef uint16_t  UINT16;
typedef uint32_t  UINT32;
typedef uint64_t  UINT64;
typedef int64_t   INT64;
typedef uint64_t  UINTN;
typedef void      VOID;
#endif

#define MAX_NVME_DEVICES 8

typedef struct {
    UINTN  bar0;
    UINT32 nsid;
    UINT64 sector_count;
    UINT32 sector_size;
    char   model[41];
    int    active;
    UINT8  pci_bus;
    UINT8  pci_dev;
    UINT8  pci_func;
} NVME_DEVICE_INFO;

int  init_nvme(void);
void nvme_shutdown_all(void);
int  nvme_get_device_count(void);
NVME_DEVICE_INFO* nvme_get_device_info(int index);
void* nvme_get_device(int index);

int nvme_read_sector(void *dev, UINT32 start_lba_low, UINT32 start_lba_high, UINT32 sector_count, void *buf);
int nvme_write_sector(void *dev, UINT32 start_lba_low, UINT32 start_lba_high, UINT32 sector_count, void *buf);

#endif