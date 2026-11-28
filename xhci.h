#ifndef VELO_XHCI_H
#define VELO_XHCI_H

#include <velo/bootinfo.h>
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
} XHCI_MSC_INFO;

int xhci_init(const BootInfo *boot_info);
void xhci_poll(void);
int xhci_read_keyboard_report(uint8_t report[8]);
int xhci_read_mouse_report(uint8_t report[4]);

int xhci_msc_get_device_count(void);
const XHCI_MSC_INFO* xhci_msc_get_device_info(int index);
void* xhci_msc_get_device(int index);
int xhci_msc_read_sector(void *dev, uint32_t start_lba_low, uint32_t start_lba_high,
                         uint32_t sector_count, void *buf);
int xhci_msc_write_sector(void *dev, uint32_t start_lba_low, uint32_t start_lba_high,
                          uint32_t sector_count, const void *buf);

#endif
