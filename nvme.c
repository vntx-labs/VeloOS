#include <stddef.h>
#include <stdint.h>
#include "nvme.h"
#include "pmm_vmm.h"

#ifndef NULL
#define NULL ((void*)0)
#endif

void klog(const char *s);
void klog_hex(UINT64 val);
void klog_dec(UINT64 val);

#define NVME_REG_CAP     0x0000
#define NVME_REG_VS      0x0008
#define NVME_REG_INTMS   0x000C
#define NVME_REG_INTMC   0x0010
#define NVME_REG_CC      0x0014
#define NVME_REG_CSTS    0x001C
#define NVME_REG_AQA     0x0024
#define NVME_REG_ASQ     0x0028
#define NVME_REG_ACQ     0x0030

#define NVME_CC_EN             (1U << 0)
#define NVME_CC_CSS_NVM        (0U << 4)
#define NVME_CC_MPS_4K         (0U << 7)
#define NVME_CC_AMS_RR         (0U << 11)
#define NVME_CC_SHN_MASK       (3U << 14)
#define NVME_CC_SHN_NORMAL     (1U << 14)
#define NVME_CC_IOSQES_64      (6U << 16)
#define NVME_CC_IOCQES_16      (4U << 20)

#define NVME_CSTS_RDY          (1U << 0)
#define NVME_CSTS_CFS          (1U << 1)
#define NVME_CSTS_SHST_MASK    (3U << 2)
#define NVME_CSTS_SHST_DONE    (2U << 2)

#define NVME_MAX_QUEUE_ENTRIES 64

#define NVME_ADMIN_CMD_DELETE_IO_SQ 0x00
#define NVME_ADMIN_CMD_CREATE_IO_SQ 0x01
#define NVME_ADMIN_CMD_DELETE_IO_CQ 0x04
#define NVME_ADMIN_CMD_CREATE_IO_CQ 0x05
#define NVME_ADMIN_CMD_IDENTIFY     0x06

#define NVME_NVM_CMD_FLUSH          0x00
#define NVME_NVM_CMD_WRITE          0x01
#define NVME_NVM_CMD_READ           0x02

typedef struct __attribute__((packed)) {
    UINT8  opcode;
    UINT8  flags;
    UINT16 command_id;
    UINT32 nsid;
    UINT64 rsvd1;
    UINT64 mptr;
    UINT64 prp1;
    UINT64 prp2;
    UINT32 cdw10;
    UINT32 cdw11;
    UINT32 cdw12;
    UINT32 cdw13;
    UINT32 cdw14;
    UINT32 cdw15;
} NVME_COMMAND;

typedef struct __attribute__((packed)) {
    UINT32 dw0;
    UINT32 dw1;
    UINT16 sq_head;
    UINT16 sq_id;
    UINT16 command_id;
    UINT16 status;
} NVME_COMPLETION;

typedef struct {
    UINTN  bar0;
    UINT32 dstrd;
    UINT32 timeout_ms;
    UINT32 max_transfer_pages;
    UINT16 admin_q_size;
    UINT16 io_q_size;
    UINT32 nsid;
    UINT64 sector_count;
    UINT32 sector_size;
    char   model[41];
    int    active;

    NVME_COMMAND    *asq;
    NVME_COMPLETION *acq;
    UINT16 asq_tail;
    UINT16 acq_head;
    UINT8  acq_phase;
    UINT16 admin_cmd_id;

    NVME_COMMAND    *iosq;
    NVME_COMPLETION *iocq;
    UINT16 iosq_tail;
    UINT16 iocq_head;
    UINT8  iocq_phase;
    UINT16 io_cmd_id;
} NVME_CONTROLLER;

static NVME_CONTROLLER g_nvme_ctrls[MAX_NVME_DEVICES] = {0};
static NVME_DEVICE_INFO g_nvme_dev_infos[MAX_NVME_DEVICES] = {0};
static int g_nvme_count = 0;

static NVME_COMMAND    g_asq_buf[MAX_NVME_DEVICES][NVME_MAX_QUEUE_ENTRIES] __attribute__((aligned(4096)));
static NVME_COMPLETION g_acq_buf[MAX_NVME_DEVICES][NVME_MAX_QUEUE_ENTRIES] __attribute__((aligned(4096)));
static NVME_COMMAND    g_iosq_buf[MAX_NVME_DEVICES][NVME_MAX_QUEUE_ENTRIES] __attribute__((aligned(4096)));
static NVME_COMPLETION g_iocq_buf[MAX_NVME_DEVICES][NVME_MAX_QUEUE_ENTRIES] __attribute__((aligned(4096)));
static UINT8           g_identify_buf[4096]                                __attribute__((aligned(4096)));
static UINT64          g_nvme_prp_list[512]                                __attribute__((aligned(4096)));
static UINT8           g_nvme_io_dma[65536]                                __attribute__((aligned(4096)));

static inline void outl_pci(unsigned short port, unsigned int val) {
    __asm__ volatile("outl %0, %1" : : "a"(val), "Nd"(port));
}
static inline unsigned int inl_pci(unsigned short port) {
    unsigned int ret;
    __asm__ volatile("inl %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}
static inline void outb_io(unsigned short port, unsigned char val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}
static inline unsigned char inb_io(unsigned short port) {
    unsigned char ret;
    __asm__ volatile("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static void nvme_delay_1ms(void) {
    const UINT16 count = 1193;
    UINT8 g = inb_io(0x61);
    if (g == 0xFF) {
        for (volatile UINT32 i = 0; i < 200000; i++) __asm__ volatile("pause");
        return;
    }
    outb_io(0x61, (UINT8)((g & 0xFC) | 0x01));
    outb_io(0x43, 0xB0);
    outb_io(0x42, (UINT8)(count & 0xFF));
    outb_io(0x42, (UINT8)(count >> 8));
    UINT8 g2 = (UINT8)(inb_io(0x61) & 0xFE);
    outb_io(0x61, g2);
    outb_io(0x61, (UINT8)(g2 | 0x01));

    UINT32 guard = 0;
    while (!(inb_io(0x61) & 0x20)) {
        if (++guard > 5000000U) break;
        __asm__ volatile("pause");
    }
    outb_io(0x61, g);
}

static UINT32 pci_cfg_read32(UINT8 bus, UINT8 slot, UINT8 func, UINT8 offset) {
    UINT32 address = (1U << 31) | ((UINT32)bus << 16) | ((UINT32)(slot & 0x1F) << 11) |
                     ((UINT32)(func & 0x07) << 8) | (UINT32)(offset & 0xFC);
    outl_pci(0xCF8, address);
    return inl_pci(0xCFC);
}

static void pci_cfg_write32(UINT8 bus, UINT8 slot, UINT8 func, UINT8 offset, UINT32 val) {
    UINT32 address = (1U << 31) | ((UINT32)bus << 16) | ((UINT32)(slot & 0x1F) << 11) |
                     ((UINT32)(func & 0x07) << 8) | (UINT32)(offset & 0xFC);
    outl_pci(0xCF8, address);
    outl_pci(0xCFC, val);
}

static inline UINT32 nvme_read32(NVME_CONTROLLER *ctrl, UINT32 reg) {
    return *(volatile UINT32*)(ctrl->bar0 + reg);
}

static inline void nvme_write32(NVME_CONTROLLER *ctrl, UINT32 reg, UINT32 val) {
    *(volatile UINT32*)(ctrl->bar0 + reg) = val;
}

static inline void nvme_write64(NVME_CONTROLLER *ctrl, UINT32 reg, UINT64 val) {
    *(volatile UINT32*)(ctrl->bar0 + reg) = (UINT32)(val & 0xFFFFFFFFULL);
    *(volatile UINT32*)(ctrl->bar0 + reg + 4) = (UINT32)(val >> 32);
}

static inline void nvme_ring_doorbell(NVME_CONTROLLER *ctrl, int qid, int is_cq, UINT32 val) {
    UINT32 stride = 4U << ctrl->dstrd;
    UINT32 dbl_offset = 0x1000U + (UINT32)(2 * qid + (is_cq ? 1 : 0)) * stride;
    nvme_write32(ctrl, dbl_offset, val);
}

static int nvme_wait_ready(NVME_CONTROLLER *ctrl, int want_ready, UINT32 timeout_ms) {
    for (UINT32 elapsed = 0; elapsed <= timeout_ms; elapsed++) {
        UINT32 csts = nvme_read32(ctrl, NVME_REG_CSTS);
        if (csts & NVME_CSTS_CFS) {
            klog("[-] NVMe: Controller Fatal Status (CFS)!\n");
            return 0;
        }
        int rdy = (csts & NVME_CSTS_RDY) ? 1 : 0;
        if (rdy == want_ready) return 1;
        nvme_delay_1ms();
    }
    return 0;
}

static int nvme_poll_cq(NVME_CONTROLLER *ctrl, int qid, volatile NVME_COMPLETION *cq,
                        UINT16 q_size, UINT16 *cq_head, UINT8 *cq_phase,
                        UINT16 expected_cid, NVME_COMPLETION *cpl_out) {
    for (UINT32 ms = 0; ms < 5000; ms++) {
        for (UINT32 fast = 0; fast < 10000; fast++) {
            volatile NVME_COMPLETION *cpl = &cq[*cq_head];
            UINT8 phase = (UINT8)(cpl->status & 1U);
            if (phase == *cq_phase) {
                __asm__ volatile("lfence" ::: "memory");
                NVME_COMPLETION copy;
                __builtin_memcpy(&copy, (const void *)cpl, sizeof(NVME_COMPLETION));

                *cq_head = (UINT16)((*cq_head + 1U) % q_size);
                if (*cq_head == 0) *cq_phase ^= 1U;
                nvme_ring_doorbell(ctrl, qid, 1, *cq_head);

                if (cpl_out) *cpl_out = copy;
                if (copy.command_id != expected_cid) {
                    continue;
                }
                return (copy.status >> 1) == 0;
            }
            __asm__ volatile("pause");
        }
        nvme_delay_1ms();
    }
    return 0;
}

static int nvme_submit_admin_cmd(NVME_CONTROLLER *ctrl, NVME_COMMAND *cmd, NVME_COMPLETION *cpl_out) {
    cmd->command_id = ++ctrl->admin_cmd_id;
    __builtin_memcpy(&ctrl->asq[ctrl->asq_tail], cmd, sizeof(NVME_COMMAND));
    __asm__ volatile("sfence" ::: "memory");

    ctrl->asq_tail = (UINT16)((ctrl->asq_tail + 1U) % ctrl->admin_q_size);
    nvme_ring_doorbell(ctrl, 0, 0, ctrl->asq_tail);

    return nvme_poll_cq(ctrl, 0, ctrl->acq, ctrl->admin_q_size,
                        &ctrl->acq_head, &ctrl->acq_phase, cmd->command_id, cpl_out);
}

static int nvme_submit_io_cmd(NVME_CONTROLLER *ctrl, NVME_COMMAND *cmd, NVME_COMPLETION *cpl_out) {
    cmd->command_id = ++ctrl->io_cmd_id;
    __builtin_memcpy(&ctrl->iosq[ctrl->iosq_tail], cmd, sizeof(NVME_COMMAND));
    __asm__ volatile("sfence" ::: "memory");

    ctrl->iosq_tail = (UINT16)((ctrl->iosq_tail + 1U) % ctrl->io_q_size);
    nvme_ring_doorbell(ctrl, 1, 0, ctrl->iosq_tail);

    return nvme_poll_cq(ctrl, 1, ctrl->iocq, ctrl->io_q_size,
                        &ctrl->iocq_head, &ctrl->iocq_phase, cmd->command_id, cpl_out);
}

static int init_controller(NVME_CONTROLLER *ctrl, int slot_idx) {
    if (!ctrl || ctrl->bar0 == 0) return 0;

    UINT32 cap_low  = nvme_read32(ctrl, NVME_REG_CAP);
    UINT32 cap_high = nvme_read32(ctrl, NVME_REG_CAP + 4);

    ctrl->dstrd = cap_high & 0x0FU;
    UINT32 mpsmin = (cap_high >> 16) & 0x0FU;
    if (mpsmin > 0) {
        klog("[-] NVMe: Controller unterstuetzt keine 4 KiB Pages (MPSMIN>0).\n");
        return 0;
    }

    UINT32 cap_to = (cap_low >> 24) & 0xFFU;
    if (cap_to == 0) cap_to = 1;
    ctrl->timeout_ms = cap_to * 500U;
    ctrl->max_transfer_pages = 16U;

    UINT32 mqes_entries = (cap_low & 0xFFFFU) + 1U;
    UINT16 q_size = (mqes_entries < NVME_MAX_QUEUE_ENTRIES)
                    ? (UINT16)mqes_entries
                    : (UINT16)NVME_MAX_QUEUE_ENTRIES;
    if (q_size < 2) return 0;
    ctrl->admin_q_size = q_size;
    ctrl->io_q_size    = q_size;

    UINT32 cc = nvme_read32(ctrl, NVME_REG_CC);
    if (cc & NVME_CC_EN) {
        nvme_write32(ctrl, NVME_REG_CC, cc & ~NVME_CC_EN);
    }
    if (!nvme_wait_ready(ctrl, 0, ctrl->timeout_ms)) {
        klog("[-] NVMe: Timeout beim Deaktivieren (CSTS.RDY != 0).\n");
        return 0;
    }

    ctrl->asq = g_asq_buf[slot_idx];
    ctrl->acq = g_acq_buf[slot_idx];
    ctrl->iosq = g_iosq_buf[slot_idx];
    ctrl->iocq = g_iocq_buf[slot_idx];

    if ((((UINT64)(UINTN)ctrl->asq) & 0xFFFULL) != 0 ||
        (((UINT64)(UINTN)ctrl->acq) & 0xFFFULL) != 0 ||
        (((UINT64)(UINTN)ctrl->iosq) & 0xFFFULL) != 0 ||
        (((UINT64)(UINTN)ctrl->iocq) & 0xFFFULL) != 0 ||
        (((UINT64)(UINTN)g_identify_buf) & 0xFFFULL) != 0 ||
        (((UINT64)(UINTN)g_nvme_prp_list) & 0xFFFULL) != 0 ||
        (((UINT64)(UINTN)g_nvme_io_dma) & 0xFFFULL) != 0) {
        return 0;
    }

    ctrl->asq_tail = 0;
    ctrl->acq_head = 0;
    ctrl->acq_phase = 1;
    ctrl->admin_cmd_id = 0;
    __builtin_memset(ctrl->asq, 0, sizeof(g_asq_buf[slot_idx]));
    __builtin_memset(ctrl->acq, 0, sizeof(g_acq_buf[slot_idx]));

    ctrl->iosq_tail = 0;
    ctrl->iocq_head = 0;
    ctrl->iocq_phase = 1;
    ctrl->io_cmd_id = 0;
    __builtin_memset(ctrl->iosq, 0, sizeof(g_iosq_buf[slot_idx]));
    __builtin_memset(ctrl->iocq, 0, sizeof(g_iocq_buf[slot_idx]));

    UINT32 aqa = (((UINT32)ctrl->admin_q_size - 1U) << 16) |
                  ((UINT32)ctrl->admin_q_size - 1U);
    nvme_write32(ctrl, NVME_REG_AQA, aqa);
    nvme_write64(ctrl, NVME_REG_ASQ, (UINT64)(UINTN)ctrl->asq);
    nvme_write64(ctrl, NVME_REG_ACQ, (UINT64)(UINTN)ctrl->acq);

    nvme_write32(ctrl, NVME_REG_INTMS, 0xFFFFFFFFU);

    cc = NVME_CC_CSS_NVM | NVME_CC_MPS_4K | NVME_CC_AMS_RR |
         NVME_CC_IOSQES_64 | NVME_CC_IOCQES_16;
    nvme_write32(ctrl, NVME_REG_CC, cc);
    __asm__ volatile("sfence" ::: "memory");

    nvme_write32(ctrl, NVME_REG_CC, cc | NVME_CC_EN);
    if (!nvme_wait_ready(ctrl, 1, ctrl->timeout_ms)) {
        klog("[-] NVMe: Timeout beim Aktivieren (CSTS.RDY != 1).\n");
        return 0;
    }

    NVME_COMMAND cmd;
    __builtin_memset(&cmd, 0, sizeof(NVME_COMMAND));
    cmd.opcode = NVME_ADMIN_CMD_CREATE_IO_CQ;
    cmd.prp1 = (UINT64)(UINTN)ctrl->iocq;
    cmd.cdw10 = (((UINT32)ctrl->io_q_size - 1U) << 16) | 1U;
    cmd.cdw11 = 1U;
    if (!nvme_submit_admin_cmd(ctrl, &cmd, NULL)) return 0;

    __builtin_memset(&cmd, 0, sizeof(NVME_COMMAND));
    cmd.opcode = NVME_ADMIN_CMD_CREATE_IO_SQ;
    cmd.prp1 = (UINT64)(UINTN)ctrl->iosq;
    cmd.cdw10 = (((UINT32)ctrl->io_q_size - 1U) << 16) | 1U;
    cmd.cdw11 = (1U << 16) | 1U;
    if (!nvme_submit_admin_cmd(ctrl, &cmd, NULL)) return 0;

    __builtin_memset(g_identify_buf, 0, 4096);
    __builtin_memset(&cmd, 0, sizeof(NVME_COMMAND));
    cmd.opcode = NVME_ADMIN_CMD_IDENTIFY;
    cmd.prp1 = (UINT64)(UINTN)g_identify_buf;
    cmd.cdw10 = 1;
    if (nvme_submit_admin_cmd(ctrl, &cmd, NULL)) {
        for (int i = 0; i < 40; i++) {
            ctrl->model[i] = (char)g_identify_buf[24 + i];
        }
        ctrl->model[40] = '\0';

        /* MDTS (Byte 77): max Transfer = 2^MDTS * 4 KiB */
        UINT8 mdts = g_identify_buf[77];
        if (mdts == 0 || mdts >= 6) {
            ctrl->max_transfer_pages = 64U; /* 256 KB Burst */
        } else {
            ctrl->max_transfer_pages = 1U << mdts;
        }
        if (ctrl->max_transfer_pages > 512U) ctrl->max_transfer_pages = 512U;
    } else {
        __builtin_memcpy(ctrl->model, "NVMe PCIe SSD", 14);
        ctrl->max_transfer_pages = 16U;
    }

    UINT32 active_nsid = 1;
    __builtin_memset(g_identify_buf, 0, 4096);
    __builtin_memset(&cmd, 0, sizeof(NVME_COMMAND));
    cmd.opcode = NVME_ADMIN_CMD_IDENTIFY;
    cmd.prp1 = (UINT64)(UINTN)g_identify_buf;
    cmd.cdw10 = 2;
    if (nvme_submit_admin_cmd(ctrl, &cmd, NULL)) {
        UINT32 first_ns = *(UINT32 *)&g_identify_buf[0];
        if (first_ns != 0) active_nsid = first_ns;
    }

    __builtin_memset(g_identify_buf, 0, 4096);
    __builtin_memset(&cmd, 0, sizeof(NVME_COMMAND));
    cmd.opcode = NVME_ADMIN_CMD_IDENTIFY;
    cmd.nsid = active_nsid;
    cmd.prp1 = (UINT64)(UINTN)g_identify_buf;
    cmd.cdw10 = 0;
    if (nvme_submit_admin_cmd(ctrl, &cmd, NULL)) {
        ctrl->nsid = active_nsid;
        UINT64 nsze = *(UINT64*)&g_identify_buf[0];
        UINT8 flbas = g_identify_buf[26] & 0x0F;
        UINT8 lbads = g_identify_buf[128 + flbas * 4 + 2];
        ctrl->sector_size = (lbads > 0) ? (1U << lbads) : 512U;
        if (ctrl->sector_size == 4096) {
            ctrl->sector_count = nsze * 8ULL;
        } else {
            ctrl->sector_count = nsze;
        }
    } else {
        ctrl->nsid = active_nsid;
        ctrl->sector_count = 4194304ULL;
        ctrl->sector_size = 512U;
    }

    ctrl->active = 1;
    return 1;
}

void nvme_shutdown_all(void) {
    for (int i = 0; i < g_nvme_count; i++) {
        NVME_CONTROLLER *ctrl = &g_nvme_ctrls[i];
        if (!ctrl->active || !ctrl->bar0) continue;

        if (ctrl->nsid != 0) {
            NVME_COMMAND flush_cmd;
            __builtin_memset(&flush_cmd, 0, sizeof(flush_cmd));
            flush_cmd.opcode = NVME_NVM_CMD_FLUSH;
            flush_cmd.nsid = ctrl->nsid;
            (void)nvme_submit_io_cmd(ctrl, &flush_cmd, NULL);
        }

        UINT32 cc = nvme_read32(ctrl, NVME_REG_CC);
        cc = (cc & ~NVME_CC_SHN_MASK) | NVME_CC_SHN_NORMAL;
        nvme_write32(ctrl, NVME_REG_CC, cc);
        __asm__ volatile("sfence" ::: "memory");

        for (UINT32 ms = 0; ms < 10000; ms++) {
            UINT32 csts = nvme_read32(ctrl, NVME_REG_CSTS);
            if ((csts & NVME_CSTS_SHST_MASK) == NVME_CSTS_SHST_DONE) {
                break;
            }
            nvme_delay_1ms();
        }
        ctrl->active = 0;
    }
}

int init_nvme(void) {
    g_nvme_count = 0;
    __builtin_memset(g_nvme_ctrls, 0, sizeof(g_nvme_ctrls));
    __builtin_memset(g_nvme_dev_infos, 0, sizeof(g_nvme_dev_infos));

    for (UINT16 bus = 0; bus < 256; bus++) {
        for (UINT8 slot = 0; slot < 32; slot++) {
            for (UINT8 func = 0; func < 8; func++) {
                if (g_nvme_count >= MAX_NVME_DEVICES) return g_nvme_count;

                UINT32 ven_dev = pci_cfg_read32((UINT8)bus, slot, func, 0x00);
                if ((ven_dev & 0xFFFFU) == 0xFFFFU) {
                    if (func == 0) break;
                    continue;
                }

                UINT32 class_rev = pci_cfg_read32((UINT8)bus, slot, func, 0x08);
                UINT8 base_class = (UINT8)(class_rev >> 24);
                UINT8 sub_class  = (UINT8)(class_rev >> 16);
                UINT8 prog_if    = (UINT8)(class_rev >> 8);

                if (base_class == 0x01 && sub_class == 0x08 && prog_if == 0x02) {
                    UINT32 bar0_low = pci_cfg_read32((UINT8)bus, slot, func, 0x10);
                    if (bar0_low & 1U) continue;

                    UINT64 bar0 = (UINT64)(bar0_low & 0xFFFFFFF0U);
                    if ((bar0_low & 0x6U) == 0x4U) {
                        UINT32 bar0_high = pci_cfg_read32((UINT8)bus, slot, func, 0x14);
                        bar0 |= ((UINT64)bar0_high << 32);
                    }

                    if (bar0 == 0) continue;
                    if (!vmm_map_mmio_range(bar0, 0x10000)) continue;

                    UINT32 cmd_sts = pci_cfg_read32((UINT8)bus, slot, func, 0x04);
                    UINT32 pci_cmd = (cmd_sts & 0xFFFFU) | (1U << 1) | (1U << 2) | (1U << 10);
                    pci_cfg_write32((UINT8)bus, slot, func, 0x04, pci_cmd);

                    int idx = g_nvme_count;
                    g_nvme_ctrls[idx].bar0 = (UINTN)bar0;
                    if (init_controller(&g_nvme_ctrls[idx], idx)) {
                        g_nvme_dev_infos[idx].bar0 = g_nvme_ctrls[idx].bar0;
                        g_nvme_dev_infos[idx].nsid = g_nvme_ctrls[idx].nsid;
                        g_nvme_dev_infos[idx].sector_count = g_nvme_ctrls[idx].sector_count;
                        g_nvme_dev_infos[idx].sector_size = g_nvme_ctrls[idx].sector_size;
                        g_nvme_dev_infos[idx].pci_bus = (UINT8)bus;
                        g_nvme_dev_infos[idx].pci_dev = slot;
                        g_nvme_dev_infos[idx].pci_func = func;
                        __builtin_memcpy(g_nvme_dev_infos[idx].model, g_nvme_ctrls[idx].model, 41);
                        g_nvme_dev_infos[idx].active = 1;
                        g_nvme_count++;
                    }
                }
            }
        }
    }
    return g_nvme_count;
}

int nvme_get_device_count(void) { return g_nvme_count; }

NVME_DEVICE_INFO* nvme_get_device_info(int index) {
    if (index < 0 || index >= g_nvme_count) return NULL;
    return &g_nvme_dev_infos[index];
}

void* nvme_get_device(int index) {
    if (index < 0 || index >= g_nvme_count) return NULL;
    return (void*)&g_nvme_ctrls[index];
}

static void nvme_setup_prp(NVME_COMMAND *cmd, UINT64 phys_base, UINT32 total_bytes) {
    cmd->prp1 = phys_base;
    UINT32 offset = (UINT32)(phys_base & 0xFFFULL);
    UINT32 first_chunk = 4096U - offset;
    if (total_bytes <= first_chunk) {
        cmd->prp2 = 0;
        return;
    }

    UINT32 rem = total_bytes - first_chunk;
    UINT32 extra_pages = (rem + 4095U) / 4096U;
    UINT64 next_page = (phys_base & ~0xFFFULL) + 4096ULL;

    if (extra_pages == 1) {
        cmd->prp2 = next_page;
        return;
    }

    if (extra_pages > 512U) extra_pages = 512U;
    for (UINT32 i = 0; i < extra_pages; i++) {
        g_nvme_prp_list[i] = next_page + (UINT64)i * 4096ULL;
    }
    __asm__ volatile("sfence" ::: "memory");
    cmd->prp2 = (UINT64)(UINTN)g_nvme_prp_list;
}

int nvme_read_sector(void *dev, UINT32 start_lba_low, UINT32 start_lba_high, UINT32 sector_count, void *buf) {
    NVME_CONTROLLER *ctrl = (NVME_CONTROLLER*)dev;
    if (!ctrl || !ctrl->active || !buf || sector_count == 0) return 0;

    UINT8 *ptr = (UINT8*)buf;
    UINT64 cur_lba = ((UINT64)start_lba_high << 32) | (UINT64)start_lba_low;

    if (ctrl->sector_size == 4096) {
        UINT32 max_native = ctrl->max_transfer_pages;
        if (max_native > 16U) max_native = 16U;
        while (sector_count > 0) {
            UINT64 native_lba = cur_lba / 8ULL;
            UINT32 sub_idx = (UINT32)(cur_lba % 8ULL);
            UINT32 max_sub = max_native * 8U - sub_idx;
            UINT32 take = (sector_count < max_sub) ? sector_count : max_sub;
            UINT32 native_cnt = (sub_idx + take + 7U) / 8U;

            NVME_COMMAND cmd;
            __builtin_memset(&cmd, 0, sizeof(NVME_COMMAND));
            cmd.opcode = NVME_NVM_CMD_READ;
            cmd.nsid = ctrl->nsid;
            nvme_setup_prp(&cmd, (UINT64)(UINTN)g_nvme_io_dma, native_cnt * 4096U);
            cmd.cdw10 = (UINT32)(native_lba & 0xFFFFFFFFULL);
            cmd.cdw11 = (UINT32)(native_lba >> 32);
            cmd.cdw12 = (native_cnt - 1U) & 0xFFFFU;

            if (!nvme_submit_io_cmd(ctrl, &cmd, NULL)) return 0;

            __builtin_memcpy(ptr, g_nvme_io_dma + sub_idx * 512U, take * 512U);
            sector_count -= take;
            cur_lba += take;
            ptr += take * 512U;
        }
        return 1;
    }

    if (ctrl->sector_size != 512) return 0;

    /* Direkter Multi-Page DMA-Burst bis 256 KB, wenn 4K-aligned & < 4 GB */
    int direct_dma = ((((UINT64)(UINTN)ptr) & 0xFFFULL) == 0) &&
                     (((UINT64)(UINTN)ptr) < 0x100000000ULL);
    UINT32 max_sec = direct_dma ? (ctrl->max_transfer_pages * 8U)
                                : ((ctrl->max_transfer_pages >= 16U) ? 128U : (ctrl->max_transfer_pages * 8U));

    while (sector_count > 0) {
        UINT32 count = (sector_count > max_sec) ? max_sec : sector_count;
        UINT64 dma_addr = direct_dma ? (UINT64)(UINTN)ptr : (UINT64)(UINTN)g_nvme_io_dma;

        NVME_COMMAND cmd;
        __builtin_memset(&cmd, 0, sizeof(NVME_COMMAND));
        cmd.opcode = NVME_NVM_CMD_READ;
        cmd.nsid = ctrl->nsid;
        nvme_setup_prp(&cmd, dma_addr, count * 512U);
        cmd.cdw10 = (UINT32)(cur_lba & 0xFFFFFFFFULL);
        cmd.cdw11 = (UINT32)(cur_lba >> 32);
        cmd.cdw12 = (count - 1U) & 0xFFFFU;

        if (!nvme_submit_io_cmd(ctrl, &cmd, NULL)) return 0;
        if (!direct_dma) __builtin_memcpy(ptr, g_nvme_io_dma, count * 512U);

        sector_count -= count;
        cur_lba += count;
        ptr += count * 512U;
    }
    return 1;
}

int nvme_write_sector(void *dev, UINT32 start_lba_low, UINT32 start_lba_high, UINT32 sector_count, void *buf) {
    NVME_CONTROLLER *ctrl = (NVME_CONTROLLER*)dev;
    if (!ctrl || !ctrl->active || !buf || sector_count == 0) return 0;

    UINT8 *ptr = (UINT8*)buf;
    UINT64 cur_lba = ((UINT64)start_lba_high << 32) | (UINT64)start_lba_low;

    if (ctrl->sector_size == 4096) {
        UINT32 max_native = ctrl->max_transfer_pages;
        if (max_native > 16U) max_native = 16U;
        while (sector_count > 0) {
            UINT64 native_lba = cur_lba / 8ULL;
            UINT32 sub_idx = (UINT32)(cur_lba % 8ULL);
            UINT32 max_sub = max_native * 8U - sub_idx;
            UINT32 take = (sector_count < max_sub) ? sector_count : max_sub;
            UINT32 native_cnt = (sub_idx + take + 7U) / 8U;

            NVME_COMMAND cmd;
            if (sub_idx != 0 || ((sub_idx + take) % 8U) != 0) {
                __builtin_memset(&cmd, 0, sizeof(NVME_COMMAND));
                cmd.opcode = NVME_NVM_CMD_READ;
                cmd.nsid = ctrl->nsid;
                nvme_setup_prp(&cmd, (UINT64)(UINTN)g_nvme_io_dma, native_cnt * 4096U);
                cmd.cdw10 = (UINT32)(native_lba & 0xFFFFFFFFULL);
                cmd.cdw11 = (UINT32)(native_lba >> 32);
                cmd.cdw12 = (native_cnt - 1U) & 0xFFFFU;
                if (!nvme_submit_io_cmd(ctrl, &cmd, NULL)) return 0;
            }

            __builtin_memcpy(g_nvme_io_dma + sub_idx * 512U, ptr, take * 512U);

            __builtin_memset(&cmd, 0, sizeof(NVME_COMMAND));
            cmd.opcode = NVME_NVM_CMD_WRITE;
            cmd.nsid = ctrl->nsid;
            nvme_setup_prp(&cmd, (UINT64)(UINTN)g_nvme_io_dma, native_cnt * 4096U);
            cmd.cdw10 = (UINT32)(native_lba & 0xFFFFFFFFULL);
            cmd.cdw11 = (UINT32)(native_lba >> 32);
            cmd.cdw12 = (native_cnt - 1U) & 0xFFFFU;
            if (!nvme_submit_io_cmd(ctrl, &cmd, NULL)) return 0;

            sector_count -= take;
            cur_lba += take;
            ptr += take * 512U;
        }
        return 1;
    }

    if (ctrl->sector_size != 512) return 0;

    int direct_dma = ((((UINT64)(UINTN)ptr) & 0xFFFULL) == 0) &&
                     (((UINT64)(UINTN)ptr) < 0x100000000ULL);
    UINT32 max_sec = direct_dma ? (ctrl->max_transfer_pages * 8U)
                                : ((ctrl->max_transfer_pages >= 16U) ? 128U : (ctrl->max_transfer_pages * 8U));

    while (sector_count > 0) {
        UINT32 count = (sector_count > max_sec) ? max_sec : sector_count;
        UINT64 dma_addr = direct_dma ? (UINT64)(UINTN)ptr : (UINT64)(UINTN)g_nvme_io_dma;
        if (!direct_dma) __builtin_memcpy(g_nvme_io_dma, ptr, count * 512U);

        NVME_COMMAND cmd;
        __builtin_memset(&cmd, 0, sizeof(NVME_COMMAND));
        cmd.opcode = NVME_NVM_CMD_WRITE;
        cmd.nsid = ctrl->nsid;
        nvme_setup_prp(&cmd, dma_addr, count * 512U);
        cmd.cdw10 = (UINT32)(cur_lba & 0xFFFFFFFFULL);
        cmd.cdw11 = (UINT32)(cur_lba >> 32);
        cmd.cdw12 = (count - 1U) & 0xFFFFU;

        if (!nvme_submit_io_cmd(ctrl, &cmd, NULL)) return 0;

        sector_count -= count;
        cur_lba += count;
        ptr += count * 512U;
    }
    return 1;
}