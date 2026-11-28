#ifndef VELO_EHCI_H
#define VELO_EHCI_H

#include <stdint.h>

typedef struct {
    int      active;
    uint8_t  pci_bus;
    uint8_t  pci_dev;
    uint8_t  pci_func;
    uint8_t  root_port;
    uint32_t sector_size;
    uint64_t sector_count;
    char     model[41];
} EHCI_MSC_INFO;

int  ehci_init(void);
void ehci_poll(void);
int  ehci_read_keyboard_report(uint8_t report[8]);
int  ehci_read_mouse_report(uint8_t report[4]);

int  ehci_msc_get_device_count(void);
const EHCI_MSC_INFO* ehci_msc_get_device_info(int index);
void* ehci_msc_get_device(int index);
int  ehci_msc_read_sector(void *dev, uint32_t start_lba_low, uint32_t start_lba_high,
                          uint32_t sector_count, void *buf);
int  ehci_msc_write_sector(void *dev, uint32_t start_lba_low, uint32_t start_lba_high,
                           uint32_t sector_count, const void *buf);

#endif