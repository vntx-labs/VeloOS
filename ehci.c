#include "ehci.h"
#include "pmm_vmm.h"

#ifndef NULL
#define NULL ((void*)0)
#endif

extern void klog(const char *message);
extern void klog_dec(UINT64 value);
extern void klog_hex(UINT64 value);

volatile int g_ehci_last_err = 0;

#define EHCI_MAX_CTRLS                  4
#define EHCI_MAX_DEVS_PER_CTRL          16
#define EHCI_MAX_MSC_DEVICES            4
#define EHCI_KEYBOARD_REPORT_QUEUE_SIZE 16

#define EHCI_SPEED_FULL 0
#define EHCI_SPEED_LOW  1
#define EHCI_SPEED_HIGH 2

#define EHCI_USBCMD     0x00
#define EHCI_USBSTS     0x04
#define EHCI_USBINTR    0x08
#define EHCI_FRINDEX    0x0C
#define EHCI_CTRLDSSEG  0x10
#define EHCI_PERIODIC   0x14
#define EHCI_ASYNC      0x18
#define EHCI_CONFIGFLAG 0x40
#define EHCI_PORTSC(p)  (0x44U + (UINT32)(p) * 4U)

typedef struct __attribute__((packed, aligned(64))) {
    UINT32 next_qtd;
    UINT32 alt_next_qtd;
    UINT32 token;
    UINT32 buffer[5];
    UINT32 ext_buffer[5];
    UINT32 pad[3];
} EhciQtd;

typedef struct __attribute__((packed, aligned(64))) {
    UINT32 horiz_link;
    UINT32 ep_char;
    UINT32 ep_caps;
    UINT32 current_qtd;
    UINT32 next_qtd;
    UINT32 alt_next_qtd;
    UINT32 token;
    UINT32 buffer[5];
    UINT32 ext_buffer[5];
    UINT32 pad[4];
} EhciQh;

typedef struct {
    UINT8  active;
    UINT8  ep_addr;
    UINT8  iface_num;
    UINT16 max_packet;
    UINT8  dt;
    UINT8  qtd_idx;
    EhciQh  qh  __attribute__((aligned(64)));
    EhciQtd qtd[2] __attribute__((aligned(64)));
    UINT8  report[64] __attribute__((aligned(64)));
} EhciIntEp;

typedef struct EhciController EhciController;

typedef struct {
    EhciController *ctrl;
    UINT8  active;
    UINT8  addr;
    UINT8  root_port;
    UINT8  speed;
    UINT8  tt_addr;
    UINT8  tt_port;
    UINT16 ep0_mps;
    UINT8  is_hub;

    EhciIntEp keyboard;
    EhciIntEp mouse;

    UINT8  msc_present;
    UINT8  msc_interface;
    UINT8  bulk_in_ep;
    UINT8  bulk_out_ep;
    UINT16 bulk_in_mps;
    UINT16 bulk_out_mps;
    UINT8  bulk_in_dt;
    UINT8  bulk_out_dt;
} EhciDevice;

struct EhciController {
    UINT32 frame_list[1024] __attribute__((aligned(4096)));
    EhciQh async_head       __attribute__((aligned(64)));
    EhciQh async_qh[2]      __attribute__((aligned(64)));
    EhciQtd async_qtd[4]    __attribute__((aligned(64)));
    UINT8  setup_buf[8]     __attribute__((aligned(64)));
    UINT8  data_buf[1024]   __attribute__((aligned(64)));

    int    active;
    UINT8  pci_bus;
    UINT8  pci_dev;
    UINT8  pci_func;
    volatile UINT8 *cap;
    volatile UINT8 *op;
    UINT8  n_ports;
    UINT8  ppc;
    UINT8  next_addr;
    UINT8  qh_toggle;

    EhciDevice devices[EHCI_MAX_DEVS_PER_CTRL];
    UINT8  dev_count;
};

typedef struct {
    EhciDevice *dev;
    EHCI_MSC_INFO info;
    UINT32 native_sector_size;
    UINT32 tag_seq;
} EhciMscDevice;

typedef struct __attribute__((packed)) {
    UINT32 dCBWSignature;
    UINT32 dCBWTag;
    UINT32 dCBWDataTransferLength;
    UINT8  bmCBWFlags;
    UINT8  bCBWLUN;
    UINT8  bCBWCBLength;
    UINT8  CBWCB[16];
} EhciCbw;

typedef struct __attribute__((packed)) {
    UINT32 dCSWSignature;
    UINT32 dCSWTag;
    UINT32 dCSWDataResidue;
    UINT8  bCSWStatus;
} EhciCsw;

static EhciController *g_ehci_ctrls[EHCI_MAX_CTRLS] = {0};
static int g_ehci_count = 0;

static EhciMscDevice g_ehci_msc[EHCI_MAX_MSC_DEVICES];
static int g_ehci_msc_count = 0;
static UINT8 g_ehci_msc_dma[65536] __attribute__((aligned(4096)));

static UINT8 g_ehci_kb_reports[EHCI_KEYBOARD_REPORT_QUEUE_SIZE][8];
static UINT8 g_ehci_ms_report[4];
static volatile UINT8 g_ehci_kb_read = 0;
static volatile UINT8 g_ehci_kb_write = 0;
static volatile UINT8 g_ehci_ms_ready = 0;
static UINT8 g_ehci_ms_len = 0;

static inline void ehci_out32(UINT16 port, UINT32 val) {
    __asm__ volatile("outl %0, %1" : : "a"(val), "Nd"(port));
}
static inline UINT32 ehci_in32(UINT16 port) {
    UINT32 val;
    __asm__ volatile("inl %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}
static inline void ehci_out8(UINT16 port, UINT8 val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}
static inline UINT8 ehci_in8(UINT16 port) {
    UINT8 val;
    __asm__ volatile("inb %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

static void ehci_delay_1ms(void) {
    const UINT16 count = 1193;
    UINT8 g = ehci_in8(0x61);
    if (g == 0xFF) {
        for (volatile UINT32 i = 0; i < 200000; i++) __asm__ volatile("pause");
        return;
    }
    ehci_out8(0x61, (UINT8)((g & 0xFC) | 0x01));
    ehci_out8(0x43, 0xB0);
    ehci_out8(0x42, (UINT8)(count & 0xFF));
    ehci_out8(0x42, (UINT8)(count >> 8));
    UINT8 g2 = (UINT8)(ehci_in8(0x61) & 0xFE);
    ehci_out8(0x61, g2);
    ehci_out8(0x61, (UINT8)(g2 | 0x01));

    UINT32 guard = 0;
    while (!(ehci_in8(0x61) & 0x20)) {
        if (++guard > 5000000U) break;
        __asm__ volatile("pause");
    }
    ehci_out8(0x61, g);
}

static void ehci_delay_ms(UINT32 ms) {
    for (UINT32 i = 0; i < ms; i++) ehci_delay_1ms();
}

static UINT32 pci_read32(UINT8 bus, UINT8 dev, UINT8 func, UINT8 off) {
    UINT32 addr = (1U << 31) | ((UINT32)bus << 16) | ((UINT32)(dev & 0x1F) << 11) |
                  ((UINT32)(func & 7) << 8) | (off & 0xFC);
    ehci_out32(0xCF8, addr);
    return ehci_in32(0xCFC);
}

static void pci_write32(UINT8 bus, UINT8 dev, UINT8 func, UINT8 off, UINT32 val) {
    UINT32 addr = (1U << 31) | ((UINT32)bus << 16) | ((UINT32)(dev & 0x1F) << 11) |
                  ((UINT32)(func & 7) << 8) | (off & 0xFC);
    ehci_out32(0xCF8, addr);
    ehci_out32(0xCFC, val);
}

static inline UINT32 cap_read32(EhciController *c, UINT32 off) {
    return *(volatile UINT32 *)(c->cap + off);
}
static inline UINT32 op_read32(EhciController *c, UINT32 off) {
    return *(volatile UINT32 *)(c->op + off);
}
static inline void op_write32(EhciController *c, UINT32 off, UINT32 val) {
    *(volatile UINT32 *)(c->op + off) = val;
}

static void ehci_fill_qtd(EhciQtd *qtd, UINT32 next, UINT8 pid, UINT8 dt,
                          UINT32 len, void *buf) {
    __builtin_memset(qtd, 0, sizeof(*qtd));
    qtd->next_qtd = next;
    qtd->alt_next_qtd = 1U;
    qtd->token = ((UINT32)(dt & 1U) << 31) |
                 ((len & 0x7FFFU) << 16) |
                 (3U << 10) |
                 ((UINT32)(pid & 3U) << 8) |
                 0x80U;
    if (buf && len > 0) {
        UINT32 addr = (UINT32)(UINTN)buf;
        qtd->buffer[0] = addr;
        UINT32 page = (addr & ~0xFFFU) + 0x1000U;
        for (int i = 1; i < 5; i++) {
            qtd->buffer[i] = page;
            page += 0x1000U;
        }
    }
}

static void ehci_async_doorbell(EhciController *c) {
    if (op_read32(c, EHCI_USBSTS) & (1U << 12)) return;
    op_write32(c, EHCI_USBSTS, (1U << 5));
    UINT32 cmd = op_read32(c, EHCI_USBCMD);
    if (!(cmd & (1U << 5))) return;
    op_write32(c, EHCI_USBCMD, cmd | (1U << 6));
    for (UINT32 spin = 0; spin < 25000; spin++) {
        if ((op_read32(c, EHCI_USBSTS) & (1U << 5)) &&
            !(op_read32(c, EHCI_USBCMD) & (1U << 6))) goto done;
        __asm__ volatile("pause");
    }
    for (UINT32 ms = 0; ms < 50; ms++) {
        if ((op_read32(c, EHCI_USBSTS) & (1U << 5)) ||
            !(op_read32(c, EHCI_USBCMD) & (1U << 6))) break;
        ehci_delay_1ms();
    }
done:
    op_write32(c, EHCI_USBSTS, (1U << 5));
}

static int ehci_run_async_qh(EhciController *c, EhciQh *qh, EhciQtd *first_qtd,
                             UINT32 num_qtds, UINT32 timeout_ms) {
    UINT32 cmd = op_read32(c, EHCI_USBCMD);
    if (!(cmd & 1U) || !(cmd & (1U << 5))) {
        op_write32(c, EHCI_USBCMD, cmd | (1U << 5) | (1U << 4) | 1U);
    }

    EhciQtd *last_qtd = &first_qtd[num_qtds - 1U];

    __asm__ volatile("sfence" ::: "memory");
    qh->horiz_link = c->async_head.horiz_link;
    __asm__ volatile("sfence" ::: "memory");
    c->async_head.horiz_link = (UINT32)(UINTN)qh | 2U;
    __asm__ volatile("sfence" ::: "memory");

    int ok = 0;
    for (UINT32 ms = 0; ms < timeout_ms; ms++) {
        for (UINT32 spin = 0; spin < 80000; spin++) {
            __asm__ volatile("lfence" ::: "memory");
            UINT32 tok = *(volatile UINT32 *)&last_qtd->token;
            if (!(tok & 0x80U)) {
                ok = !(tok & 0x7CU);
                goto done;
            }
            UINT32 qh_tok = *(volatile UINT32 *)&qh->token;
            if (qh_tok & 0x40U) {
                ok = 0;
                goto done;
            }
            /* Echtes Short-Packet auf frueherem qTD (rem > 0) erkennen */
            for (UINT32 q = 0; q + 1U < num_qtds; q++) {
                UINT32 qt = *(volatile UINT32 *)&first_qtd[q].token;
                if (!(qt & 0x80U)) {
                    if (qt & 0x7CU) {
                        ok = 0;
                        goto done;
                    }
                    if (((qt >> 16) & 0x7FFFU) != 0) {
                        ok = 1;
                        goto done;
                    }
                }
            }
            __asm__ volatile("pause");
        }
        ehci_delay_1ms();
    }

done:
    c->async_head.horiz_link = qh->horiz_link;
    ehci_async_doorbell(c);
    __asm__ volatile("lfence" ::: "memory");
    return ok;
}

static int ehci_control_transfer(EhciDevice *dev, UINT8 req_type, UINT8 req,
                                 UINT16 val, UINT16 idx, UINT16 len, void *data_inout) {
    EhciController *c = dev->ctrl;
    if (len > sizeof(c->data_buf)) return 0;

    c->setup_buf[0] = req_type;
    c->setup_buf[1] = req;
    c->setup_buf[2] = (UINT8)(val & 0xFF);
    c->setup_buf[3] = (UINT8)(val >> 8);
    c->setup_buf[4] = (UINT8)(idx & 0xFF);
    c->setup_buf[5] = (UINT8)(idx >> 8);
    c->setup_buf[6] = (UINT8)(len & 0xFF);
    c->setup_buf[7] = (UINT8)(len >> 8);

    if (len > 0 && !(req_type & 0x80) && data_inout) {
        __builtin_memcpy(c->data_buf, data_inout, len);
    }

    EhciQtd *setup_qtd  = &c->async_qtd[0];
    EhciQtd *data_qtd   = &c->async_qtd[1];
    EhciQtd *status_qtd = &c->async_qtd[2];
    UINT32 num_qtds;

    if (len > 0) {
        UINT8 data_pid = (req_type & 0x80) ? 1U : 0U;
        UINT8 stat_pid = (req_type & 0x80) ? 0U : 1U;
        ehci_fill_qtd(setup_qtd, (UINT32)(UINTN)data_qtd, 2U, 0U, 8U, c->setup_buf);
        ehci_fill_qtd(data_qtd, (UINT32)(UINTN)status_qtd, data_pid, 1U, len, c->data_buf);
        ehci_fill_qtd(status_qtd, 1U, stat_pid, 1U, 0U, NULL);
        num_qtds = 3U;
    } else {
        ehci_fill_qtd(setup_qtd, (UINT32)(UINTN)data_qtd, 2U, 0U, 8U, c->setup_buf);
        ehci_fill_qtd(data_qtd, 1U, 1U, 1U, 0U, NULL);
        num_qtds = 2U;
    }

    EhciQh *qh = &c->async_qh[c->qh_toggle];
    c->qh_toggle ^= 1U;
    __builtin_memset(qh, 0, sizeof(*qh));
    UINT32 ctrl_flag = (dev->speed != EHCI_SPEED_HIGH) ? (1U << 27) : 0U;
    UINT32 rl = (dev->speed == EHCI_SPEED_HIGH) ? (4U << 28) : 0U;
    qh->ep_char = (dev->addr & 0x7FU) |
                  ((UINT32)(dev->speed & 3U) << 12) |
                  (1U << 14) |
                  ((UINT32)(dev->ep0_mps & 0x7FFU) << 16) |
                  ctrl_flag | rl;
    qh->ep_caps = (1U << 30);
    if (dev->speed != EHCI_SPEED_HIGH) {
        qh->ep_caps |= ((UINT32)(dev->tt_addr & 0x7FU) << 16) |
                       ((UINT32)(dev->tt_port & 0x7FU) << 23);
    }
    qh->next_qtd = (UINT32)(UINTN)setup_qtd;
    qh->alt_next_qtd = 1U;

    int ok = ehci_run_async_qh(c, qh, setup_qtd, num_qtds, 500);
    if (ok && len > 0 && (req_type & 0x80) && data_inout) {
        __builtin_memcpy(data_inout, c->data_buf, len);
    }
    return ok;
}

static int ehci_bulk_transfer(EhciDevice *dev, UINT8 ep_addr, UINT16 mps,
                              UINT8 *dt, void *buf, UINT32 len) {
    EhciController *c = dev->ctrl;
    if (len > 65536U) return 0;

    UINT8 dir_in = (ep_addr & 0x80U) ? 1U : 0U;
    UINT8 ep_num = ep_addr & 0x0FU;
    if (!dir_in && len > 0 && buf) {
        __builtin_memcpy(g_ehci_msc_dma, buf, len);
    }

    UINT32 num_qtds = (len == 0) ? 1U : ((len + 16383U) / 16384U);
    UINT32 rem = len;
    UINT8 *dma_ptr = g_ehci_msc_dma;
    UINT8 cur_dt = *dt;

    for (UINT32 q = 0; q < num_qtds; q++) {
        UINT32 chunk = (rem > 16384U) ? 16384U : rem;
        UINT32 next = (q + 1U < num_qtds) ? (UINT32)(UINTN)&c->async_qtd[q + 1U] : 1U;
        ehci_fill_qtd(&c->async_qtd[q], next, dir_in ? 1U : 0U, cur_dt,
                      chunk, (chunk > 0) ? dma_ptr : NULL);
        if (mps > 0 && chunk > 0) {
            UINT32 pkts = (chunk + mps - 1U) / mps;
            if (pkts & 1U) cur_dt ^= 1U;
        }
        dma_ptr += chunk;
        rem -= chunk;
    }

    EhciQtd *last_qtd = &c->async_qtd[num_qtds - 1U];
    EhciQh *qh = &c->async_qh[c->qh_toggle];
    c->qh_toggle ^= 1U;
    __builtin_memset(qh, 0, sizeof(*qh));
    UINT32 rl = (dev->speed == EHCI_SPEED_HIGH) ? (4U << 28) : 0U;
    qh->ep_char = (dev->addr & 0x7FU) |
                  ((UINT32)ep_num << 8) |
                  ((UINT32)(dev->speed & 3U) << 12) |
                  (1U << 14) |
                  ((UINT32)(mps & 0x7FFU) << 16) | rl;
    qh->ep_caps = (1U << 30);
    if (dev->speed != EHCI_SPEED_HIGH) {
        qh->ep_caps |= ((UINT32)(dev->tt_addr & 0x7FU) << 16) |
                       ((UINT32)(dev->tt_port & 0x7FU) << 23);
    }
    qh->next_qtd = (UINT32)(UINTN)&c->async_qtd[0];
    qh->alt_next_qtd = 1U;

    int ok = ehci_run_async_qh(c, qh, &c->async_qtd[0], num_qtds, 5000);

    if (!ok) {
        g_ehci_last_err = (qh->token & 0x7CU) ? (200 + (int)(qh->token & 0x7CU)) : 299;
        klog("[-] EHCI bulk error qh_tok=");
        klog_hex(qh->token);
        klog(" ep=");
        klog_hex(ep_addr);
        klog("\n");
        if (qh->token & 0x40U) {
            (void)ehci_control_transfer(dev, 0x02, 1, 0, ep_addr, 0, NULL);
            *dt = 0;
        }
        return 0;
    }

    UINT32 rem_last = (last_qtd->token >> 16) & 0x7FFFU;
    if (!(last_qtd->token & 0x80U) && rem_last == 0) {
        *dt = cur_dt;
    } else {
        *dt = (UINT8)((qh->token >> 31) & 1U);
    }

    if (dir_in && len > 0 && buf) {
        __builtin_memcpy(buf, g_ehci_msc_dma, len);
    }
    return 1;
}

static void ehci_msc_reset_recovery(EhciDevice *dev) {
    (void)ehci_control_transfer(dev, 0x21, 0xFF, 0, dev->msc_interface, 0, NULL);
    ehci_delay_ms(100);
    (void)ehci_control_transfer(dev, 0x02, 1, 0, dev->bulk_in_ep, 0, NULL);
    (void)ehci_control_transfer(dev, 0x02, 1, 0, dev->bulk_out_ep, 0, NULL);
    dev->bulk_in_dt = 0;
    dev->bulk_out_dt = 0;
}

static int ehci_msc_cmd(EhciMscDevice *msc, const UINT8 *cdb, UINT8 cdb_len,
                        void *buf, UINT32 len, int dir_in) {
    EhciDevice *dev = msc->dev;
    if (!dev || !dev->active || !dev->msc_present || len > 65536U) return 0;

    static EhciCbw cbw __attribute__((aligned(64)));
    static EhciCsw csw __attribute__((aligned(64)));

    __builtin_memset(&cbw, 0, sizeof(cbw));
    cbw.dCBWSignature = 0x43425355U;
    cbw.dCBWTag = ++msc->tag_seq;
    cbw.dCBWDataTransferLength = len;
    cbw.bmCBWFlags = dir_in ? 0x80 : 0x00;
    cbw.bCBWCBLength = cdb_len;
    for (UINT8 i = 0; i < cdb_len && i < 16; i++) cbw.CBWCB[i] = cdb[i];

    if (!ehci_bulk_transfer(dev, dev->bulk_out_ep, dev->bulk_out_mps,
                            &dev->bulk_out_dt, &cbw, sizeof(cbw))) {
        if (!g_ehci_last_err) g_ehci_last_err = 290;
        klog("[-] EHCI-MSC: CBW bulk_out fehlgeschlagen\n");
        ehci_msc_reset_recovery(dev);
        return 0;
    }

    if (len > 0 && buf) {
        UINT8 ep  = dir_in ? dev->bulk_in_ep  : dev->bulk_out_ep;
        UINT16 mp = dir_in ? dev->bulk_in_mps : dev->bulk_out_mps;
        UINT8 *dt = dir_in ? &dev->bulk_in_dt : &dev->bulk_out_dt;
        if (!ehci_bulk_transfer(dev, ep, mp, dt, buf, len)) {
            int data_err = g_ehci_last_err;
            if (!data_err) data_err = 291;
            klog("[-] EHCI-MSC: DATA bulk fehlgeschlagen\n");
            if (data_err != 299) {
                __builtin_memset(&csw, 0, sizeof(csw));
                (void)ehci_bulk_transfer(dev, dev->bulk_in_ep, dev->bulk_in_mps,
                                         &dev->bulk_in_dt, &csw, sizeof(csw));
            }
            g_ehci_last_err = data_err;
            ehci_msc_reset_recovery(dev);
            return 0;
        }
    }

    __builtin_memset(&csw, 0, sizeof(csw));
    if (!ehci_bulk_transfer(dev, dev->bulk_in_ep, dev->bulk_in_mps,
                            &dev->bulk_in_dt, &csw, sizeof(csw))) {
        if (!g_ehci_last_err) g_ehci_last_err = 292;
        klog("[-] EHCI-MSC: CSW bulk_in fehlgeschlagen\n");
        ehci_msc_reset_recovery(dev);
        return 0;
    }
    if (csw.dCSWSignature != 0x53425355U || csw.dCSWTag != cbw.dCBWTag) {
        g_ehci_last_err = 293;
        klog("[-] EHCI-MSC: CSW Signatur/Tag ungueltig\n");
        ehci_msc_reset_recovery(dev);
        return 0;
    }
    if (csw.bCSWStatus != 0) {
        g_ehci_last_err = 280 + csw.bCSWStatus;
        klog("[-] EHCI-MSC: CSW Status=");
        klog_dec(csw.bCSWStatus);
        klog("\n");
        if (csw.bCSWStatus >= 2) ehci_msc_reset_recovery(dev);
        return 0;
    }
    return 1;
}

static void ehci_register_msc(EhciDevice *dev) {
    if (g_ehci_msc_count >= EHCI_MAX_MSC_DEVICES) return;
    EhciMscDevice *msc = &g_ehci_msc[g_ehci_msc_count];
    __builtin_memset(msc, 0, sizeof(*msc));
    msc->dev = dev;

    UINT8 cdb[16], resp[64];
    __builtin_memset(cdb, 0, sizeof(cdb));
    __builtin_memset(resp, 0, sizeof(resp));
    cdb[0] = 0x12; cdb[4] = 36;
    if (ehci_msc_cmd(msc, cdb, 6, resp, 36, 1)) {
        if ((resp[0] & 0x1FU) != 0x00) return;
        int pos = 0;
        for (int i = 8; i < 32 && pos < 40; i++) {
            char ch = (char)resp[i];
            if (ch >= 32 && ch <= 126) msc->info.model[pos++] = ch;
        }
        while (pos > 0 && msc->info.model[pos - 1] == ' ') pos--;
        msc->info.model[pos] = '\0';
    }
    if (!msc->info.model[0]) {
        __builtin_memcpy(msc->info.model, "USB 2.0 Storage", 16);
    }

    for (int retry = 0; retry < 5; retry++) {
        __builtin_memset(cdb, 0, sizeof(cdb));
        if (ehci_msc_cmd(msc, cdb, 6, NULL, 0, 1)) break;
        __builtin_memset(cdb, 0, sizeof(cdb));
        cdb[0] = 0x03; cdb[4] = 18;
        (void)ehci_msc_cmd(msc, cdb, 6, resp, 18, 1);
        ehci_delay_ms(20);
    }

    __builtin_memset(cdb, 0, sizeof(cdb));
    __builtin_memset(resp, 0, sizeof(resp));
    cdb[0] = 0x25;
    if (!ehci_msc_cmd(msc, cdb, 10, resp, 8, 1)) return;

    UINT32 last_lba = ((UINT32)resp[0] << 24) | ((UINT32)resp[1] << 16) |
                      ((UINT32)resp[2] << 8)  | (UINT32)resp[3];
    UINT32 blk_sz   = ((UINT32)resp[4] << 24) | ((UINT32)resp[5] << 16) |
                      ((UINT32)resp[6] << 8)  | (UINT32)resp[7];
    if (blk_sz == 0) blk_sz = 512;

    msc->native_sector_size = blk_sz;
    msc->info.active = 1;
    msc->info.pci_bus = dev->ctrl->pci_bus;
    msc->info.pci_dev = dev->ctrl->pci_dev;
    msc->info.pci_func = dev->ctrl->pci_func;
    msc->info.root_port = dev->root_port;
    msc->info.sector_size = 512U;
    msc->info.sector_count = ((UINT64)last_lba + 1ULL) * (UINT64)(blk_sz / 512U);

    klog("[EHCI-MSC] USB-Laufwerk bereit: ");
    klog(msc->info.model);
    klog(" (Sektoren=");
    klog_dec(msc->info.sector_count);
    klog(", BlkSz=");
    klog_dec(blk_sz);
    klog(")\n");

    g_ehci_msc_count++;
}

static void ehci_attach_int_qh(EhciDevice *dev, EhciIntEp *ep) {
    EhciController *c = dev->ctrl;
    EhciQh *qh = &ep->qh;
    EhciQtd *qtd = &ep->qtd[0];

    ep->dt = 0;
    ep->qtd_idx = 0;
    __builtin_memset(qh, 0, sizeof(*qh));
    __builtin_memset(ep->report, 0, sizeof(ep->report));

    UINT16 req_len = ep->max_packet;
    if (req_len == 0 || req_len > sizeof(ep->report)) req_len = sizeof(ep->report);
    ehci_fill_qtd(qtd, 1U, 1U, ep->dt, req_len, ep->report);

    UINT8 ep_num = ep->ep_addr & 0x0FU;
    qh->ep_char = (dev->addr & 0x7FU) |
                  ((UINT32)ep_num << 8) |
                  ((UINT32)(dev->speed & 3U) << 12) |
                  (1U << 14) |
                  ((UINT32)(ep->max_packet & 0x7FFU) << 16);

    qh->ep_caps = 0x01U | (1U << 30);
    if (dev->speed != EHCI_SPEED_HIGH) {
        qh->ep_caps |= (0x1CU << 8) |
                       ((UINT32)(dev->tt_addr & 0x7FU) << 16) |
                       ((UINT32)(dev->tt_port & 0x7FU) << 23);
    }
    qh->next_qtd = (UINT32)(UINTN)qtd;
    qh->alt_next_qtd = 1U;

    __asm__ volatile("sfence" ::: "memory");
    UINT32 old_head = c->frame_list[0];
    qh->horiz_link = old_head;
    __asm__ volatile("sfence" ::: "memory");
    for (int f = 0; f < 1024; f += 8) {
        c->frame_list[f] = (UINT32)(UINTN)qh | 2U;
    }
}

static void ehci_parse_config(EhciDevice *dev, const UINT8 *desc, UINT16 total_len) {
    UINT8 cur_cls = 0, cur_sub = 0, cur_proto = 0, cur_if = 0;

    for (UINT16 pos = 0; pos + 2 <= total_len;) {
        UINT8 len = desc[pos];
        UINT8 typ = desc[pos + 1];
        if (len < 2 || pos + len > total_len) break;

        if (typ == 4 && len >= 9) {
            cur_if    = desc[pos + 2];
            cur_cls   = desc[pos + 5];
            cur_sub   = desc[pos + 6];
            cur_proto = desc[pos + 7];
        } else if (typ == 5 && len >= 7) {
            UINT8 ep_addr = desc[pos + 2];
            UINT8 attr    = desc[pos + 3];
            UINT16 pkt    = (UINT16)desc[pos + 4] | ((UINT16)desc[pos + 5] << 8);
            pkt &= 0x7FFU;

            if (cur_cls == 3 && (ep_addr & 0x80) && (attr & 0x03) == 0x03) {
                if (cur_proto == 1 && !dev->keyboard.active) {
                    dev->keyboard.active = 1;
                    dev->keyboard.ep_addr = ep_addr;
                    dev->keyboard.iface_num = cur_if;
                    dev->keyboard.max_packet = (pkt > 0 && pkt <= 64) ? pkt : 8;
                } else if (cur_proto == 2 && !dev->mouse.active) {
                    dev->mouse.active = 1;
                    dev->mouse.ep_addr = ep_addr;
                    dev->mouse.iface_num = cur_if;
                    dev->mouse.max_packet = (pkt > 0 && pkt <= 64) ? pkt : 8;
                }
            } else if (cur_cls == 0x08 && cur_sub == 0x06 && cur_proto == 0x50 && (attr & 0x03) == 0x02) {
                dev->msc_interface = cur_if;
                if ((ep_addr & 0x80) && !dev->bulk_in_ep) {
                    dev->bulk_in_ep = ep_addr;
                    dev->bulk_in_mps = pkt ? pkt : 512;
                } else if (!(ep_addr & 0x80) && !dev->bulk_out_ep) {
                    dev->bulk_out_ep = ep_addr;
                    dev->bulk_out_mps = pkt ? pkt : 512;
                }
            }
        }
        pos += len;
    }

    if (dev->bulk_in_ep && dev->bulk_out_ep) dev->msc_present = 1;
}

static int ehci_enumerate_device(EhciController *c, UINT8 root_port, UINT8 speed,
                                 UINT8 hub_depth, UINT8 tt_addr, UINT8 tt_port) {
    if (c->dev_count >= EHCI_MAX_DEVS_PER_CTRL || c->next_addr > 120) return 0;

    EhciDevice *dev = &c->devices[c->dev_count];
    __builtin_memset(dev, 0, sizeof(*dev));
    dev->ctrl = c;
    dev->addr = 0;
    dev->root_port = root_port;
    dev->speed = speed;
    dev->tt_addr = tt_addr;
    dev->tt_port = tt_port;
    dev->ep0_mps = (speed == EHCI_SPEED_HIGH) ? 64 : 8;

    UINT8 desc[64];
    __builtin_memset(desc, 0, sizeof(desc));

    if (!ehci_control_transfer(dev, 0x80, 6, 0x0100, 0, 8, desc)) {
        return 0;
    }
    UINT16 real_mps = desc[7];
    if (real_mps >= 8 && real_mps <= 64) dev->ep0_mps = real_mps;

    UINT8 new_addr = c->next_addr++;
    if (!ehci_control_transfer(dev, 0x00, 5, new_addr, 0, 0, NULL)) {
        return 0;
    }
    dev->addr = new_addr;
    ehci_delay_ms(5);

    __builtin_memset(desc, 0, 18);
    if (!ehci_control_transfer(dev, 0x80, 6, 0x0100, 0, 18, desc)) {
        return 0;
    }
    UINT8 dev_class = desc[4];

    UINT8 cfg_buf[512];
    __builtin_memset(cfg_buf, 0, sizeof(cfg_buf));
    if (!ehci_control_transfer(dev, 0x80, 6, 0x0200, 0, 9, cfg_buf)) {
        return 0;
    }
    UINT16 total_len = (UINT16)cfg_buf[2] | ((UINT16)cfg_buf[3] << 8);
    UINT8 cfg_val = cfg_buf[5] ? cfg_buf[5] : 1;
    if (total_len > sizeof(cfg_buf)) total_len = sizeof(cfg_buf);
    if (total_len >= 9) {
        (void)ehci_control_transfer(dev, 0x80, 6, 0x0200, 0, total_len, cfg_buf);
        ehci_parse_config(dev, cfg_buf, total_len);
    }

    dev->active = 1;
    c->dev_count++;

    if (dev_class == 0x09 && hub_depth < 3) {
        if (!ehci_control_transfer(dev, 0x00, 9, cfg_val, 0, 0, NULL)) return 0;
        UINT8 hub_desc[16];
        __builtin_memset(hub_desc, 0, sizeof(hub_desc));
        if (!ehci_control_transfer(dev, 0xA0, 6, 0x2900, 0, 9, hub_desc)) return 0;

        UINT8 nports = hub_desc[2];
        if (nports > 15) nports = 15;
        dev->is_hub = 1;

        for (UINT8 hp = 1; hp <= nports; hp++) {
            (void)ehci_control_transfer(dev, 0x23, 3, 8, hp, 0, NULL);
        }
        ehci_delay_ms(30);

        for (UINT8 hp = 1; hp <= nports; hp++) {
            UINT8 st[4] = {0};
            if (!ehci_control_transfer(dev, 0xA3, 0, 0, hp, 4, st)) continue;
            if (!(st[0] & 0x01)) continue;

            (void)ehci_control_transfer(dev, 0x23, 3, 4, hp, 0, NULL);
            ehci_delay_ms(20);
            for (int w = 0; w < 20; w++) {
                if (!ehci_control_transfer(dev, 0xA3, 0, 0, hp, 4, st)) break;
                if (!(st[0] & 0x10)) break;
                ehci_delay_ms(5);
            }
            (void)ehci_control_transfer(dev, 0x23, 1, 20, hp, 0, NULL);
            ehci_delay_ms(10);

            if (!ehci_control_transfer(dev, 0xA3, 0, 0, hp, 4, st)) continue;
            if (!(st[0] & 0x02)) continue;

            UINT8 child_speed = EHCI_SPEED_FULL;
            if (st[1] & 0x02) child_speed = EHCI_SPEED_LOW;
            else if (st[1] & 0x04) child_speed = EHCI_SPEED_HIGH;

            UINT8 next_tt_addr = (speed == EHCI_SPEED_HIGH) ? dev->addr : tt_addr;
            UINT8 next_tt_port = (speed == EHCI_SPEED_HIGH) ? hp : tt_port;

            ehci_enumerate_device(c, (UINT8)(root_port + hp), child_speed,
                                  (UINT8)(hub_depth + 1), next_tt_addr, next_tt_port);
        }
        return 1;
    }

    if (!dev->keyboard.active && !dev->mouse.active && !dev->msc_present) {
        return 0;
    }

    if (!ehci_control_transfer(dev, 0x00, 9, cfg_val, 0, 0, NULL)) return 0;

    if (dev->keyboard.active) {
        (void)ehci_control_transfer(dev, 0x21, 0x0B, 0, dev->keyboard.iface_num, 0, NULL);
        (void)ehci_control_transfer(dev, 0x21, 0x0A, 0, dev->keyboard.iface_num, 0, NULL);
        ehci_attach_int_qh(dev, &dev->keyboard);
        klog("[EHCI-HID] USB Tastatur bereit (Speed=");
        klog_dec(speed);
        klog(", MPS=");
        klog_dec(dev->keyboard.max_packet);
        klog(")\n");
    }
    if (dev->mouse.active) {
        (void)ehci_control_transfer(dev, 0x21, 0x0B, 0, dev->mouse.iface_num, 0, NULL);
        (void)ehci_control_transfer(dev, 0x21, 0x0A, 0, dev->mouse.iface_num, 0, NULL);
        ehci_attach_int_qh(dev, &dev->mouse);
        klog("[EHCI-HID] USB Maus bereit (Speed=");
        klog_dec(speed);
        klog(", MPS=");
        klog_dec(dev->mouse.max_packet);
        klog(")\n");
    }
    if (dev->msc_present) {
        ehci_register_msc(dev);
    }
    return 1;
}

static int init_single_ehci(UINT8 bus, UINT8 dev, UINT8 func, UINT64 bar0, EhciController *c) {
    if (!bar0 || !vmm_map_mmio_range(bar0, 0x4000)) return 0;

    UINT32 cmd_sts = pci_read32(bus, dev, func, 0x04);
    pci_write32(bus, dev, func, 0x04, (cmd_sts & 0xFFFFU) | (1U << 1) | (1U << 2) | (1U << 10));

    __builtin_memset(c, 0, sizeof(*c));
    c->pci_bus = bus;
    c->pci_dev = dev;
    c->pci_func = func;
    c->cap = (volatile UINT8 *)(UINTN)bar0;
    UINT8 cap_len = c->cap[0];
    c->op = c->cap + cap_len;
    c->next_addr = 1;

    UINT32 hcsparams = cap_read32(c, 0x04);
    UINT32 hccparams = cap_read32(c, 0x08);
    c->n_ports = (UINT8)(hcsparams & 0x0FU);
    c->ppc = (UINT8)((hcsparams >> 4) & 1U);
    if (c->n_ports > 15) c->n_ports = 15;

    UINT32 eecp = (hccparams >> 8) & 0xFFU;
    if (eecp >= 0x40) {
        UINT32 legsup = pci_read32(bus, dev, func, (UINT8)eecp);
        if ((legsup & 0xFFU) == 1U && (legsup & (1U << 16))) {
            pci_write32(bus, dev, func, (UINT8)eecp, legsup | (1U << 24));
            for (UINT32 ms = 0; ms < 500; ms++) {
                if (!(pci_read32(bus, dev, func, (UINT8)eecp) & (1U << 16))) break;
                ehci_delay_1ms();
            }
        }
        pci_write32(bus, dev, func, (UINT8)(eecp + 4), 0x00000000U);
    }

    UINT32 usbcmd = op_read32(c, EHCI_USBCMD);
    op_write32(c, EHCI_USBCMD, usbcmd & ~((1U << 0) | (1U << 4) | (1U << 5)));
    for (UINT32 ms = 0; ms < 200; ms++) {
        if (op_read32(c, EHCI_USBSTS) & (1U << 12)) break;
        ehci_delay_1ms();
    }

    op_write32(c, EHCI_USBCMD, (1U << 1));
    for (UINT32 ms = 0; ms < 500; ms++) {
        if (!(op_read32(c, EHCI_USBCMD) & (1U << 1)) &&
            (op_read32(c, EHCI_USBSTS) & (1U << 12))) break;
        ehci_delay_1ms();
    }
    ehci_delay_ms(20);

    if (hccparams & 1U) {
        op_write32(c, EHCI_CTRLDSSEG, 0U);
    }
    op_write32(c, EHCI_USBINTR, 0U);
    op_write32(c, EHCI_USBSTS, 0x3FU);

    for (int i = 0; i < 1024; i++) c->frame_list[i] = 1U;
    op_write32(c, EHCI_PERIODIC, (UINT32)(UINTN)c->frame_list);

    c->async_head.horiz_link = (UINT32)(UINTN)&c->async_head | 2U;
    c->async_head.ep_char = (2U << 12) | (1U << 15);
    c->async_head.ep_caps = (1U << 30);
    c->async_head.next_qtd = 1U;
    c->async_head.alt_next_qtd = 1U;
    c->async_head.token = 0x40U;
    op_write32(c, EHCI_ASYNC, (UINT32)(UINTN)&c->async_head);

    __asm__ volatile("sfence" ::: "memory");
    op_write32(c, EHCI_USBCMD, (8U << 16) | (1U << 5) | (1U << 4) | 1U);

    int running = 0;
    for (UINT32 ms = 0; ms < 200; ms++) {
        if (!(op_read32(c, EHCI_USBSTS) & (1U << 12))) { running = 1; break; }
        ehci_delay_1ms();
    }
    if (!running) return 0;

    op_write32(c, EHCI_CONFIGFLAG, 1U);
    ehci_delay_ms(50);

    c->active = 1;

    for (UINT8 p = 0; p < c->n_ports; p++) {
        UINT32 psc = op_read32(c, EHCI_PORTSC(p));
        if (c->ppc && !(psc & (1U << 12))) {
            op_write32(c, EHCI_PORTSC(p), (psc & ~0x2AU) | (1U << 12));
            ehci_delay_ms(20);
            psc = op_read32(c, EHCI_PORTSC(p));
        }
        if (!(psc & 1U)) continue;

        if (((psc >> 10) & 3U) == 1U) {
            op_write32(c, EHCI_PORTSC(p), (psc & ~0x2AU) | (1U << 13));
            continue;
        }

        op_write32(c, EHCI_PORTSC(p), (psc & ~(0x2AU | (1U << 2))) | (1U << 8));
        ehci_delay_ms(50);
        psc = op_read32(c, EHCI_PORTSC(p));
        op_write32(c, EHCI_PORTSC(p), psc & ~(0x2AU | (1U << 8)));
        for (UINT32 ms = 0; ms < 100; ms++) {
            if (!(op_read32(c, EHCI_PORTSC(p)) & (1U << 8))) break;
            ehci_delay_1ms();
        }
        ehci_delay_ms(20);

        psc = op_read32(c, EHCI_PORTSC(p));
        if (!(psc & 1U) || !(psc & (1U << 2))) {
            op_write32(c, EHCI_PORTSC(p), (psc & ~0x2AU) | (1U << 13));
            continue;
        }

        klog("[EHCI] Controller ");
        klog_dec((UINT64)g_ehci_count);
        klog(" Port ");
        klog_dec((UINT64)(p + 1));
        klog(" aktiv (High-Speed)\n");

        ehci_enumerate_device(c, (UINT8)(p + 1), EHCI_SPEED_HIGH, 0, 0, 0);
    }

    return 1;
}

int ehci_init(void) {
    g_ehci_count = 0;
    g_ehci_msc_count = 0;
    g_ehci_kb_read = 0;
    g_ehci_kb_write = 0;
    g_ehci_ms_ready = 0;
    g_ehci_last_err = 0;
    __builtin_memset(g_ehci_ctrls, 0, sizeof(g_ehci_ctrls));
    __builtin_memset(g_ehci_msc, 0, sizeof(g_ehci_msc));

    UINTN ctrl_pages = (sizeof(EhciController) + PAGE_SIZE - 1) / PAGE_SIZE;

    for (UINT16 bus = 0; bus < 256; bus++) {
        for (UINT8 dev = 0; dev < 32; dev++) {
            for (UINT8 func = 0; func < 8; func++) {
                if (g_ehci_count >= EHCI_MAX_CTRLS) goto done;

                UINT32 ven_dev = pci_read32((UINT8)bus, dev, func, 0x00);
                if ((ven_dev & 0xFFFFU) == 0xFFFFU) {
                    if (func == 0) break;
                    continue;
                }
                UINT32 class_reg = pci_read32((UINT8)bus, dev, func, 0x08);
                UINT8 base_class = (UINT8)(class_reg >> 24);
                UINT8 sub_class  = (UINT8)(class_reg >> 16);
                UINT8 prog_if    = (UINT8)(class_reg >> 8);

                if (base_class == 0x0C && sub_class == 0x03 && prog_if == 0x20) {
                    UINT32 bar0_low = pci_read32((UINT8)bus, dev, func, 0x10);
                    if (bar0_low & 1U) continue;
                    UINT64 bar0 = (UINT64)(bar0_low & 0xFFFFFFF0U);
                    if ((bar0_low & 0x6U) == 0x4U) {
                        bar0 |= ((UINT64)pci_read32((UINT8)bus, dev, func, 0x14) << 32);
                    }
                    EhciController *c = (EhciController *)pmm_alloc_contiguous_low(ctrl_pages);
                    if (!c) continue;
                    if (init_single_ehci((UINT8)bus, dev, func, bar0, c)) {
                        g_ehci_ctrls[g_ehci_count++] = c;
                    } else {
                        pmm_free_contiguous(c, ctrl_pages);
                    }
                }
            }
        }
    }

done:
    klog("[EHCI] Initialisierung abgeschlossen: ");
    klog_dec((UINT64)g_ehci_count);
    klog(" Controller, ");
    klog_dec((UINT64)g_ehci_msc_count);
    klog(" USB-Laufwerk(e).\n");
    return g_ehci_count > 0;
}

static void ehci_poll_ep(EhciDevice *dev, EhciIntEp *ep, int is_kb) {
    if (!ep->active) return;
    EhciQtd *qtd = &ep->qtd[ep->qtd_idx];
    __asm__ volatile("lfence" ::: "memory");
    UINT32 tok = *(volatile UINT32 *)&qtd->token;
    if (tok & 0x80U) return;

    UINT16 req_len = ep->max_packet;
    if (req_len == 0 || req_len > sizeof(ep->report)) req_len = sizeof(ep->report);

    if (!(tok & 0x7CU)) {
        UINT32 rem = (tok >> 16) & 0x7FFFU;
        UINT32 actual = (req_len >= rem) ? (req_len - rem) : 0;
        if (is_kb && actual >= 3) {
            UINT8 next = (UINT8)((g_ehci_kb_write + 1) % EHCI_KEYBOARD_REPORT_QUEUE_SIZE);
            if (next != g_ehci_kb_read) {
                for (int i = 0; i < 8; i++) g_ehci_kb_reports[g_ehci_kb_write][i] = ep->report[i];
                g_ehci_kb_write = next;
            }
        } else if (!is_kb && actual >= 3) {
            UINT8 copy_len = (actual >= 4) ? 4 : 3;
            for (UINT8 i = 0; i < copy_len; i++) g_ehci_ms_report[i] = ep->report[i];
            if (copy_len < 4) g_ehci_ms_report[3] = 0;
            g_ehci_ms_len = copy_len;
            g_ehci_ms_ready = 1;
        }
        ep->dt ^= 1U;
    } else if (tok & 0x40U) {
        (void)ehci_control_transfer(dev, 0x02, 1, 0, ep->ep_addr, 0, NULL);
        ep->dt = 0;
        ep->qh.token = 0;
    }

    UINT8 next_idx = ep->qtd_idx ^ 1U;
    EhciQtd *next_qtd = &ep->qtd[next_idx];
    __builtin_memset(ep->report, 0, sizeof(ep->report));
    ehci_fill_qtd(next_qtd, 1U, 1U, ep->dt, req_len, ep->report);
    __asm__ volatile("sfence" ::: "memory");
    ep->qh.next_qtd = (UINT32)(UINTN)next_qtd;
    ep->qtd_idx = next_idx;
}

void ehci_poll(void) {
    for (int ci = 0; ci < g_ehci_count; ci++) {
        EhciController *c = g_ehci_ctrls[ci];
        if (!c || !c->active) continue;
        for (UINT8 d = 0; d < c->dev_count; d++) {
            EhciDevice *dev = &c->devices[d];
            if (!dev->active) continue;
            if (dev->keyboard.active) ehci_poll_ep(dev, &dev->keyboard, 1);
            if (dev->mouse.active)    ehci_poll_ep(dev, &dev->mouse, 0);
        }
    }
}

int ehci_read_keyboard_report(uint8_t report[8]) {
    if (!report || g_ehci_kb_read == g_ehci_kb_write) return 0;
    __asm__ volatile("lfence" ::: "memory");
    for (int i = 0; i < 8; i++)
        report[i] = g_ehci_kb_reports[g_ehci_kb_read][i];
    g_ehci_kb_read = (UINT8)((g_ehci_kb_read + 1) % EHCI_KEYBOARD_REPORT_QUEUE_SIZE);
    return 1;
}

int ehci_read_mouse_report(uint8_t report[4]) {
    if (!report || !g_ehci_ms_ready) return 0;
    for (int i = 0; i < 4; i++) report[i] = g_ehci_ms_report[i];
    g_ehci_ms_ready = 0;
    return g_ehci_ms_len;
}

int ehci_msc_get_device_count(void) { return g_ehci_msc_count; }

const EHCI_MSC_INFO* ehci_msc_get_device_info(int index) {
    if (index < 0 || index >= g_ehci_msc_count) return NULL;
    return &g_ehci_msc[index].info;
}

void* ehci_msc_get_device(int index) {
    if (index < 0 || index >= g_ehci_msc_count) return NULL;
    return (void *)&g_ehci_msc[index];
}

static int ehci_msc_cmd_retry(EhciMscDevice *msc, const UINT8 *cdb, UINT8 cdb_len,
                              void *buf, UINT32 len, int dir_in) {
    UINT8 sense[18];
    UINT8 req_sense[6] = { 0x03, 0, 0, 0, 18, 0 };
    int saved_err = 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        g_ehci_last_err = 0;
        if (ehci_msc_cmd(msc, cdb, cdb_len, buf, len, dir_in)) return 1;
        saved_err = g_ehci_last_err;
        __builtin_memset(sense, 0, sizeof(sense));
        (void)ehci_msc_cmd(msc, req_sense, 6, sense, 18, 1);
        ehci_delay_ms(50);
    }
    g_ehci_last_err = saved_err;
    return 0;
}

int ehci_msc_read_sector(void *dev, uint32_t start_lba_low, uint32_t start_lba_high,
                         uint32_t sector_count, void *buf) {
    (void)start_lba_high;
    EhciMscDevice *msc = (EhciMscDevice *)dev;
    if (!msc || !msc->info.active || !buf || sector_count == 0) return 0;

    UINT8 *out = (UINT8 *)buf;
    if (msc->native_sector_size == 4096U) {
        static UINT8 sec4k[65536] __attribute__((aligned(4096)));
        UINT32 cur = start_lba_low;
        while (sector_count > 0) {
            UINT32 nlba = cur / 8U;
            UINT32 sub = cur % 8U;
            UINT32 max_take = 64U - sub;
            UINT32 take = (sector_count < max_take) ? sector_count : max_take;
            UINT32 ncnt = (sub + take + 7U) / 8U;
            UINT8 cdb[10];
            __builtin_memset(cdb, 0, sizeof(cdb));
            cdb[0] = 0x28;
            cdb[2] = (UINT8)(nlba >> 24); cdb[3] = (UINT8)(nlba >> 16);
            cdb[4] = (UINT8)(nlba >> 8);  cdb[5] = (UINT8)(nlba);
            cdb[7] = (UINT8)(ncnt >> 8);  cdb[8] = (UINT8)(ncnt);
            if (!ehci_msc_cmd_retry(msc, cdb, 10, sec4k, ncnt * 4096U, 1)) return 0;
            __builtin_memcpy(out, sec4k + sub * 512U, take * 512U);
            out += take * 512U; cur += take; sector_count -= take;
        }
        return 1;
    }

    if (msc->native_sector_size != 512U) return 0;

    UINT32 lba = start_lba_low;
    UINT32 max_chunk = 64U;
    while (sector_count > 0) {
        UINT32 count = (sector_count > max_chunk) ? max_chunk : sector_count;
        UINT8 cdb[10];
        __builtin_memset(cdb, 0, sizeof(cdb));
        cdb[0] = 0x28;
        cdb[2] = (UINT8)(lba >> 24); cdb[3] = (UINT8)(lba >> 16);
        cdb[4] = (UINT8)(lba >> 8);  cdb[5] = (UINT8)(lba);
        cdb[7] = (UINT8)(count >> 8); cdb[8] = (UINT8)(count);
        if (!ehci_msc_cmd_retry(msc, cdb, 10, out, count * 512U, 1)) {
            if (max_chunk > 8U) {
                max_chunk = 8U;
                continue;
            }
            return 0;
        }
        out += count * 512U; lba += count; sector_count -= count;
    }
    return 1;
}

int ehci_msc_write_sector(void *dev, uint32_t start_lba_low, uint32_t start_lba_high,
                          uint32_t sector_count, const void *buf) {
    (void)start_lba_high;
    EhciMscDevice *msc = (EhciMscDevice *)dev;
    if (!msc || !msc->info.active || !buf || sector_count == 0) return 0;

    const UINT8 *in = (const UINT8 *)buf;
    if (msc->native_sector_size == 4096U) {
        static UINT8 sec4k[65536] __attribute__((aligned(4096)));
        UINT32 cur = start_lba_low;
        while (sector_count > 0) {
            UINT32 nlba = cur / 8U;
            UINT32 sub = cur % 8U;
            UINT32 max_take = 64U - sub;
            UINT32 take = (sector_count < max_take) ? sector_count : max_take;
            UINT32 ncnt = (sub + take + 7U) / 8U;
            UINT8 cdb[10];
            if (sub != 0 || ((sub + take) % 8U) != 0) {
                __builtin_memset(cdb, 0, sizeof(cdb));
                cdb[0] = 0x28;
                cdb[2] = (UINT8)(nlba >> 24); cdb[3] = (UINT8)(nlba >> 16);
                cdb[4] = (UINT8)(nlba >> 8);  cdb[5] = (UINT8)(nlba);
                cdb[7] = (UINT8)(ncnt >> 8);  cdb[8] = (UINT8)(ncnt);
                if (!ehci_msc_cmd_retry(msc, cdb, 10, sec4k, ncnt * 4096U, 1)) return 0;
            }
            __builtin_memcpy(sec4k + sub * 512U, in, take * 512U);

            __builtin_memset(cdb, 0, sizeof(cdb));
            cdb[0] = 0x2A;
            cdb[2] = (UINT8)(nlba >> 24); cdb[3] = (UINT8)(nlba >> 16);
            cdb[4] = (UINT8)(nlba >> 8);  cdb[5] = (UINT8)(nlba);
            cdb[7] = (UINT8)(ncnt >> 8);  cdb[8] = (UINT8)(ncnt);
            if (!ehci_msc_cmd_retry(msc, cdb, 10, sec4k, ncnt * 4096U, 0)) return 0;
            in += take * 512U; cur += take; sector_count -= take;
        }
        return 1;
    }

    if (msc->native_sector_size != 512U) return 0;

    UINT32 lba = start_lba_low;
    UINT32 max_chunk = 64U;
    while (sector_count > 0) {
        UINT32 count = (sector_count > max_chunk) ? max_chunk : sector_count;
        UINT8 cdb[10];
        __builtin_memset(cdb, 0, sizeof(cdb));
        cdb[0] = 0x2A;
        cdb[2] = (UINT8)(lba >> 24); cdb[3] = (UINT8)(lba >> 16);
        cdb[4] = (UINT8)(lba >> 8);  cdb[5] = (UINT8)(lba);
        cdb[7] = (UINT8)(count >> 8); cdb[8] = (UINT8)(count);
        if (!ehci_msc_cmd_retry(msc, cdb, 10, (void *)in, count * 512U, 0)) {
            if (max_chunk > 8U) {
                max_chunk = 8U;
                continue;
            }
            return 0;
        }
        in += count * 512U; lba += count; sector_count -= count;
    }
    return 1;
}