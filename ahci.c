#include <stddef.h>
#include <stdint.h>
#include "ahci.h"
#include "nvme.h"
#include "xhci.h"
#include "ehci.h"
#include "pmm_vmm.h"

#ifndef NULL
#define NULL ((void*)0)
#endif

typedef volatile struct __attribute__((packed)) tagHBA_PORT {
    UINT32 clb;
    UINT32 clbu;
    UINT32 fb;
    UINT32 fbu;
    UINT32 is;
    UINT32 ie;
    UINT32 cmd;
    UINT32 rsv0;
    UINT32 tfd;
    UINT32 sig;
    UINT32 ssts;
    UINT32 sctl;
    UINT32 serr;
    UINT32 sact;
    UINT32 ci;
    UINT32 sntf;
    UINT32 fbs;
    UINT32 rsv1[11];
    UINT32 vendor[4];
} HBA_PORT;

typedef volatile struct __attribute__((packed)) tagHBA_MEM {
    UINT32 cap;
    UINT32 ghc;
    UINT32 is;
    UINT32 pi;
    UINT32 vs;
    UINT32 ccc_ctl;
    UINT32 ccc_ports;
    UINT32 em_loc;
    UINT32 em_ctl;
    UINT32 cap2;
    UINT32 bohc;
    UINT8  rsv[116];
    UINT8  vendor[96];
    HBA_PORT ports[32];
} HBA_MEM;

typedef struct __attribute__((packed)) tagHBA_CMD_HEADER {
    UINT8  cfl:5;
    UINT8  a:1;
    UINT8  w:1;
    UINT8  p:1;
    UINT8  r:1;
    UINT8  b:1;
    UINT8  c:1;
    UINT8  rsv0:1;
    UINT8  pmp:4;
    UINT16 prdtl;
    UINT32 prdbc;
    UINT32 ctba;
    UINT32 ctbau;
    UINT32 rsv1[4];
} HBA_CMD_HEADER;

typedef struct __attribute__((packed)) tagHBA_PRDT_ENTRY {
    UINT32 dba;
    UINT32 dbau;
    UINT32 rsv0;
    UINT32 dbc:22;
    UINT32 rsv1:9;
    UINT32 i:1;
} HBA_PRDT_ENTRY;

typedef struct __attribute__((packed, aligned(128))) tagHBA_CMD_TABLE {
    UINT8  cfis[64];
    UINT8  acmd[16];
    UINT8  rsv[48];
    HBA_PRDT_ENTRY prdt_entry[16];
} HBA_CMD_TABLE;

#define FIS_TYPE_REG_H2D         0x27
#define ATA_CMD_READ_DMA_EXT     0x25
#define ATA_CMD_WRITE_DMA_EXT    0x35
#define ATA_CMD_FLUSH_CACHE      0xE7
#define ATA_CMD_FLUSH_CACHE_EXT  0xEA
#define ATA_CMD_IDENTIFY         0xEC

#define SATA_SIG_ATA             0x00000101U
#define SATA_SIG_ATAPI           0xEB140101U
#define SATA_SIG_SEMB            0xC33C0101U
#define SATA_SIG_PM              0x96690101U

#define PORT_CMD_ST              (1U << 0)
#define PORT_CMD_SUD             (1U << 1)
#define PORT_CMD_POD             (1U << 2)
#define PORT_CMD_FRE             (1U << 4)
#define PORT_CMD_FR              (1U << 14)
#define PORT_CMD_CR              (1U << 15)
#define PORT_IS_TFES             (1U << 30)

#define AHCI_CMD_TIMEOUT_MS      5000U
#define AHCI_MAX_SECTORS         8192U

static HBA_CMD_HEADER g_cmd_lists[32][32] __attribute__((aligned(1024)));
static UINT8 g_fis_area[32][256] __attribute__((aligned(256)));
static HBA_CMD_TABLE g_cmd_tables[32][32] __attribute__((aligned(128)));
static UINT16 g_identify_buffer[32][256] __attribute__((aligned(512)));
static UINT8 g_ahci_bounce[4096] __attribute__((aligned(4096)));

static AHCI_PORT_INFO g_ports[MAX_AHCI_PORTS];
static int g_port_count = 0;
static void *g_primary_port = NULL;
static void *g_boot_port = NULL;

static inline void split_u64(UINT64 value, UINT32 *low, UINT32 *high) {
    *low = (UINT32)(value & 0xFFFFFFFFULL);
    *high = (UINT32)(value >> 32);
}

static inline void *unsign_ext_ptr(void *p) {
    uintptr_t v = (uintptr_t)p;
    if ((v & 0xFFFFFFFF80000000ULL) == 0xFFFFFFFF80000000ULL) {
        return (void *)(v & 0x00000000FFFFFFFFULL);
    }
    return p;
}

static inline void outl(unsigned short port, unsigned int val) {
    __asm__ volatile("outl %0, %1" : : "a"(val), "Nd"(port));
}

static inline void outb(unsigned short port, unsigned char val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline unsigned char inb(unsigned short port) {
    unsigned char ret;
    __asm__ volatile("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static inline unsigned int inl(unsigned short port) {
    unsigned int ret;
    __asm__ volatile("inl %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static void ahci_delay_1ms(void) {
    const UINT16 count = 1193;
    UINT8 g = inb(0x61);
    if (g == 0xFF) {
        for (volatile UINT32 i = 0; i < 200000; i++) __asm__ volatile("pause");
        return;
    }
    outb(0x61, (UINT8)((g & 0xFC) | 0x01));
    outb(0x43, 0xB0);
    outb(0x42, (UINT8)(count & 0xFF));
    outb(0x42, (UINT8)(count >> 8));
    UINT8 g2 = (UINT8)(inb(0x61) & 0xFE);
    outb(0x61, g2);
    outb(0x61, (UINT8)(g2 | 0x01));

    UINT32 guard = 0;
    while (!(inb(0x61) & 0x20)) {
        if (++guard > 5000000U) break;
        __asm__ volatile("pause");
    }
    outb(0x61, g);
}

static UINT32 pci_config_read(UINT8 bus, UINT8 slot, UINT8 func, UINT8 offset) {
    UINT32 address = (1U << 31) | ((UINT32)bus << 16) | ((UINT32)(slot & 0x1F) << 11) |
                     ((UINT32)(func & 0x07) << 8) | (UINT32)(offset & 0xFC);
    outl(0xCF8, address);
    return inl(0xCFC);
}

static void pci_config_write(UINT8 bus, UINT8 slot, UINT8 func, UINT8 offset, UINT32 val) {
    UINT32 address = (1U << 31) | ((UINT32)bus << 16) | ((UINT32)(slot & 0x1F) << 11) |
                     ((UINT32)(func & 0x07) << 8) | (UINT32)(offset & 0xFC);
    outl(0xCF8, address);
    outl(0xCFC, val);
}

/* AHCI Spec Section 10.1.2: Erst ST=0 & warten bis CR==0, DANN FRE=0 & warten bis FR==0 */
static void stop_cmd(HBA_PORT *port) {
    port->cmd &= ~PORT_CMD_ST;
    for (UINT32 ms = 0; ms < 500; ms++) {
        if (!(port->cmd & PORT_CMD_CR)) break;
        ahci_delay_1ms();
    }

    port->cmd &= ~PORT_CMD_FRE;
    for (UINT32 ms = 0; ms < 500; ms++) {
        if (!(port->cmd & PORT_CMD_FR)) break;
        ahci_delay_1ms();
    }
}

/* AHCI Spec Section 10.1.2: Warten bis CR==0, erst FRE=1, danach ST=1 */
static void start_cmd(HBA_PORT *port) {
    for (UINT32 ms = 0; ms < 500; ms++) {
        if (!(port->cmd & PORT_CMD_CR)) break;
        ahci_delay_1ms();
    }
    port->cmd |= PORT_CMD_FRE;
    (void)port->cmd;
    port->cmd |= PORT_CMD_ST;
}

static void init_port_memory(HBA_PORT *port, int mem_slot) {
    if (mem_slot < 0 || mem_slot >= 32) return;
    stop_cmd(port);

    UINT64 clb_addr = (UINT64)(UINTN)&g_cmd_lists[mem_slot][0];
    UINT64 fb_addr  = (UINT64)(UINTN)&g_fis_area[mem_slot][0];
    if ((clb_addr & 0x3FFULL) != 0 || (fb_addr & 0xFFULL) != 0) return;

    __builtin_memset(g_cmd_lists[mem_slot], 0, sizeof(g_cmd_lists[mem_slot]));
    __builtin_memset(g_fis_area[mem_slot], 0, sizeof(g_fis_area[mem_slot]));
    __builtin_memset(g_cmd_tables[mem_slot], 0, sizeof(g_cmd_tables[mem_slot]));

    UINT32 clb_low, clb_high;
    UINT32 fb_low, fb_high;
    split_u64(clb_addr, &clb_low, &clb_high);
    split_u64(fb_addr, &fb_low, &fb_high);

    port->clb = clb_low;
    port->clbu = clb_high;
    port->fb = fb_low;
    port->fbu = fb_high;

    for (int i = 0; i < 32; i++) {
        HBA_CMD_HEADER *header = &g_cmd_lists[mem_slot][i];
        UINT64 ctba_addr = (UINT64)(UINTN)&g_cmd_tables[mem_slot][i];
        if ((ctba_addr & 0x7FULL) != 0) return;
        UINT32 ctba_low, ctba_high;
        split_u64(ctba_addr, &ctba_low, &ctba_high);

        header->cfl = 5;
        header->w = 0;
        header->prdtl = 1;
        header->ctba = ctba_low;
        header->ctbau = ctba_high;
    }

    port->is = 0xFFFFFFFFU;
    port->serr = 0xFFFFFFFFU;
    start_cmd(port);
}

static int get_mem_slot_from_port(HBA_PORT *port) {
    for (int i = 0; i < 32; i++) {
        UINT32 clb_low, clb_high;
        split_u64((UINT64)(UINTN)&g_cmd_lists[i][0], &clb_low, &clb_high);
        if (port->clb == clb_low && port->clbu == clb_high) {
            return i;
        }
    }
    return -1;
}

static int find_cmd_slot(HBA_PORT *port) {
    UINT32 slots = port->sact | port->ci;
    for (int i = 0; i < 32; i++) {
        if (!(slots & (1U << i))) return i;
    }
    return -1;
}

typedef struct __attribute__((packed)) tagFIS_REG_H2D {
    UINT8  fis_type;
    UINT8  pmport:4;
    UINT8  rsv0:3;
    UINT8  c:1;
    UINT8  command;
    UINT8  featurel;
    UINT8  lba0;
    UINT8  lba1;
    UINT8  lba2;
    UINT8  device;
    UINT8  lba3;
    UINT8  lba4;
    UINT8  lba5;
    UINT8  featureh;
    UINT8  countl;
    UINT8  counth;
    UINT8  icc;
    UINT8  control;
    UINT8  rsv1[4];
} FIS_REG_H2D;

static int wait_port_idle(HBA_PORT *port) {
    for (UINT32 ms = 0; ms < 1000; ms++) {
        for (int spin = 0; spin < 500; spin++) {
            if ((port->tfd & 0x88U) == 0) return 1;
            __asm__ volatile("pause");
        }
        ahci_delay_1ms();
    }
    return 0;
}

static int wait_cmd_completion(HBA_PORT *port, UINT32 slot_mask) {
    for (UINT32 ms = 0; ms < AHCI_CMD_TIMEOUT_MS; ms++) {
        for (int spin = 0; spin < 5000; spin++) {
            if (port->is & PORT_IS_TFES) {
                port->ci &= ~slot_mask;
                return 0;
            }
            if (!(port->ci & slot_mask)) {
                __asm__ volatile("lfence" ::: "memory");
                if (port->tfd & 0x01U) return 0; /* ATA ERR */
                return 1;
            }
            __asm__ volatile("pause");
        }
        ahci_delay_1ms();
    }
    port->ci &= ~slot_mask;
    return 0;
}

static int sata_transfer_aligned(HBA_PORT *port,
                                 UINT32 start_lba_low,
                                 UINT32 start_lba_high,
                                 UINT32 sector_count,
                                 void *buf,
                                 int write) {
    if (!port || !buf || sector_count == 0 || sector_count > AHCI_MAX_SECTORS) {
        return 0;
    }
    if (((UINT64)(UINTN)buf & 1ULL) != 0) return 0; /* DBA muss 2-Byte aligned sein */

    int mem_slot = get_mem_slot_from_port(port);
    if (mem_slot < 0) return 0;
    if (!wait_port_idle(port)) return 0;

    int slot = find_cmd_slot(port);
    if (slot < 0) return 0;

    HBA_CMD_HEADER *cmd_header = &g_cmd_lists[mem_slot][slot];
    HBA_CMD_TABLE *cmd_table = &g_cmd_tables[mem_slot][slot];

    __builtin_memset(cmd_header, 0, sizeof(HBA_CMD_HEADER));
    __builtin_memset(cmd_table, 0, sizeof(HBA_CMD_TABLE));

    UINT32 ctba_low, ctba_high;
    split_u64((UINT64)(UINTN)cmd_table, &ctba_low, &ctba_high);

    cmd_header->cfl = 5;
    cmd_header->w = write ? 1 : 0;
    cmd_header->prdtl = 1;
    cmd_header->ctba = ctba_low;
    cmd_header->ctbau = ctba_high;

    UINT32 buf_low, buf_high;
    split_u64((UINT64)(UINTN)buf, &buf_low, &buf_high);

    /* DBC ist 0-basiert und muss ungerade sein (z.B. 511 für 512 Bytes, bis 4 MB pro PRDT) */
    cmd_table->prdt_entry[0].dba = buf_low;
    cmd_table->prdt_entry[0].dbau = buf_high;
    cmd_table->prdt_entry[0].dbc = (sector_count * 512U) - 1U;
    cmd_table->prdt_entry[0].i = 1;

    FIS_REG_H2D *fis = (FIS_REG_H2D *)(UINTN)&cmd_table->cfis[0];
    fis->fis_type = FIS_TYPE_REG_H2D;
    fis->c = 1;
    fis->command = write ? ATA_CMD_WRITE_DMA_EXT : ATA_CMD_READ_DMA_EXT;

    fis->lba0 = (UINT8)(start_lba_low & 0xFF);
    fis->lba1 = (UINT8)((start_lba_low >> 8) & 0xFF);
    fis->lba2 = (UINT8)((start_lba_low >> 16) & 0xFF);
    fis->device = 1 << 6;

    fis->lba3 = (UINT8)((start_lba_low >> 24) & 0xFF);
    fis->lba4 = (UINT8)(start_lba_high & 0xFF);
    fis->lba5 = (UINT8)((start_lba_high >> 8) & 0xFF);

    fis->countl = (UINT8)(sector_count & 0xFF);
    fis->counth = (UINT8)((sector_count >> 8) & 0xFF);

    port->is = 0xFFFFFFFFU;
    port->serr = 0xFFFFFFFFU;
    __asm__ volatile("sfence" ::: "memory");

    UINT32 slot_mask = 1U << slot;
    port->ci = slot_mask;

    return wait_cmd_completion(port, slot_mask);
}

static int sata_transfer(HBA_PORT *port,
                         UINT32 start_lba_low,
                         UINT32 start_lba_high,
                         UINT32 sector_count,
                         void *buf,
                         int write) {
    port = (HBA_PORT *)unsign_ext_ptr((void *)port);
    if (!port || !buf || sector_count == 0) return 0;

    if (((UINT64)(UINTN)buf & 1ULL) == 0 && sector_count <= AHCI_MAX_SECTORS) {
        return sata_transfer_aligned(port, start_lba_low, start_lba_high, sector_count, buf, write);
    }

    /* Fallback über 4-KiB-aligned Bounce-Buffer bei ungerader DBA oder > 4 MiB */
    UINT8 *p = (UINT8 *)buf;
    UINT64 lba = ((UINT64)start_lba_high << 32) | (UINT64)start_lba_low;
    while (sector_count > 0) {
        UINT32 chunk = (sector_count > 8U) ? 8U : sector_count;
        if (write) {
            __builtin_memcpy(g_ahci_bounce, p, chunk * 512U);
        }
        if (!sata_transfer_aligned(port, (UINT32)(lba & 0xFFFFFFFFULL), (UINT32)(lba >> 32),
                                   chunk, g_ahci_bounce, write)) {
            return 0;
        }
        if (!write) {
            __builtin_memcpy(p, g_ahci_bounce, chunk * 512U);
        }
        p += chunk * 512U;
        lba += chunk;
        sector_count -= chunk;
    }
    return 1;
}

static int ahci_flush_port(HBA_PORT *port) {
    port = (HBA_PORT *)unsign_ext_ptr((void *)port);
    if (!port) return 0;

    int mem_slot = get_mem_slot_from_port(port);
    if (mem_slot < 0) return 0;
    if (!wait_port_idle(port)) return 0;

    int slot = find_cmd_slot(port);
    if (slot < 0) return 0;

    HBA_CMD_HEADER *cmd_header = &g_cmd_lists[mem_slot][slot];
    HBA_CMD_TABLE *cmd_table = &g_cmd_tables[mem_slot][slot];

    __builtin_memset(cmd_header, 0, sizeof(HBA_CMD_HEADER));
    __builtin_memset(cmd_table, 0, sizeof(HBA_CMD_TABLE));

    UINT32 ctba_low, ctba_high;
    split_u64((UINT64)(UINTN)cmd_table, &ctba_low, &ctba_high);

    cmd_header->cfl = 5;
    cmd_header->w = 0;
    cmd_header->prdtl = 0;
    cmd_header->ctba = ctba_low;
    cmd_header->ctbau = ctba_high;

    FIS_REG_H2D *fis = (FIS_REG_H2D *)(UINTN)&cmd_table->cfis[0];
    fis->fis_type = FIS_TYPE_REG_H2D;
    fis->c = 1;
    fis->command = ATA_CMD_FLUSH_CACHE_EXT;
    fis->device = 1 << 6;

    port->is = 0xFFFFFFFFU;
    __asm__ volatile("sfence" ::: "memory");

    UINT32 slot_mask = 1U << slot;
    port->ci = slot_mask;
    return wait_cmd_completion(port, slot_mask);
}

void ahci_shutdown_all(void) {
    for (int i = 0; i < g_port_count; i++) {
        if (!g_ports[i].active || g_ports[i].is_nvme || g_ports[i].is_usb) continue;
        (void)ahci_flush_port((HBA_PORT *)g_ports[i].port_addr);
    }
}

static int is_ehci_usb_dev(void *port) {
    int cnt = ehci_msc_get_device_count();
    for (int i = 0; i < cnt; i++) {
        if (ehci_msc_get_device(i) == port) return 1;
    }
    return 0;
}

int read_sata_sector(void *port,
                     UINT32 start_lba_low,
                     UINT32 start_lba_high,
                     UINT32 sector_count,
                     void *buf) {
    port = unsign_ext_ptr(port);

    for (int i = 0; i < g_port_count; i++) {
        if (g_ports[i].port_addr == port) {
            if (g_ports[i].is_nvme) {
                return nvme_read_sector(g_ports[i].port_addr, start_lba_low, start_lba_high, sector_count, buf);
            } else if (g_ports[i].is_usb) {
                if (is_ehci_usb_dev(g_ports[i].port_addr)) {
                    return ehci_msc_read_sector(g_ports[i].port_addr, start_lba_low, start_lba_high, sector_count, buf);
                }
                return xhci_msc_read_sector(g_ports[i].port_addr, start_lba_low, start_lba_high, sector_count, buf);
            } else {
                return sata_transfer((HBA_PORT *)g_ports[i].port_addr, start_lba_low, start_lba_high, sector_count, buf, 0);
            }
        }
    }
    return sata_transfer((HBA_PORT *)port, start_lba_low, start_lba_high, sector_count, buf, 0);
}

int write_sata_sector(void *port,
                      UINT32 start_lba_low,
                      UINT32 start_lba_high,
                      UINT32 sector_count,
                      void *buf) {
    port = unsign_ext_ptr(port);

    for (int i = 0; i < g_port_count; i++) {
        if (g_ports[i].port_addr == port) {
            if (g_ports[i].is_nvme) {
                return nvme_write_sector(g_ports[i].port_addr, start_lba_low, start_lba_high, sector_count, buf);
            } else if (g_ports[i].is_usb) {
                if (is_ehci_usb_dev(g_ports[i].port_addr)) {
                    return ehci_msc_write_sector(g_ports[i].port_addr, start_lba_low, start_lba_high, sector_count, buf);
                }
                return xhci_msc_write_sector(g_ports[i].port_addr, start_lba_low, start_lba_high, sector_count, buf);
            } else {
                return sata_transfer((HBA_PORT *)g_ports[i].port_addr, start_lba_low, start_lba_high, sector_count, buf, 1);
            }
        }
    }
    return sata_transfer((HBA_PORT *)port, start_lba_low, start_lba_high, sector_count, buf, 1);
}

static int ahci_identify_device(HBA_PORT *port, int mem_slot) {
    if (!port || mem_slot < 0 || mem_slot >= 32) return 0;
    if (!wait_port_idle(port)) return 0;

    int slot = find_cmd_slot(port);
    if (slot < 0) return 0;

    __builtin_memset(g_identify_buffer[mem_slot], 0, 512);

    HBA_CMD_HEADER *cmd_header = &g_cmd_lists[mem_slot][slot];
    HBA_CMD_TABLE *cmd_table = &g_cmd_tables[mem_slot][slot];

    __builtin_memset(cmd_header, 0, sizeof(HBA_CMD_HEADER));
    __builtin_memset(cmd_table, 0, sizeof(HBA_CMD_TABLE));

    UINT32 ctba_low, ctba_high;
    split_u64((UINT64)(UINTN)cmd_table, &ctba_low, &ctba_high);

    cmd_header->cfl = 5;
    cmd_header->w = 0;
    cmd_header->prdtl = 1;
    cmd_header->ctba = ctba_low;
    cmd_header->ctbau = ctba_high;

    UINT64 buffer_addr = (UINT64)(UINTN)&g_identify_buffer[mem_slot][0];
    UINT32 buf_low, buf_high;
    split_u64(buffer_addr, &buf_low, &buf_high);

    cmd_table->prdt_entry[0].dba = buf_low;
    cmd_table->prdt_entry[0].dbau = buf_high;
    cmd_table->prdt_entry[0].dbc = 511U;

    FIS_REG_H2D *fis = (FIS_REG_H2D *)(UINTN)&cmd_table->cfis[0];
    fis->fis_type = FIS_TYPE_REG_H2D;
    fis->c = 1;
    fis->command = ATA_CMD_IDENTIFY;

    port->is = 0xFFFFFFFFU;
    port->serr = 0xFFFFFFFFU;
    __asm__ volatile("sfence" ::: "memory");

    UINT32 slot_mask = 1U << slot;
    port->ci = slot_mask;
    return wait_cmd_completion(port, slot_mask);
}

int ahci_identify_drive(void *port, int mem_slot, AHCI_PORT_INFO *info) {
    if (!port || !info) return 0;
    __builtin_memset(info, 0, sizeof(AHCI_PORT_INFO));

    if (!ahci_identify_device((HBA_PORT*)port, mem_slot)) {
        return 0;
    }

    UINT16 *data = g_identify_buffer[mem_slot];
    UINT32 lba28 = ((UINT32)data[60]) | ((UINT32)data[61] << 16);
    UINT32 lba48_low = ((UINT32)data[100]) | ((UINT32)data[101] << 16);
    UINT32 lba48_high = ((UINT32)data[102]) | ((UINT32)data[103] << 16);
    UINT64 lba48 = ((UINT64)lba48_high << 32) | (UINT64)lba48_low;

    if (lba48 > 0) {
        info->sector_count = lba48;
    } else if (lba28 > 0) {
        info->sector_count = (UINT64)lba28;
    } else {
        info->sector_count = 131072;
    }

    for (int i = 0; i < 20; i++) {
        UINT16 w = data[27 + i];
        info->model[i*2] = (w >> 8) & 0xFF;
        info->model[i*2 + 1] = w & 0xFF;
    }
    info->model[40] = '\0';
    return 1;
}

/* AHCI Spec Section 10.6.3: BIOS/OS Handoff (CAP2.BOH, BOHC.BOS/OOS/BB) */
static void ahci_bios_handoff(HBA_MEM *hba) {
    if (!(hba->cap2 & (1U << 0))) return;
    if (!(hba->bohc & (1U << 0))) return;

    hba->bohc |= (1U << 1);
    for (UINT32 ms = 0; ms < 25; ms++) {
        if (!(hba->bohc & (1U << 0))) break;
        ahci_delay_1ms();
    }

    if (hba->bohc & ((1U << 0) | (1U << 4))) {
        for (UINT32 ms = 0; ms < 2000; ms++) {
            if ((hba->bohc & ((1U << 0) | (1U << 4))) == 0) break;
            ahci_delay_1ms();
        }
    }
}

static void probe_hba(HBA_MEM *hba, UINT8 pci_bus, UINT8 pci_dev, UINT8 pci_func) {
    if (!hba) return;

    ahci_bios_handoff(hba);

    hba->ghc |= (1U << 31);
    (void)hba->ghc;
    for (UINT32 ms = 0; ms < 500; ms++) {
        if (hba->ghc & (1U << 31)) break;
        ahci_delay_1ms();
    }

    UINT32 ports_implemented = hba->pi;
    if (ports_implemented == 0 || ports_implemented == 0xFFFFFFFFU) {
        ports_implemented = 0x01;
    }

    for (int i = 0; i < 32 && g_port_count < MAX_AHCI_PORTS; i++) {
        if (!(ports_implemented & (1U << i))) continue;

        HBA_PORT *port = &hba->ports[i];

        UINT32 ssts = port->ssts;
        UINT8 det = (UINT8)(ssts & 0x0F);
        if (det == 0 && port->sig != SATA_SIG_ATA) {
            continue;
        }
        if (port->sig == SATA_SIG_ATAPI || port->sig == SATA_SIG_SEMB || port->sig == SATA_SIG_PM) {
            continue;
        }

        int mem_slot = g_port_count;
        init_port_memory(port, mem_slot);

        port->cmd |= (PORT_CMD_SUD | PORT_CMD_POD);
        port->cmd = (port->cmd & ~0xF0000000U) | 0x10000000U;

        int link_up = 0;
        for (UINT32 ms = 0; ms < 50; ms++) {
            ssts = port->ssts;
            det = (UINT8)(ssts & 0x0F);
            if (det == 3 || port->sig == SATA_SIG_ATA) {
                link_up = 1;
                break;
            }
            ahci_delay_1ms();
        }

        if (!link_up ||
            port->sig == SATA_SIG_ATAPI || port->sig == SATA_SIG_SEMB || port->sig == SATA_SIG_PM) {
            stop_cmd(port);
            continue;
        }

        port->serr = 0xFFFFFFFFU;
        port->is = 0xFFFFFFFFU;

        AHCI_PORT_INFO temp_info;
        __builtin_memset(&temp_info, 0, sizeof(AHCI_PORT_INFO));
        int identified = ahci_identify_drive((void*)(UINTN)port, mem_slot, &temp_info);

        if (identified) {
            g_ports[g_port_count].port_addr = (void*)(UINTN)port;
            g_ports[g_port_count].port_number = i;
            g_ports[g_port_count].active = 1;
            g_ports[g_port_count].is_nvme = 0;
            g_ports[g_port_count].is_usb = 0;
            g_ports[g_port_count].is_hidden = 0;
            g_ports[g_port_count].pci_bus = pci_bus;
            g_ports[g_port_count].pci_dev = pci_dev;
            g_ports[g_port_count].pci_func = pci_func;
            g_ports[g_port_count].nsid = 0;

            if (temp_info.sector_count > 0) {
                g_ports[g_port_count].sector_count = temp_info.sector_count;
                __builtin_memcpy(g_ports[g_port_count].model, temp_info.model, 41);
            } else {
                g_ports[g_port_count].sector_count = 131072;
                __builtin_memcpy(g_ports[g_port_count].model, "SATA Drive", 11);
            }
            g_port_count++;
        } else {
            stop_cmd(port);
        }
    }
}

void init_ahci(UINTN abar_address) {
    g_port_count = 0;
    g_primary_port = NULL;
    g_boot_port = NULL;
    __builtin_memset(g_ports, 0, sizeof(g_ports));

    if (abar_address != 0) {
        if (vmm_map_mmio_range((UINT64)abar_address, 0x2000)) {
            probe_hba((HBA_MEM *)(UINTN)abar_address, 0, 0xFF, 0xFF);
        }
    }

    for (UINT16 bus = 0; bus < 256; bus++) {
        for (UINT8 slot = 0; slot < 32; slot++) {
            for (UINT8 func = 0; func < 8; func++) {
                UINT32 vendor_device = pci_config_read((UINT8)bus, slot, func, 0x00);
                if ((vendor_device & 0xFFFFU) == 0xFFFFU) {
                    if (func == 0) break;
                    continue;
                }

                UINT32 class_code = pci_config_read((UINT8)bus, slot, func, 0x08);
                UINT8 base_class = (UINT8)((class_code >> 24) & 0xFF);
                UINT8 sub_class  = (UINT8)((class_code >> 16) & 0xFF);

                int is_match = (base_class == 0x01 && sub_class == 0x06) ||
                               (vendor_device == 0x29228086U) ||
                               ((vendor_device & 0xFFFFU) == 0x8086U && sub_class == 0x06);
                if (!is_match) continue;

                UINT32 bar5_low = pci_config_read((UINT8)bus, slot, func, 0x24);
                if (bar5_low & 1U) continue;
                UINT64 abar = (UINT64)(bar5_low & 0xFFFFFFF0U);
                if ((bar5_low & 0x6U) == 0x4U) {
                    UINT32 bar5_high = pci_config_read((UINT8)bus, slot, func, 0x28);
                    abar |= ((UINT64)bar5_high << 32);
                }

                if (abar != 0 && vmm_map_mmio_range(abar, 0x2000)) {
                    UINT32 cmd_sts = pci_config_read((UINT8)bus, slot, func, 0x04);
                    UINT32 pci_cmd = (cmd_sts & 0xFFFFU) | (1U << 1) | (1U << 2) | (1U << 10);
                    pci_config_write((UINT8)bus, slot, func, 0x04, pci_cmd);
                    probe_hba((HBA_MEM *)(UINTN)abar, (UINT8)bus, slot, func);
                }
            }
        }
    }

    int nvme_cnt = init_nvme();
    for (int n = 0; n < nvme_cnt && g_port_count < MAX_AHCI_PORTS; n++) {
        NVME_DEVICE_INFO *ndev = nvme_get_device_info(n);
        if (ndev && ndev->active) {
            g_ports[g_port_count].port_addr = nvme_get_device(n);
            g_ports[g_port_count].port_number = g_port_count;
            g_ports[g_port_count].active = 1;
            g_ports[g_port_count].sector_count = ndev->sector_count;
            g_ports[g_port_count].is_nvme = 1;
            g_ports[g_port_count].is_usb = 0;
            g_ports[g_port_count].is_hidden = 0;
            g_ports[g_port_count].pci_bus = ndev->pci_bus;
            g_ports[g_port_count].pci_dev = ndev->pci_dev;
            g_ports[g_port_count].pci_func = ndev->pci_func;
            g_ports[g_port_count].nsid = ndev->nsid;
            __builtin_memcpy(g_ports[g_port_count].model, ndev->model, 41);
            g_port_count++;
        }
    }

    if (g_port_count > 0) {
        g_boot_port = g_ports[0].port_addr;
        g_primary_port = g_ports[0].port_addr;
    }
}

void ahci_register_usb_drives(void) {
    int usb_cnt = xhci_msc_get_device_count();
    for (int u = 0; u < usb_cnt && g_port_count < MAX_AHCI_PORTS; u++) {
        const XHCI_MSC_INFO *uinfo = xhci_msc_get_device_info(u);
        void *udev = xhci_msc_get_device(u);
        if (!uinfo || !uinfo->active || !udev) continue;

        int exists = 0;
        for (int i = 0; i < g_port_count; i++) {
            if (g_ports[i].port_addr == udev) { exists = 1; break; }
        }
        if (exists) continue;

        g_ports[g_port_count].port_addr = udev;
        g_ports[g_port_count].port_number = uinfo->root_port;
        g_ports[g_port_count].active = 1;
        g_ports[g_port_count].sector_count = uinfo->sector_count;
        g_ports[g_port_count].is_nvme = 0;
        g_ports[g_port_count].is_usb = 1;
        g_ports[g_port_count].is_hidden = 0;
        g_ports[g_port_count].pci_bus = uinfo->pci_bus;
        g_ports[g_port_count].pci_dev = uinfo->pci_dev;
        g_ports[g_port_count].pci_func = uinfo->pci_func;
        g_ports[g_port_count].nsid = 0;
        __builtin_memcpy(g_ports[g_port_count].model, uinfo->model, 41);
        g_port_count++;
    }

    int ehci_cnt = ehci_msc_get_device_count();
    for (int u = 0; u < ehci_cnt && g_port_count < MAX_AHCI_PORTS; u++) {
        const EHCI_MSC_INFO *uinfo = ehci_msc_get_device_info(u);
        void *udev = ehci_msc_get_device(u);
        if (!uinfo || !uinfo->active || !udev) continue;

        int exists = 0;
        for (int i = 0; i < g_port_count; i++) {
            if (g_ports[i].port_addr == udev) { exists = 1; break; }
        }
        if (exists) continue;

        g_ports[g_port_count].port_addr = udev;
        g_ports[g_port_count].port_number = uinfo->root_port;
        g_ports[g_port_count].active = 1;
        g_ports[g_port_count].sector_count = uinfo->sector_count;
        g_ports[g_port_count].is_nvme = 0;
        g_ports[g_port_count].is_usb = 1;
        g_ports[g_port_count].is_hidden = 0;
        g_ports[g_port_count].pci_bus = uinfo->pci_bus;
        g_ports[g_port_count].pci_dev = uinfo->pci_dev;
        g_ports[g_port_count].pci_func = uinfo->pci_func;
        g_ports[g_port_count].nsid = 0;
        __builtin_memcpy(g_ports[g_port_count].model, uinfo->model, 41);
        g_port_count++;
    }

    if (!g_boot_port && g_port_count > 0) {
        g_boot_port = g_ports[0].port_addr;
        g_primary_port = g_ports[0].port_addr;
    }
}

void* ahci_get_primary_port(void) {
    if (g_primary_port) return unsign_ext_ptr(g_primary_port);
    for (int i = 0; i < g_port_count; i++) {
        if (g_ports[i].active && !g_ports[i].is_hidden) {
            return unsign_ext_ptr(g_ports[i].port_addr);
        }
    }
    return unsign_ext_ptr(g_boot_port);
}

void ahci_set_primary_port(void *port) {
    g_primary_port = port;
}

void* ahci_get_boot_port(void) {
    return g_boot_port;
}

void ahci_set_boot_port(void *port) {
    g_boot_port = port;
}

void ahci_set_port_hidden(void *port, int hidden) {
    for (int i = 0; i < g_port_count; i++) {
        if (g_ports[i].port_addr == port) {
            g_ports[i].is_hidden = hidden;
            break;
        }
    }
}

int ahci_get_port_count(void) {
    return g_port_count;
}

AHCI_PORT_INFO* ahci_get_port_info(int index) {
    if (index < 0 || index >= g_port_count) return NULL;
    return &g_ports[index];
}

void* ahci_get_port(int index) {
    if (index < 0 || index >= g_port_count) return NULL;
    return g_ports[index].port_addr;
}