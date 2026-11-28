#include "xhci.h"
#include "pmm_vmm.h"

#ifndef NULL
#define NULL ((void*)0)
#endif

extern void klog(const char *message);
extern void klog_dec(UINT64 value);
extern void klog_hex(UINT64 value);

volatile int g_xhci_last_err = 0;

#define XHCI_MAX_CTRLS                  4
#define XHCI_SLOTS_PER_CTRL             16
#define XHCI_MAX_MSC_DEVICES            4
#define XHCI_RING_SIZE                  64
#define XHCI_EVENT_SIZE                 128
#define XHCI_DATA_SIZE                  1024
#define XHCI_KEYBOARD_REPORT_QUEUE_SIZE 16

#define TRB_CYCLE       (1U << 0)
#define TRB_TC          (1U << 1)
#define TRB_ISP         (1U << 2)
#define TRB_CHAIN       (1U << 4)
#define TRB_IOC         (1U << 5)
#define TRB_IDT         (1U << 6)
#define TRB_TYPE(t)     ((UINT32)(t) << 10)
#define TRB_EP(e)       ((UINT32)(e) << 16)
#define TRB_SLOT(s)     ((UINT32)(s) << 24)

#define PORTSC_CCS          (1U << 0)
#define PORTSC_PED          (1U << 1)
#define PORTSC_PR           (1U << 4)
#define PORTSC_PP           (1U << 9)
#define PORTSC_CSC          (1U << 17)
#define PORTSC_PEC          (1U << 18)
#define PORTSC_WRC          (1U << 19)
#define PORTSC_OCC          (1U << 20)
#define PORTSC_PRC          (1U << 21)
#define PORTSC_PLC          (1U << 22)
#define PORTSC_CEC          (1U << 23)
#define PORTSC_WPR          (1U << 31)
#define PORTSC_CHANGE_BITS  (PORTSC_CSC | PORTSC_PEC | PORTSC_WRC | PORTSC_OCC | \
                             PORTSC_PRC | PORTSC_PLC | PORTSC_CEC)

typedef struct __attribute__((packed, aligned(16))) {
    UINT64 parameter;
    UINT32 status;
    UINT32 control;
} XhciTrb;

typedef struct __attribute__((packed, aligned(64))) {
    UINT64 ring_base;
    UINT32 ring_size;
    UINT32 reserved;
} XhciErstEntry;

typedef struct {
    UINT8 active;
    UINT8 endpoint_id;
    UINT8 ep_addr;
    UINT8 interface_number;
    UINT16 max_packet;
    UINT8 max_burst;
    UINT8 interval;
    UINT8 pending;
    UINT8 cycle;
    UINT8 ring_index;
    UINT8 report[64] __attribute__((aligned(64)));
    XhciTrb ring[XHCI_RING_SIZE] __attribute__((aligned(1024)));
} XhciInputEndpoint;

typedef struct {
    UINT8  active;
    UINT8  endpoint_id;
    UINT8  ep_addr;
    UINT16 max_packet;
    UINT8  max_burst;
    UINT8  cycle;
    UINT8  ring_index;
    XhciTrb ring[XHCI_RING_SIZE] __attribute__((aligned(1024)));
} XhciBulkEndpoint;

typedef struct XhciController XhciController;

typedef struct {
    XhciController *ctrl;
    UINT8 active;
    UINT8 slot_id;
    UINT8 root_port;
    UINT8 speed;
    UINT8 context_size;
    UINT32 route_string;
    UINT8 hub_depth;
    UINT8 tt_hub_slot;
    UINT8 tt_port;
    UINT8 config_value;
    UINT8 is_hub;
    UINT8 hub_ports;
    UINT8 mtt;
    UINT8 ttt;

    XhciTrb ep0_ring[XHCI_RING_SIZE] __attribute__((aligned(1024)));
    UINT8 ep0_cycle;
    UINT8 ep0_index;
    UINT8 data[XHCI_DATA_SIZE] __attribute__((aligned(1024)));
    UINT32 input_context[33 * 16] __attribute__((aligned(4096)));
    UINT32 device_context[32 * 16] __attribute__((aligned(2048)));

    XhciInputEndpoint keyboard;
    XhciInputEndpoint mouse;

    UINT8 msc_present;
    UINT8 msc_interface;
    XhciBulkEndpoint bulk_in;
    XhciBulkEndpoint bulk_out;
} XhciDevice;

struct XhciController {
    UINT64 dcbaa[256] __attribute__((aligned(4096)));
    XhciTrb command_ring[XHCI_RING_SIZE] __attribute__((aligned(1024)));
    XhciTrb event_ring[XHCI_EVENT_SIZE] __attribute__((aligned(2048)));
    XhciErstEntry erst[1] __attribute__((aligned(64)));

    int active;
    volatile int sync_busy;
    UINT8 pci_bus;
    UINT8 pci_dev;
    UINT8 pci_func;
    volatile UINT8 *mmio;
    UINT32 op_offset;
    UINT32 doorbell_offset;
    UINT32 runtime_offset;
    UINT32 max_ports;
    UINT32 max_slots;
    UINT32 context_dwords;
    UINT32 event_index;
    UINT8 event_cycle;
    UINT8 command_cycle;
    UINT8 command_index;

    XhciDevice devices[XHCI_SLOTS_PER_CTRL] __attribute__((aligned(64)));
};

typedef struct {
    XhciDevice *dev;
    XHCI_MSC_INFO info;
    UINT32 native_sector_size;
    UINT32 tag_seq;
} XhciMscDevice;

typedef struct __attribute__((packed)) {
    UINT32 dCBWSignature;
    UINT32 dCBWTag;
    UINT32 dCBWDataTransferLength;
    UINT8  bmCBWFlags;
    UINT8  bCBWLUN;
    UINT8  bCBWCBLength;
    UINT8  CBWCB[16];
} UsbMscCbw;

typedef struct __attribute__((packed)) {
    UINT32 dCSWSignature;
    UINT32 dCSWTag;
    UINT32 dCSWDataResidue;
    UINT8  bCSWStatus;
} UsbMscCsw;

static XhciController *g_ctrls[XHCI_MAX_CTRLS] = {0};
static int g_ctrl_count = 0;

static XhciMscDevice g_msc_devices[XHCI_MAX_MSC_DEVICES];
static int g_msc_count = 0;
static UINT8 g_msc_dma[65536] __attribute__((aligned(65536)));

static UINT8 g_keyboard_reports[XHCI_KEYBOARD_REPORT_QUEUE_SIZE][8];
static UINT8 g_mouse_report[4];
static volatile UINT8 g_keyboard_report_read;
static volatile UINT8 g_keyboard_report_write;
static volatile UINT8 g_mouse_ready;
static UINT8 g_mouse_report_length;

static inline UINT32 ctrl_read32(XhciController *c, UINT32 offset) {
    return *(volatile UINT32 *)(c->mmio + offset);
}

static inline void ctrl_write32(XhciController *c, UINT32 offset, UINT32 value) {
    *(volatile UINT32 *)(c->mmio + offset) = value;
}

static inline void ctrl_write64(XhciController *c, UINT32 offset, UINT64 value) {
    ctrl_write32(c, offset, (UINT32)value);
    ctrl_write32(c, offset + 4, (UINT32)(value >> 32));
}

static inline void pci_out32(UINT16 port, UINT32 value) {
    __asm__ volatile("outl %0, %1" : : "a"(value), "Nd"(port));
}

static inline UINT32 pci_in32(UINT16 port) {
    UINT32 value;
    __asm__ volatile("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void xhci_outb(UINT16 port, UINT8 val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline UINT8 xhci_inb(UINT16 port) {
    UINT8 ret;
    __asm__ volatile("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static void xhci_delay_1ms(void) {
    const UINT16 count = 1193;
    UINT8 g = xhci_inb(0x61);
    if (g == 0xFF) {
        for (volatile UINT32 i = 0; i < 200000; i++) __asm__ volatile("pause");
        return;
    }
    xhci_outb(0x61, (UINT8)((g & 0xFC) | 0x01));
    xhci_outb(0x43, 0xB0);
    xhci_outb(0x42, (UINT8)(count & 0xFF));
    xhci_outb(0x42, (UINT8)(count >> 8));
    UINT8 g2 = (UINT8)(xhci_inb(0x61) & 0xFE);
    xhci_outb(0x61, g2);
    xhci_outb(0x61, (UINT8)(g2 | 0x01));

    UINT32 guard = 0;
    while (!(xhci_inb(0x61) & 0x20)) {
        if (++guard > 5000000U) break;
        __asm__ volatile("pause");
    }
    xhci_outb(0x61, g);
}

static void xhci_delay_ms(UINT32 ms) {
    for (UINT32 i = 0; i < ms; i++) xhci_delay_1ms();
}

static UINT32 pci_bdf_read32(UINT8 bus, UINT8 dev, UINT8 func, UINT8 offset) {
    UINT32 address = (1U << 31) | ((UINT32)bus << 16) |
                     ((UINT32)(dev & 0x1F) << 11) |
                     ((UINT32)(func & 7) << 8) | (offset & 0xFC);
    pci_out32(0xCF8, address);
    return pci_in32(0xCFC);
}

static void pci_bdf_write32(UINT8 bus, UINT8 dev, UINT8 func, UINT8 offset, UINT32 value) {
    UINT32 address = (1U << 31) | ((UINT32)bus << 16) |
                     ((UINT32)(dev & 0x1F) << 11) |
                     ((UINT32)(func & 7) << 8) | (offset & 0xFC);
    pci_out32(0xCF8, address);
    pci_out32(0xCFC, value);
}

static void xhci_takeover_bios(XhciController *c, UINT32 hccparams1) {
    UINT32 ext = (hccparams1 >> 16) * 4;
    for (UINT32 step = 0; ext && ext < 0x10000 && step < 64; step++) {
        UINT32 cap = ctrl_read32(c, ext);
        UINT32 cap_id = cap & 0xFF;
        UINT32 next = (cap >> 8) & 0xFF;

        if (cap_id == 1) {
            if (cap & (1U << 16)) {
                ctrl_write32(c, ext, cap | (1U << 24));
                for (UINT32 ms = 0; ms < 1000; ms++) {
                    UINT32 cur = ctrl_read32(c, ext);
                    if (!(cur & (1U << 16)) && (cur & (1U << 24))) break;
                    xhci_delay_1ms();
                }
            }
            UINT32 ctl = ctrl_read32(c, ext + 4);
            ctl &= ~((1U << 0) | (1U << 4) | (1U << 13) | (1U << 14) | (1U << 15));
            ctl |= 0xE0000000U;
            ctrl_write32(c, ext + 4, ctl);
        }
        if (!next) break;
        ext += next * 4;
    }
}

static void ehci_takeover_bios(UINT8 bus, UINT8 dev, UINT8 func) {
    UINT32 bar0_low = pci_bdf_read32(bus, dev, func, 0x10);
    if (!bar0_low || (bar0_low & 1U)) return;
    UINT64 bar0 = (UINT64)(bar0_low & 0xFFFFFFF0U);
    if ((bar0_low & 0x6U) == 0x4U) {
        bar0 |= ((UINT64)pci_bdf_read32(bus, dev, func, 0x14) << 32);
    }
    if (!bar0 || !vmm_map_mmio_range(bar0, 0x2000)) return;

    UINT32 cmd = pci_bdf_read32(bus, dev, func, 0x04);
    pci_bdf_write32(bus, dev, func, 0x04, (cmd & 0xFFFFU) | (1U << 1) | (1U << 2) | (1U << 10));

    UINT32 hccparams = *(volatile UINT32 *)(UINTN)(bar0 + 0x08);
    UINT32 eecp = (hccparams >> 8) & 0xFFU;
    if (eecp >= 0x40) {
        UINT32 legsup = pci_bdf_read32(bus, dev, func, (UINT8)eecp);
        if ((legsup & 0xFFU) == 1U && (legsup & (1U << 16))) {
            pci_bdf_write32(bus, dev, func, (UINT8)eecp, legsup | (1U << 24));
            for (UINT32 ms = 0; ms < 500; ms++) {
                if (!(pci_bdf_read32(bus, dev, func, (UINT8)eecp) & (1U << 16))) break;
                xhci_delay_1ms();
            }
        }
        pci_bdf_write32(bus, dev, func, (UINT8)(eecp + 4), 0x00000000U);
    }
}

static void event_ring_advance(XhciController *c) {
    c->event_index++;
    if (c->event_index == XHCI_EVENT_SIZE) {
        c->event_index = 0;
        c->event_cycle ^= 1;
    }
    UINT64 erdp = (UINT64)(UINTN)&c->event_ring[c->event_index];
    ctrl_write64(c, c->runtime_offset + 0x38, erdp | (1U << 3));
}

static int event_ring_pop(XhciController *c, XhciTrb *out) {
    XhciTrb *event = &c->event_ring[c->event_index];
    __asm__ volatile("lfence" ::: "memory");
    if ((event->control & TRB_CYCLE) != c->event_cycle) return 0;
    __asm__ volatile("lfence" ::: "memory");
    *out = *event;
    event_ring_advance(c);
    return 1;
}

static void ring_link(XhciTrb *ring, UINT8 cycle) {
    XhciTrb *link = &ring[XHCI_RING_SIZE - 1];
    link->parameter = (UINT64)(UINTN)ring;
    link->status = 0;
    link->control = TRB_TYPE(6) | TRB_TC | (cycle ? TRB_CYCLE : 0);
}

static int command_submit(XhciController *c, XhciTrb *command, XhciTrb *completion) {
    c->sync_busy++;
    XhciTrb *slot = &c->command_ring[c->command_index];
    *slot = *command;
    slot->control = (slot->control & ~TRB_CYCLE) | (c->command_cycle ? TRB_CYCLE : 0);
    __asm__ volatile("sfence" ::: "memory");

    c->command_index++;
    if (c->command_index == XHCI_RING_SIZE - 1) {
        ring_link(c->command_ring, c->command_cycle);
        c->command_cycle ^= 1;
        c->command_index = 0;
    }
    ctrl_write32(c, c->doorbell_offset, 0);

    for (UINT32 ms = 0; ms < 2000; ms++) {
        for (UINT32 fast = 0; fast < 2000; fast++) {
            XhciTrb event;
            if (event_ring_pop(c, &event)) {
                UINT32 type = (event.control >> 10) & 0x3F;
                if (type == 33) {
                    if (completion) *completion = event;
                    c->sync_busy--;
                    return ((event.status >> 24) & 0xFF) == 1;
                }
            }
            __asm__ volatile("pause");
        }
        xhci_delay_1ms();
    }
    c->sync_busy--;
    return 0;
}

static UINT32 *input_context_slot(XhciDevice *device, UINT32 context_id) {
    return device->input_context + context_id * device->context_size;
}

static UINT32 *device_context_slot(XhciDevice *device, UINT32 context_id) {
    return device->device_context + context_id * device->context_size;
}

static int control_transfer(XhciDevice *device, UINT8 request_type, UINT8 request,
                            UINT16 value, UINT16 index, UINT16 length) {
    XhciController *c = device->ctrl;
    XhciTrb *ring = device->ep0_ring;
    UINT8 cycle = device->ep0_cycle;
    UINT8 *data = device->data;

    c->sync_busy++;

    if (device->ep0_index + 3 >= XHCI_RING_SIZE - 1) {
        while (device->ep0_index < XHCI_RING_SIZE - 1) {
            XhciTrb *nop = &ring[device->ep0_index++];
            nop->parameter = 0;
            nop->status = 0;
            nop->control = TRB_TYPE(23) | (cycle ? TRB_CYCLE : 0);
        }
        ring_link(ring, cycle);
        cycle ^= 1;
        device->ep0_index = 0;
        device->ep0_cycle = cycle;
    }

    UINT32 setup0 = request_type | ((UINT32)request << 8) | ((UINT32)value << 16);
    UINT32 setup1 = index | ((UINT32)length << 16);
    UINT32 trt = (length == 0) ? 0U : ((request_type & 0x80) ? 3U : 2U);

    XhciTrb *setup = &ring[device->ep0_index++];
    setup->parameter = (UINT64)setup0 | ((UINT64)setup1 << 32);
    setup->status = 8;
    setup->control = TRB_TYPE(2) | TRB_IDT | (trt << 16) | (cycle ? TRB_CYCLE : 0);

    if (length) {
        XhciTrb *data_trb = &ring[device->ep0_index++];
        data_trb->parameter = (UINT64)(UINTN)data;
        data_trb->status = length;
        data_trb->control = TRB_TYPE(3) | ((request_type & 0x80) ? (1U << 16) : 0) |
                            (cycle ? TRB_CYCLE : 0);
    }

    XhciTrb *status = &ring[device->ep0_index++];
    status->parameter = 0;
    status->status = 0;
    UINT32 status_dir = (length && (request_type & 0x80)) ? 0 : (1U << 16);
    status->control = TRB_TYPE(4) | TRB_IOC | status_dir | (cycle ? TRB_CYCLE : 0);

    device->ep0_cycle = cycle;
    __asm__ volatile("sfence" ::: "memory");
    ctrl_write32(c, c->doorbell_offset + device->slot_id * 4, 1);

    for (UINT32 ms = 0; ms < 2000; ms++) {
        for (UINT32 fast = 0; fast < 2000; fast++) {
            XhciTrb event;
            if (!event_ring_pop(c, &event)) {
                __asm__ volatile("pause");
                continue;
            }
            if (((event.control >> 10) & 0x3F) != 32 ||
                ((event.control >> 24) & 0xFF) != device->slot_id ||
                ((event.control >> 16) & 0x1F) != 1) continue;
            UINT8 cc = (UINT8)(event.status >> 24);
            c->sync_busy--;
            return (cc == 1 || cc == 13);
        }
        xhci_delay_1ms();
    }
    c->sync_busy--;
    return 0;
}

static UINT8 usb_to_xhci_interval(UINT8 speed, UINT8 b_interval) {
    if (speed >= 3) {
        if (b_interval == 0) return 3;
        UINT8 v = b_interval - 1;
        return (v > 15) ? 15 : v;
    }
    UINT32 us = (b_interval > 0 ? (UINT32)b_interval : 10U) * 8U;
    UINT8 exp = 3;
    while (exp < 11 && (1U << exp) < us) exp++;
    return exp;
}

static void endpoint_find(XhciDevice *device, const UINT8 *descriptor, UINT16 total_length) {
    UINT8 current_class = 0, current_subclass = 0, current_protocol = 0, current_interface = 0;

    UINT8 sel_kb_if = 0xFF, sel_ms_if = 0xFF;
    UINT8 sel_kb_ep = 0, sel_ms_ep = 0;
    UINT8 sel_kb_addr = 0, sel_ms_addr = 0;
    UINT16 sel_kb_pkt = 0, sel_ms_pkt = 0;
    UINT8 sel_kb_burst = 0, sel_ms_burst = 0;
    UINT8 sel_kb_iv = 10, sel_ms_iv = 10;

    UINT8 msc_if = 0xFF, msc_in_ep = 0, msc_out_ep = 0;
    UINT16 msc_in_pkt = 512, msc_out_pkt = 512;
    UINT8 msc_in_burst = 0, msc_out_burst = 0;

    int last_ep_role = 0;

    for (UINT16 pos = 0; pos + 2 <= total_length;) {
        UINT8 length = descriptor[pos];
        UINT8 type = descriptor[pos + 1];
        if (length < 2 || pos + length > total_length) break;

        if (type == 4 && length >= 9) {
            current_interface = descriptor[pos + 2];
            current_class = descriptor[pos + 5];
            current_subclass = descriptor[pos + 6];
            current_protocol = descriptor[pos + 7];
            last_ep_role = 0;
        } else if (type == 5 && length >= 7) {
            UINT8 endpoint_addr = descriptor[pos + 2];
            UINT8 attr = descriptor[pos + 3];
            UINT16 packet = (UINT16)descriptor[pos + 4] | ((UINT16)descriptor[pos + 5] << 8);
            UINT8 interval = descriptor[pos + 6];
            UINT8 ep_num = endpoint_addr & 0x0F;
            last_ep_role = 0;

            if (current_class == 3 && (endpoint_addr & 0x80) && (attr & 0x03) == 0x03) {
                if (current_protocol == 1 && sel_kb_if == 0xFF) {
                    sel_kb_if = current_interface;
                    sel_kb_ep = ep_num;
                    sel_kb_addr = endpoint_addr;
                    sel_kb_pkt = packet & 0x7FF;
                    sel_kb_iv = interval;
                    last_ep_role = 1;
                } else if (current_protocol == 2 && sel_ms_if == 0xFF) {
                    sel_ms_if = current_interface;
                    sel_ms_ep = ep_num;
                    sel_ms_addr = endpoint_addr;
                    sel_ms_pkt = packet & 0x7FF;
                    sel_ms_iv = interval;
                    last_ep_role = 2;
                }
            } else if (current_class == 0x08 && current_subclass == 0x06 &&
                       current_protocol == 0x50 && (attr & 0x03) == 0x02) {
                if ((endpoint_addr & 0x80) && msc_in_ep == 0) {
                    msc_if = current_interface;
                    msc_in_ep = endpoint_addr;
                    msc_in_pkt = packet & 0x7FF;
                    last_ep_role = 3;
                } else if (!(endpoint_addr & 0x80) && msc_out_ep == 0) {
                    msc_if = current_interface;
                    msc_out_ep = endpoint_addr;
                    msc_out_pkt = packet & 0x7FF;
                    last_ep_role = 4;
                }
            }
        } else if (type == 0x30 && length >= 6) {
            UINT8 burst = descriptor[pos + 2];
            if (last_ep_role == 1) sel_kb_burst = burst;
            else if (last_ep_role == 2) sel_ms_burst = burst;
            else if (last_ep_role == 3) msc_in_burst = burst;
            else if (last_ep_role == 4) msc_out_burst = burst;
            last_ep_role = 0;
        }
        pos += length;
    }

    if (sel_kb_if != 0xFF) {
        device->keyboard.active = 1;
        device->keyboard.endpoint_id = sel_kb_ep * 2 + 1;
        device->keyboard.ep_addr = sel_kb_addr;
        device->keyboard.interface_number = sel_kb_if;
        device->keyboard.max_packet = (sel_kb_pkt > 0 && sel_kb_pkt <= 64) ? sel_kb_pkt : 8;
        device->keyboard.max_burst = sel_kb_burst;
        device->keyboard.interval = usb_to_xhci_interval(device->speed, sel_kb_iv);
        device->keyboard.cycle = 1;
        ring_link(device->keyboard.ring, device->keyboard.cycle);
    }
    if (sel_ms_if != 0xFF) {
        device->mouse.active = 1;
        device->mouse.endpoint_id = sel_ms_ep * 2 + 1;
        device->mouse.ep_addr = sel_ms_addr;
        device->mouse.interface_number = sel_ms_if;
        device->mouse.max_packet = (sel_ms_pkt > 0 && sel_ms_pkt <= 64) ? sel_ms_pkt : 8;
        device->mouse.max_burst = sel_ms_burst;
        device->mouse.interval = usb_to_xhci_interval(device->speed, sel_ms_iv);
        device->mouse.cycle = 1;
        ring_link(device->mouse.ring, device->mouse.cycle);
    }
    if (msc_if != 0xFF && msc_in_ep && msc_out_ep) {
        device->msc_present = 1;
        device->msc_interface = msc_if;

        device->bulk_in.active = 1;
        device->bulk_in.ep_addr = msc_in_ep;
        device->bulk_in.endpoint_id = (msc_in_ep & 0x0F) * 2 + 1;
        device->bulk_in.max_packet = msc_in_pkt ? msc_in_pkt : ((device->speed >= 4) ? 1024 : 512);
        device->bulk_in.max_burst = msc_in_burst;
        device->bulk_in.cycle = 1;
        ring_link(device->bulk_in.ring, device->bulk_in.cycle);

        device->bulk_out.active = 1;
        device->bulk_out.ep_addr = msc_out_ep;
        device->bulk_out.endpoint_id = (msc_out_ep & 0x0F) * 2;
        device->bulk_out.max_packet = msc_out_pkt ? msc_out_pkt : ((device->speed >= 4) ? 1024 : 512);
        device->bulk_out.max_burst = msc_out_burst;
        device->bulk_out.cycle = 1;
        ring_link(device->bulk_out.ring, device->bulk_out.cycle);
    }
}

static void set_ep_context(XhciDevice *device, UINT8 endpoint_id, UINT8 endpoint_type,
                           UINT16 max_packet, UINT8 max_burst, UINT8 interval,
                           UINT16 avg_trb_len, XhciTrb *ring) {
    UINT32 *context = input_context_slot(device, endpoint_id + 1);
    context[0] = ((UINT32)interval << 16);
    context[1] = (3U << 1) | ((UINT32)endpoint_type << 3) |
                 ((UINT32)max_burst << 8) | ((UINT32)max_packet << 16);
    context[2] = (UINT32)(UINTN)ring | 1U;
    context[3] = (UINT32)((UINT64)(UINTN)ring >> 32);
    context[4] = avg_trb_len;
    if (endpoint_type == 7 || endpoint_type == 3) {
        UINT32 esit = (UINT32)max_packet * ((UINT32)max_burst + 1U);
        context[4] |= ((esit & 0xFFFFU) << 16);
    }
}

static int configure_device_endpoints(XhciDevice *device) {
    __builtin_memset(device->input_context, 0, sizeof(device->input_context));
    UINT32 *control = input_context_slot(device, 0);
    UINT32 *slot = input_context_slot(device, 1);
    UINT32 *cur_slot = device_context_slot(device, 0);

    for (int i = 0; i < 8; i++) slot[i] = cur_slot[i];

    UINT32 add_flags = 1U;
    UINT8 max_context = 1;

    if (device->keyboard.active) {
        add_flags |= 1U << device->keyboard.endpoint_id;
        if (device->keyboard.endpoint_id > max_context) max_context = device->keyboard.endpoint_id;
        set_ep_context(device, device->keyboard.endpoint_id, 7,
                       device->keyboard.max_packet, device->keyboard.max_burst,
                       device->keyboard.interval, device->keyboard.max_packet,
                       device->keyboard.ring);
    }
    if (device->mouse.active) {
        add_flags |= 1U << device->mouse.endpoint_id;
        if (device->mouse.endpoint_id > max_context) max_context = device->mouse.endpoint_id;
        set_ep_context(device, device->mouse.endpoint_id, 7,
                       device->mouse.max_packet, device->mouse.max_burst,
                       device->mouse.interval, device->mouse.max_packet,
                       device->mouse.ring);
    }
    if (device->msc_present) {
        add_flags |= (1U << device->bulk_in.endpoint_id) | (1U << device->bulk_out.endpoint_id);
        if (device->bulk_in.endpoint_id > max_context) max_context = device->bulk_in.endpoint_id;
        if (device->bulk_out.endpoint_id > max_context) max_context = device->bulk_out.endpoint_id;
        set_ep_context(device, device->bulk_in.endpoint_id, 6,
                       device->bulk_in.max_packet, device->bulk_in.max_burst,
                       0, 4096, device->bulk_in.ring);
        set_ep_context(device, device->bulk_out.endpoint_id, 2,
                       device->bulk_out.max_packet, device->bulk_out.max_burst,
                       0, 4096, device->bulk_out.ring);
    }

    if (device->is_hub) {
        slot[0] |= (1U << 26);
        if (device->mtt && device->speed == 3) slot[0] |= (1U << 25);
        slot[1] = (slot[1] & 0x00FFFFFFU) | ((UINT32)device->hub_ports << 24);
        if (device->speed == 3) {
            slot[2] = (slot[2] & ~(3U << 16)) | ((UINT32)(device->ttt & 3U) << 16);
        }
    }

    if (max_context <= 1 && !device->is_hub) return 1;

    control[0] = 0;
    control[1] = add_flags;
    slot[0] = (slot[0] & ~(0x1FU << 27)) | ((UINT32)max_context << 27);

    XhciTrb command = {0};
    command.parameter = (UINT64)(UINTN)device->input_context;
    command.control = TRB_TYPE(12) | TRB_SLOT(device->slot_id);
    return command_submit(device->ctrl, &command, 0);
}

static int reset_endpoint_and_clear_halt(XhciDevice *device, UINT8 ep_id, UINT8 ep_addr,
                                         XhciTrb *ring, UINT8 *cycle, UINT8 *ring_idx) {
    XhciController *c = device->ctrl;
    XhciTrb cmd = {0};

    UINT32 *ep_ctx = device_context_slot(device, ep_id);
    UINT8 ep_state = (UINT8)(ep_ctx[0] & 0x07U);

    if (ep_state == 2U) {
        cmd.control = TRB_TYPE(14) | TRB_EP(ep_id) | TRB_SLOT(device->slot_id);
        (void)command_submit(c, &cmd, 0);
    } else if (ep_state == 1U) {
        cmd.control = TRB_TYPE(15) | TRB_EP(ep_id) | TRB_SLOT(device->slot_id);
        (void)command_submit(c, &cmd, 0);
    }

    (void)control_transfer(device, 0x02, 1, 0, ep_addr, 0);

    __builtin_memset(ring, 0, sizeof(XhciTrb) * XHCI_RING_SIZE);
    *cycle = 1;
    *ring_idx = 0;
    ring_link(ring, *cycle);

    cmd = (XhciTrb){0};
    cmd.parameter = (UINT64)(UINTN)ring | (*cycle ? 1U : 0U);
    cmd.control = TRB_TYPE(16) | TRB_EP(ep_id) | TRB_SLOT(device->slot_id);
    return command_submit(c, &cmd, 0);
}

static int bulk_transfer(XhciDevice *device, XhciBulkEndpoint *ep, void *buf, UINT32 length,
                         UINT32 *actual_len) {
    XhciController *c = device->ctrl;
    if (!ep->active || length > 65536U) return 0;

    c->sync_busy++;

    UINT32 num_trbs = (length == 0) ? 1U : ((length + 4095U) / 4096U);
    UINT8 *p = (UINT8 *)buf;
    UINT32 rem_bytes = length;

    for (UINT32 t = 0; t < num_trbs; t++) {
        UINT32 chunk = (rem_bytes > 4096U) ? 4096U : rem_bytes;
        int is_last = (t == num_trbs - 1U);

        XhciTrb *trb = &ep->ring[ep->ring_index++];
        trb->parameter = (UINT64)(UINTN)p;
        trb->status = chunk;
        trb->control = TRB_TYPE(1) |
                       (is_last ? TRB_IOC : TRB_CHAIN) |
                       ((ep->ep_addr & 0x80) ? TRB_ISP : 0) |
                       (ep->cycle ? TRB_CYCLE : 0);

        if (ep->ring_index == XHCI_RING_SIZE - 1) {
            XhciTrb *link = &ep->ring[XHCI_RING_SIZE - 1];
            link->parameter = (UINT64)(UINTN)ep->ring;
            link->status = 0;
            link->control = TRB_TYPE(6) | TRB_TC |
                            (is_last ? 0U : TRB_CHAIN) |
                            (ep->cycle ? TRB_CYCLE : 0);
            ep->cycle ^= 1;
            ep->ring_index = 0;
        }

        p += chunk;
        rem_bytes -= chunk;
    }

    __asm__ volatile("sfence" ::: "memory");
    ctrl_write32(c, c->doorbell_offset + device->slot_id * 4, ep->endpoint_id);

    for (UINT32 ms = 0; ms < 15000; ms++) {
        for (UINT32 fast = 0; fast < 5000; fast++) {
            XhciTrb event;
            if (!event_ring_pop(c, &event)) {
                __asm__ volatile("pause");
                continue;
            }
            UINT32 type = (event.control >> 10) & 0x3F;
            if (type != 32 ||
                ((event.control >> 24) & 0xFF) != device->slot_id ||
                ((event.control >> 16) & 0x1F) != ep->endpoint_id) {
                continue;
            }
            UINT8 cc = (UINT8)(event.status >> 24);
            UINT32 rem = event.status & 0xFFFFFFU;
            if (actual_len) *actual_len = (length >= rem) ? (length - rem) : 0;

            if (cc == 1 || cc == 13) {
                c->sync_busy--;
                return 1;
            }
            g_xhci_last_err = 100 + cc;
            klog("[-] xHCI bulk error cc=");
            klog_dec(cc);
            klog(" ep=");
            klog_dec(ep->endpoint_id);
            klog("\n");
            if (cc == 6) {
                reset_endpoint_and_clear_halt(device, ep->endpoint_id, ep->ep_addr,
                                              ep->ring, &ep->cycle, &ep->ring_index);
            }
            c->sync_busy--;
            return 0;
        }
        xhci_delay_1ms();
    }
    g_xhci_last_err = 199;
    klog("[-] xHCI bulk timeout ep=");
    klog_dec(ep->endpoint_id);
    klog("\n");
    c->sync_busy--;
    return 0;
}

static void xhci_msc_reset_recovery(XhciDevice *dev) {
    (void)control_transfer(dev, 0x21, 0xFF, 0, dev->msc_interface, 0);
    (void)reset_endpoint_and_clear_halt(dev, dev->bulk_in.endpoint_id, dev->bulk_in.ep_addr,
                                        dev->bulk_in.ring, &dev->bulk_in.cycle, &dev->bulk_in.ring_index);
    (void)reset_endpoint_and_clear_halt(dev, dev->bulk_out.endpoint_id, dev->bulk_out.ep_addr,
                                        dev->bulk_out.ring, &dev->bulk_out.cycle, &dev->bulk_out.ring_index);
}

static int msc_scsi_cmd(XhciMscDevice *msc, const UINT8 *cdb, UINT8 cdb_len,
                        void *data_buf, UINT32 data_len, int dir_in) {
    XhciDevice *dev = msc->dev;
    if (!dev || !dev->active || !dev->msc_present || data_len > 65536U) return 0;

    static UsbMscCbw cbw __attribute__((aligned(64)));
    static UsbMscCsw csw __attribute__((aligned(64)));

    __builtin_memset(&cbw, 0, sizeof(cbw));
    cbw.dCBWSignature = 0x43425355U;
    cbw.dCBWTag = ++msc->tag_seq;
    cbw.dCBWDataTransferLength = data_len;
    cbw.bmCBWFlags = dir_in ? 0x80 : 0x00;
    cbw.bCBWLUN = 0;
    cbw.bCBWCBLength = cdb_len;
    for (UINT8 i = 0; i < cdb_len && i < 16; i++) cbw.CBWCB[i] = cdb[i];

    if (!bulk_transfer(dev, &dev->bulk_out, &cbw, sizeof(cbw), NULL)) {
        if (!g_xhci_last_err) g_xhci_last_err = 190;
        klog("[-] xHCI-MSC: CBW bulk_out fehlgeschlagen\n");
        xhci_msc_reset_recovery(dev);
        return 0;
    }

    if (data_len > 0 && data_buf) {
        if (!dir_in) __builtin_memcpy(g_msc_dma, data_buf, data_len);
        XhciBulkEndpoint *ep = dir_in ? &dev->bulk_in : &dev->bulk_out;
        if (!bulk_transfer(dev, ep, g_msc_dma, data_len, NULL)) {
            if (!g_xhci_last_err) g_xhci_last_err = 191;
            klog("[-] xHCI-MSC: DATA bulk fehlgeschlagen\n");
            __builtin_memset(&csw, 0, sizeof(csw));
            (void)bulk_transfer(dev, &dev->bulk_in, &csw, sizeof(csw), NULL);
            xhci_msc_reset_recovery(dev);
            return 0;
        }
        if (dir_in) __builtin_memcpy(data_buf, g_msc_dma, data_len);
    }

    __builtin_memset(&csw, 0, sizeof(csw));
    if (!bulk_transfer(dev, &dev->bulk_in, &csw, sizeof(csw), NULL)) {
        if (!g_xhci_last_err) g_xhci_last_err = 192;
        klog("[-] xHCI-MSC: CSW bulk_in fehlgeschlagen\n");
        xhci_msc_reset_recovery(dev);
        return 0;
    }
    if (csw.dCSWSignature != 0x53425355U || csw.dCSWTag != cbw.dCBWTag) {
        g_xhci_last_err = 193;
        klog("[-] xHCI-MSC: CSW Signatur/Tag ungueltig\n");
        xhci_msc_reset_recovery(dev);
        return 0;
    }
    if (csw.bCSWStatus != 0) {
        g_xhci_last_err = 180 + csw.bCSWStatus;
        klog("[-] xHCI-MSC: CSW Status=");
        klog_dec(csw.bCSWStatus);
        klog("\n");
        if (csw.bCSWStatus >= 2) xhci_msc_reset_recovery(dev);
        return 0;
    }
    return 1;
}

static void register_msc_device(XhciDevice *dev) {
    if (g_msc_count >= XHCI_MAX_MSC_DEVICES) return;

    XhciMscDevice *msc = &g_msc_devices[g_msc_count];
    __builtin_memset(msc, 0, sizeof(*msc));
    msc->dev = dev;

    UINT8 cdb[16];
    UINT8 resp[64];

    __builtin_memset(cdb, 0, sizeof(cdb));
    __builtin_memset(resp, 0, sizeof(resp));
    cdb[0] = 0x12;
    cdb[4] = 36;
    if (msc_scsi_cmd(msc, cdb, 6, resp, 36, 1)) {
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
        const char *fallback = "USB Mass Storage";
        int p = 0;
        while (fallback[p]) { msc->info.model[p] = fallback[p]; p++; }
        msc->info.model[p] = '\0';
    }

    for (int retry = 0; retry < 5; retry++) {
        __builtin_memset(cdb, 0, sizeof(cdb));
        if (msc_scsi_cmd(msc, cdb, 6, NULL, 0, 1)) break;
        __builtin_memset(cdb, 0, sizeof(cdb));
        cdb[0] = 0x03;
        cdb[4] = 18;
        (void)msc_scsi_cmd(msc, cdb, 6, resp, 18, 1);
        xhci_delay_ms(20);
    }

    __builtin_memset(cdb, 0, sizeof(cdb));
    __builtin_memset(resp, 0, sizeof(resp));
    cdb[0] = 0x25;
    if (!msc_scsi_cmd(msc, cdb, 10, resp, 8, 1)) {
        return;
    }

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

    klog("[xHCI-MSC] USB-Laufwerk bereit: ");
    klog(msc->info.model);
    klog(" (Port=");
    klog_dec(msc->info.root_port);
    klog(", Sektoren=");
    klog_dec(msc->info.sector_count);
    klog(", BlkSz=");
    klog_dec(blk_sz);
    klog(")\n");

    g_msc_count++;
}

static int reset_root_port(XhciController *c, UINT32 port, UINT8 *out_speed) {
    UINT32 offset = c->op_offset + 0x400 + (port - 1) * 0x10;
    UINT32 status = ctrl_read32(c, offset);
    if (!(status & PORTSC_CCS)) return 0;

    if (!(status & PORTSC_PP)) {
        ctrl_write32(c, offset, (status & ~(PORTSC_PED | PORTSC_CHANGE_BITS)) | PORTSC_PP);
        xhci_delay_ms(20);
        status = ctrl_read32(c, offset);
    }

    UINT32 speed = (status >> 10) & 0x0F;
    if (!(status & PORTSC_PED)) {
        ctrl_write32(c, offset,
                     (status & ~(PORTSC_PED | PORTSC_CHANGE_BITS)) | PORTSC_PP | PORTSC_PR);
        int ok = 0;
        for (UINT32 ms = 0; ms < 200; ms++) {
            status = ctrl_read32(c, offset);
            if ((status & PORTSC_PRC) || (!(status & PORTSC_PR) && (status & PORTSC_PED))) {
                ok = 1;
                break;
            }
            xhci_delay_1ms();
        }
        if (!ok) return 0;
        ctrl_write32(c, offset, (status & ~PORTSC_PED) | PORTSC_PP | PORTSC_CHANGE_BITS);
        xhci_delay_ms(20);
        status = ctrl_read32(c, offset);
        speed = (status >> 10) & 0x0F;
    }

    if (!(status & PORTSC_PED)) return 0;
    if (out_speed) *out_speed = (UINT8)speed;
    return 1;
}

static UINT16 default_mps_for_speed(UINT8 speed) {
    if (speed >= 4) return 512;
    if (speed == 3) return 64;
    return 8;
}

static int enumerate_usb_device(XhciController *c, UINT8 root_port, UINT8 speed,
                                UINT32 route_string, UINT8 hub_depth,
                                UINT8 tt_hub_slot, UINT8 tt_port) {
    XhciTrb command = {0}, completion;
    command.control = TRB_TYPE(9);
    if (!command_submit(c, &command, &completion)) return 0;

    UINT8 slot_id = (UINT8)(completion.control >> 24);
    if (!slot_id || slot_id > XHCI_SLOTS_PER_CTRL) return 0;

    XhciDevice *device = &c->devices[slot_id - 1];
    __builtin_memset(device, 0, sizeof(*device));
    device->ctrl = c;
    device->slot_id = slot_id;
    device->root_port = root_port;
    device->speed = speed;
    device->context_size = (UINT8)c->context_dwords;
    device->route_string = route_string;
    device->hub_depth = hub_depth;
    device->tt_hub_slot = tt_hub_slot;
    device->tt_port = tt_port;

    ring_link(device->ep0_ring, 1);
    device->ep0_cycle = 1;
    c->dcbaa[slot_id] = (UINT64)(UINTN)device->device_context;

    UINT32 *control = input_context_slot(device, 0);
    UINT32 *slot = input_context_slot(device, 1);
    UINT32 *ep0 = input_context_slot(device, 2);

    control[1] = (1U << 0) | (1U << 1);
    UINT16 max_packet = default_mps_for_speed(speed);
    slot[0] = (route_string & 0xFFFFFU) | ((UINT32)speed << 20) | (1U << 27);
    slot[1] = ((UINT32)root_port << 16);
    if (tt_hub_slot && speed < 3) {
        slot[2] = (UINT32)tt_hub_slot | ((UINT32)tt_port << 8);
    }

    ep0[1] = (3U << 1) | (4U << 3) | ((UINT32)max_packet << 16);
    ep0[2] = (UINT32)(UINTN)device->ep0_ring | 1U;
    ep0[3] = (UINT32)((UINT64)(UINTN)device->ep0_ring >> 32);
    ep0[4] = 8;

    command = (XhciTrb){0};
    command.parameter = (UINT64)(UINTN)device->input_context;
    command.control = TRB_TYPE(11) | TRB_SLOT(slot_id);
    if (!command_submit(c, &command, 0)) goto fail;
    xhci_delay_ms(5);

    UINT8 dev_class = 0;
    if (control_transfer(device, 0x80, 6, 0x0100, 0, 8)) {
        UINT16 real_mps = device->data[7];
        if (speed >= 4 && real_mps < 16) real_mps = (UINT16)(1U << real_mps);
        if (real_mps > 0 && real_mps != max_packet) {
            __builtin_memset(device->input_context, 0, sizeof(device->input_context));
            control[1] = (1U << 1);
            ep0[1] = (3U << 1) | (4U << 3) | ((UINT32)real_mps << 16);
            ep0[2] = (UINT32)(UINTN)device->ep0_ring | 1U;
            ep0[3] = (UINT32)((UINT64)(UINTN)device->ep0_ring >> 32);
            ep0[4] = 8;
            command = (XhciTrb){0};
            command.parameter = (UINT64)(UINTN)device->input_context;
            command.control = TRB_TYPE(13) | TRB_SLOT(slot_id);
            (void)command_submit(c, &command, 0);
        }
    }

    if (control_transfer(device, 0x80, 6, 0x0100, 0, 18)) {
        dev_class = device->data[4];
    }

    UINT8 cfg_val = 1;
    if (control_transfer(device, 0x80, 6, 0x0200, 0, 9)) {
        UINT16 config_length = (UINT16)device->data[2] | ((UINT16)device->data[3] << 8);
        cfg_val = device->data[5] ? device->data[5] : 1;
        if (config_length >= 9 && config_length <= XHCI_DATA_SIZE) {
            if (control_transfer(device, 0x80, 6, 0x0200, 0, config_length)) {
                endpoint_find(device, device->data, config_length);
            }
        }
    }
    device->config_value = cfg_val;

    if (dev_class == 0x09 && hub_depth < 3) {
        if (!control_transfer(device, 0x00, 9, cfg_val, 0, 0)) goto fail;
        if (speed >= 4) {
            (void)control_transfer(device, 0x20, 12, hub_depth, 0, 0);
        }
        if (control_transfer(device, 0xA0, 6, (speed >= 4) ? 0x2A00 : 0x2900, 0, 9)) {
            UINT8 nports = device->data[2];
            UINT16 hub_chars = (UINT16)device->data[3] | ((UINT16)device->data[4] << 8);
            if (nports > 15) nports = 15;
            device->is_hub = 1;
            device->hub_ports = nports;
            device->ttt = (UINT8)((hub_chars >> 5) & 0x03U);
            device->mtt = 0;

            if (configure_device_endpoints(device)) {
                device->active = 1;
                for (UINT8 hp = 1; hp <= nports; hp++) {
                    (void)control_transfer(device, 0x23, 3, 8, hp, 0);
                }
                xhci_delay_ms(50);

                for (UINT8 hp = 1; hp <= nports; hp++) {
                    if (!control_transfer(device, 0xA3, 0, 0, hp, 4)) continue;
                    if (!(device->data[0] & 0x01)) continue;

                    (void)control_transfer(device, 0x23, 3, 4, hp, 0);
                    xhci_delay_ms(20);
                    for (int w = 0; w < 20; w++) {
                        if (!control_transfer(device, 0xA3, 0, 0, hp, 4)) break;
                        if (!(device->data[0] & 0x10)) break;
                        xhci_delay_ms(5);
                    }
                    (void)control_transfer(device, 0x23, 1, 20, hp, 0);
                    xhci_delay_ms(10);

                    if (!control_transfer(device, 0xA3, 0, 0, hp, 4)) continue;
                    if (!(device->data[0] & 0x02)) continue;

                    UINT8 child_speed = 1;
                    if (device->data[1] & 0x02) child_speed = 2;
                    else if (device->data[1] & 0x04) child_speed = 3;
                    else if (speed >= 4) child_speed = 4;

                    UINT32 child_route = route_string | ((UINT32)(hp & 0x0FU) << (hub_depth * 4));
                    UINT8 next_tt_slot = (speed == 3) ? device->slot_id : tt_hub_slot;
                    UINT8 next_tt_port = (speed == 3) ? hp : tt_port;

                    enumerate_usb_device(c, root_port, child_speed, child_route,
                                         (UINT8)(hub_depth + 1), next_tt_slot, next_tt_port);
                }
                return 1;
            }
        }
        goto fail;
    }

    if (!device->keyboard.active && !device->mouse.active && !device->msc_present) goto fail;

    if (!control_transfer(device, 0x00, 9, cfg_val, 0, 0)) goto fail;

    if (device->keyboard.active) {
        (void)control_transfer(device, 0x21, 0x0B, 0, device->keyboard.interface_number, 0);
        (void)control_transfer(device, 0x21, 0x0A, 0, device->keyboard.interface_number, 0);
        klog("[xHCI-HID] USB Tastatur bereit (Port=");
        klog_dec(root_port);
        klog(", MPS=");
        klog_dec(device->keyboard.max_packet);
        klog(")\n");
    }
    if (device->mouse.active) {
        (void)control_transfer(device, 0x21, 0x0B, 0, device->mouse.interface_number, 0);
        (void)control_transfer(device, 0x21, 0x0A, 0, device->mouse.interface_number, 0);
        klog("[xHCI-HID] USB Maus bereit (Port=");
        klog_dec(root_port);
        klog(", MPS=");
        klog_dec(device->mouse.max_packet);
        klog(")\n");
    }

    if (!configure_device_endpoints(device)) goto fail;

    device->active = 1;

    if (device->msc_present) {
        register_msc_device(device);
    }
    return 1;

fail:
    command = (XhciTrb){0};
    command.control = TRB_TYPE(10) | TRB_SLOT(slot_id);
    (void)command_submit(c, &command, 0);
    c->dcbaa[slot_id] = 0;
    __builtin_memset(device, 0, sizeof(*device));
    return 0;
}

static int init_single_controller(UINT8 bus, UINT8 dev, UINT8 func, UINT64 bar0, XhciController *c) {
    if (!bar0) return 0;
    if (!vmm_map_mmio_range(bar0, 0x20000)) return 0;

    UINT32 cmd_sts = pci_bdf_read32(bus, dev, func, 0x04);
    pci_bdf_write32(bus, dev, func, 0x04, (cmd_sts & 0xFFFFU) | (1U << 1) | (1U << 2) | (1U << 10));

    __builtin_memset(c, 0, sizeof(*c));
    c->pci_bus = bus;
    c->pci_dev = dev;
    c->pci_func = func;
    c->mmio = (volatile UINT8 *)(UINTN)bar0;

    UINT32 cap_length = c->mmio[0];
    c->op_offset = cap_length;
    UINT32 hcsparams1 = ctrl_read32(c, 0x04);
    UINT32 hcsparams2 = ctrl_read32(c, 0x08);
    c->max_slots = hcsparams1 & 0xFFU;
    c->max_ports = (hcsparams1 >> 24) & 0xFFU;
    if (c->max_ports > 32) c->max_ports = 32;

    UINT32 hccparams1 = ctrl_read32(c, 0x10);
    c->context_dwords = (hccparams1 & (1U << 2)) ? 16 : 8;
    c->doorbell_offset = ctrl_read32(c, 0x14) & ~3U;
    c->runtime_offset = ctrl_read32(c, 0x18) & ~0x1FU;

    xhci_takeover_bios(c, hccparams1);

    for (UINT32 ms = 0; ms < 200; ms++) {
        if (!(ctrl_read32(c, c->op_offset + 0x04) & (1U << 11))) break;
        xhci_delay_1ms();
    }

    UINT32 usbcmd = ctrl_read32(c, c->op_offset + 0x00);
    ctrl_write32(c, c->op_offset + 0x00, usbcmd & ~1U);
    for (UINT32 ms = 0; ms < 200; ms++) {
        if (ctrl_read32(c, c->op_offset + 0x04) & 1U) break;
        xhci_delay_1ms();
    }

    ctrl_write32(c, c->op_offset + 0x00, (usbcmd & ~1U) | (1U << 1));
    for (UINT32 ms = 0; ms < 500; ms++) {
        UINT32 cmd = ctrl_read32(c, c->op_offset + 0x00);
        UINT32 sts = ctrl_read32(c, c->op_offset + 0x04);
        if (!(cmd & (1U << 1)) && !(sts & (1U << 11))) break;
        xhci_delay_1ms();
    }
    xhci_delay_ms(20);

    if (!(ctrl_read32(c, c->op_offset + 0x08) & 1U)) return 0;

    UINT32 max_sp = (((hcsparams2 >> 21) & 0x1FU) << 5) | ((hcsparams2 >> 27) & 0x1FU);
    if (max_sp > 0) {
        if (max_sp > 512) max_sp = 512;
        UINT64 *sp_array = (UINT64 *)pmm_alloc_frame();
        if (!sp_array) return 0;
        for (UINT32 s = 0; s < max_sp; s++) {
            void *pg = pmm_alloc_frame();
            if (!pg) return 0;
            sp_array[s] = (UINT64)(UINTN)pg;
        }
        c->dcbaa[0] = (UINT64)(UINTN)sp_array;
        klog("[xHCI] Scratchpad-Buffers angelegt: ");
        klog_dec(max_sp);
        klog("\n");
    }

    UINT32 slots_en = (c->max_slots < XHCI_SLOTS_PER_CTRL) ? c->max_slots : XHCI_SLOTS_PER_CTRL;
    ctrl_write32(c, c->op_offset + 0x38, slots_en);
    ctrl_write64(c, c->op_offset + 0x30, (UINT64)(UINTN)c->dcbaa);

    c->command_cycle = 1;
    c->command_index = 0;
    ring_link(c->command_ring, c->command_cycle);
    ctrl_write64(c, c->op_offset + 0x18, (UINT64)(UINTN)c->command_ring | 1U);

    c->event_index = 0;
    c->event_cycle = 1;
    c->erst[0].ring_base = (UINT64)(UINTN)c->event_ring;
    c->erst[0].ring_size = XHCI_EVENT_SIZE;
    ctrl_write32(c, c->runtime_offset + 0x28, 1);
    ctrl_write64(c, c->runtime_offset + 0x38, (UINT64)(UINTN)c->event_ring | (1U << 3));
    ctrl_write64(c, c->runtime_offset + 0x30, (UINT64)(UINTN)c->erst);

    ctrl_write32(c, c->op_offset + 0x04, 0x1CU);
    ctrl_write32(c, c->runtime_offset + 0x20, 1U);

    __asm__ volatile("sfence" ::: "memory");
    ctrl_write32(c, c->op_offset + 0x00, 1U);
    int running = 0;
    for (UINT32 ms = 0; ms < 200; ms++) {
        if (!(ctrl_read32(c, c->op_offset + 0x04) & 1U)) {
            running = 1;
            break;
        }
        xhci_delay_1ms();
    }
    if (!running) return 0;

    c->active = 1;
    xhci_delay_ms(50);

    for (UINT32 port = 1; port <= c->max_ports; port++) {
        UINT8 speed = 0;
        if (!reset_root_port(c, port, &speed)) continue;

        klog("[xHCI] Controller ");
        klog_dec(g_ctrl_count);
        klog(" Port ");
        klog_dec(port);
        klog(" verbunden (Speed=");
        klog_dec(speed);
        klog(")\n");

        enumerate_usb_device(c, (UINT8)port, speed, 0, 0, 0, 0);
    }

    return 1;
}

int xhci_init(const BootInfo *boot_info) {
    (void)boot_info;
    g_ctrl_count = 0;
    g_msc_count = 0;
    g_keyboard_report_read = 0;
    g_keyboard_report_write = 0;
    g_mouse_ready = 0;
    g_xhci_last_err = 0;
    __builtin_memset(g_ctrls, 0, sizeof(g_ctrls));
    __builtin_memset(g_msc_devices, 0, sizeof(g_msc_devices));

    for (UINT16 bus = 0; bus < 256; bus++) {
        for (UINT8 dev = 0; dev < 32; dev++) {
            for (UINT8 func = 0; func < 8; func++) {
                UINT32 ven_dev = pci_bdf_read32((UINT8)bus, dev, func, 0x00);
                if ((ven_dev & 0xFFFFU) == 0xFFFFU) {
                    if (func == 0) break;
                    continue;
                }
                UINT32 class_reg = pci_bdf_read32((UINT8)bus, dev, func, 0x08);
                UINT8 base_class = (UINT8)(class_reg >> 24);
                UINT8 sub_class  = (UINT8)(class_reg >> 16);
                UINT8 prog_if    = (UINT8)(class_reg >> 8);
                if (base_class != 0x0C || sub_class != 0x03) continue;

                if (prog_if == 0x00) {
                    pci_bdf_write32((UINT8)bus, dev, func, 0xC0, 0x8F00U);
                } else if (prog_if == 0x20) {
                    ehci_takeover_bios((UINT8)bus, dev, func);
                } else if (prog_if == 0x30 && g_ctrl_count < XHCI_MAX_CTRLS) {
                    UINT32 bar0_low = pci_bdf_read32((UINT8)bus, dev, func, 0x10);
                    if (bar0_low & 1U) continue;
                    UINT64 bar0 = (UINT64)(bar0_low & 0xFFFFFFF0U);
                    if ((bar0_low & 0x6U) == 0x4U) {
                        bar0 |= ((UINT64)pci_bdf_read32((UINT8)bus, dev, func, 0x14) << 32);
                    }
                    UINTN ctrl_pages = (sizeof(XhciController) + PAGE_SIZE - 1) / PAGE_SIZE;
                    XhciController *c = (XhciController *)pmm_alloc_contiguous_low(ctrl_pages);
                    if (!c) continue;
                    if (init_single_controller((UINT8)bus, dev, func, bar0, c)) {
                        g_ctrls[g_ctrl_count++] = c;
                    } else {
                        pmm_free_contiguous(c, ctrl_pages);
                    }
                }
            }
        }
    }

    klog("[xHCI] Initialisierung abgeschlossen: ");
    klog_dec(g_ctrl_count);
    klog(" Controller, ");
    klog_dec(g_msc_count);
    klog(" USB-Laufwerk(e).\n");

    return g_ctrl_count > 0;
}

static void submit_input_transfer(XhciDevice *device, XhciInputEndpoint *input) {
    if (!input->active || input->pending) return;
    XhciTrb *trb = &input->ring[input->ring_index++];
    UINT16 req_len = input->max_packet;
    if (req_len == 0 || req_len > sizeof(input->report)) req_len = sizeof(input->report);
    __builtin_memset(input->report, 0, sizeof(input->report));
    trb->parameter = (UINT64)(UINTN)input->report;
    trb->status = req_len;
    trb->control = TRB_TYPE(1) | TRB_IOC | TRB_ISP | (input->cycle ? TRB_CYCLE : 0);
    if (input->ring_index == XHCI_RING_SIZE - 1) {
        ring_link(input->ring, input->cycle);
        input->cycle ^= 1;
        input->ring_index = 0;
    }
    __asm__ volatile("sfence" ::: "memory");
    input->pending = 1;
    ctrl_write32(device->ctrl, device->ctrl->doorbell_offset + device->slot_id * 4, input->endpoint_id);
}

void xhci_poll(void) {
    for (int ci = 0; ci < g_ctrl_count; ci++) {
        XhciController *c = g_ctrls[ci];
        if (!c || !c->active || c->sync_busy) continue;

        XhciTrb event;
        while (event_ring_pop(c, &event)) {
            UINT32 type = (event.control >> 10) & 0x3F;
            if (type == 32) {
                UINT8 slot_id = (UINT8)(event.control >> 24);
                UINT8 ep_id = (UINT8)((event.control >> 16) & 0x1F);
                if (!slot_id || slot_id > XHCI_SLOTS_PER_CTRL) continue;
                XhciDevice *dev = &c->devices[slot_id - 1];
                if (!dev->active) continue;

                XhciInputEndpoint *ep = NULL;
                int is_kb = 0;
                if (dev->keyboard.active && ep_id == dev->keyboard.endpoint_id) {
                    ep = &dev->keyboard;
                    is_kb = 1;
                } else if (dev->mouse.active && ep_id == dev->mouse.endpoint_id) {
                    ep = &dev->mouse;
                }
                if (!ep || !ep->pending) continue;
                ep->pending = 0;

                UINT8 cc = (UINT8)(event.status >> 24);
                UINT32 rem = event.status & 0xFFFFFFU;
                UINT16 req_len = ep->max_packet;
                if (req_len == 0 || req_len > sizeof(ep->report)) req_len = sizeof(ep->report);
                UINT32 actual = (req_len >= rem) ? (req_len - rem) : 0;

                if (cc == 1 || cc == 13) {
                    if (is_kb && actual >= 3) {
                        UINT8 next = (UINT8)((g_keyboard_report_write + 1) % XHCI_KEYBOARD_REPORT_QUEUE_SIZE);
                        if (next != g_keyboard_report_read) {
                            for (int i = 0; i < 8; i++) g_keyboard_reports[g_keyboard_report_write][i] = ep->report[i];
                            g_keyboard_report_write = next;
                        }
                    } else if (!is_kb && actual >= 3) {
                        UINT8 copy_len = (actual >= 4) ? 4 : 3;
                        for (UINT8 i = 0; i < copy_len; i++) g_mouse_report[i] = ep->report[i];
                        if (copy_len < 4) g_mouse_report[3] = 0;
                        g_mouse_report_length = copy_len;
                        g_mouse_ready = 1;
                    }
                } else if (cc == 6) {
                    reset_endpoint_and_clear_halt(dev, ep->endpoint_id, ep->ep_addr,
                                                  ep->ring, &ep->cycle, &ep->ring_index);
                }
                submit_input_transfer(dev, ep);
            }
        }

        for (int i = 0; i < XHCI_SLOTS_PER_CTRL; i++) {
            XhciDevice *dev = &c->devices[i];
            if (!dev->active) continue;
            if (dev->keyboard.active && !dev->keyboard.pending) submit_input_transfer(dev, &dev->keyboard);
            if (dev->mouse.active && !dev->mouse.pending)       submit_input_transfer(dev, &dev->mouse);
        }
    }
}

int xhci_read_keyboard_report(UINT8 report[8]) {
    if (!report || g_keyboard_report_read == g_keyboard_report_write) return 0;
    __asm__ volatile("lfence" ::: "memory");
    for (int i = 0; i < 8; i++)
        report[i] = g_keyboard_reports[g_keyboard_report_read][i];
    g_keyboard_report_read = (UINT8)((g_keyboard_report_read + 1) % XHCI_KEYBOARD_REPORT_QUEUE_SIZE);
    return 1;
}

int xhci_read_mouse_report(UINT8 report[4]) {
    if (!report || !g_mouse_ready) return 0;
    for (int i = 0; i < 4; i++) report[i] = g_mouse_report[i];
    g_mouse_ready = 0;
    return g_mouse_report_length;
}

int xhci_msc_get_device_count(void) {
    return g_msc_count;
}

const XHCI_MSC_INFO* xhci_msc_get_device_info(int index) {
    if (index < 0 || index >= g_msc_count) return NULL;
    return &g_msc_devices[index].info;
}

void* xhci_msc_get_device(int index) {
    if (index < 0 || index >= g_msc_count) return NULL;
    return (void *)&g_msc_devices[index];
}

static int xhci_msc_cmd_retry(XhciMscDevice *msc, const UINT8 *cdb, UINT8 cdb_len,
                              void *buf, UINT32 len, int dir_in) {
    UINT8 sense[18];
    UINT8 req_sense[6] = { 0x03, 0, 0, 0, 18, 0 };
    int saved_err = 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        g_xhci_last_err = 0;
        if (msc_scsi_cmd(msc, cdb, cdb_len, buf, len, dir_in)) return 1;
        saved_err = g_xhci_last_err;
        __builtin_memset(sense, 0, sizeof(sense));
        (void)msc_scsi_cmd(msc, req_sense, 6, sense, 18, 1);
        xhci_delay_ms(50);
    }
    g_xhci_last_err = saved_err;
    return 0;
}

int xhci_msc_read_sector(void *dev, uint32_t start_lba_low, uint32_t start_lba_high,
                         uint32_t sector_count, void *buf) {
    (void)start_lba_high;
    XhciMscDevice *msc = (XhciMscDevice *)dev;
    if (!msc || !msc->info.active || !buf || sector_count == 0) return 0;

    UINT8 *out = (UINT8 *)buf;
    if (msc->native_sector_size == 4096U) {
        static UINT8 sec4k[65536] __attribute__((aligned(4096)));
        UINT32 cur = start_lba_low;
        while (sector_count > 0) {
            UINT32 nlba = cur / 8U;
            UINT32 sub = cur % 8U;
            UINT32 max_take = 128U - sub;
            UINT32 take = (sector_count < max_take) ? sector_count : max_take;
            UINT32 ncnt = (sub + take + 7U) / 8U;

            UINT8 cdb[10];
            __builtin_memset(cdb, 0, sizeof(cdb));
            cdb[0] = 0x28;
            cdb[2] = (UINT8)(nlba >> 24); cdb[3] = (UINT8)(nlba >> 16);
            cdb[4] = (UINT8)(nlba >> 8);  cdb[5] = (UINT8)(nlba);
            cdb[7] = (UINT8)(ncnt >> 8);  cdb[8] = (UINT8)(ncnt);
            if (!xhci_msc_cmd_retry(msc, cdb, 10, sec4k, ncnt * 4096U, 1)) return 0;
            __builtin_memcpy(out, sec4k + sub * 512U, take * 512U);
            out += take * 512U;
            cur += take;
            sector_count -= take;
        }
        return 1;
    }

    if (msc->native_sector_size != 512U) return 0;

    UINT32 lba = start_lba_low;
    UINT32 max_chunk = 128U;
    while (sector_count > 0) {
        UINT32 count = (sector_count > max_chunk) ? max_chunk : sector_count;
        UINT8 cdb[10];
        __builtin_memset(cdb, 0, sizeof(cdb));
        cdb[0] = 0x28;
        cdb[2] = (UINT8)(lba >> 24); cdb[3] = (UINT8)(lba >> 16);
        cdb[4] = (UINT8)(lba >> 8);  cdb[5] = (UINT8)(lba);
        cdb[7] = (UINT8)(count >> 8); cdb[8] = (UINT8)(count);

        if (!xhci_msc_cmd_retry(msc, cdb, 10, out, count * 512U, 1)) {
            if (max_chunk > 8U) {
                max_chunk = 8U;
                continue;
            }
            return 0;
        }
        out += count * 512U;
        lba += count;
        sector_count -= count;
    }
    return 1;
}

int xhci_msc_write_sector(void *dev, uint32_t start_lba_low, uint32_t start_lba_high,
                          uint32_t sector_count, const void *buf) {
    (void)start_lba_high;
    XhciMscDevice *msc = (XhciMscDevice *)dev;
    if (!msc || !msc->info.active || !buf || sector_count == 0) return 0;

    const UINT8 *in = (const UINT8 *)buf;
    if (msc->native_sector_size == 4096U) {
        static UINT8 sec4k[65536] __attribute__((aligned(4096)));
        UINT32 cur = start_lba_low;
        while (sector_count > 0) {
            UINT32 nlba = cur / 8U;
            UINT32 sub = cur % 8U;
            UINT32 max_take = 128U - sub;
            UINT32 take = (sector_count < max_take) ? sector_count : max_take;
            UINT32 ncnt = (sub + take + 7U) / 8U;
            UINT8 cdb[10];

            if (sub != 0 || ((sub + take) % 8U) != 0) {
                __builtin_memset(cdb, 0, sizeof(cdb));
                cdb[0] = 0x28;
                cdb[2] = (UINT8)(nlba >> 24); cdb[3] = (UINT8)(nlba >> 16);
                cdb[4] = (UINT8)(nlba >> 8);  cdb[5] = (UINT8)(nlba);
                cdb[7] = (UINT8)(ncnt >> 8);  cdb[8] = (UINT8)(ncnt);
                if (!xhci_msc_cmd_retry(msc, cdb, 10, sec4k, ncnt * 4096U, 1)) return 0;
            }
            __builtin_memcpy(sec4k + sub * 512U, in, take * 512U);

            __builtin_memset(cdb, 0, sizeof(cdb));
            cdb[0] = 0x2A;
            cdb[2] = (UINT8)(nlba >> 24); cdb[3] = (UINT8)(nlba >> 16);
            cdb[4] = (UINT8)(nlba >> 8);  cdb[5] = (UINT8)(nlba);
            cdb[7] = (UINT8)(ncnt >> 8);  cdb[8] = (UINT8)(ncnt);
            if (!xhci_msc_cmd_retry(msc, cdb, 10, sec4k, ncnt * 4096U, 0)) return 0;

            in += take * 512U;
            cur += take;
            sector_count -= take;
        }
        return 1;
    }

    if (msc->native_sector_size != 512U) return 0;

    UINT32 lba = start_lba_low;
    UINT32 max_chunk = 128U;
    while (sector_count > 0) {
        UINT32 count = (sector_count > max_chunk) ? max_chunk : sector_count;
        UINT8 cdb[10];
        __builtin_memset(cdb, 0, sizeof(cdb));
        cdb[0] = 0x2A;
        cdb[2] = (UINT8)(lba >> 24); cdb[3] = (UINT8)(lba >> 16);
        cdb[4] = (UINT8)(lba >> 8);  cdb[5] = (UINT8)(lba);
        cdb[7] = (UINT8)(count >> 8); cdb[8] = (UINT8)(count);

        if (!xhci_msc_cmd_retry(msc, cdb, 10, (void *)in, count * 512U, 0)) {
            if (max_chunk > 8U) {
                max_chunk = 8U;
                continue;
            }
            return 0;
        }
        in += count * 512U;
        lba += count;
        sector_count -= count;
    }
    return 1;
}