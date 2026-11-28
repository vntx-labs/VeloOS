#include "mouse.h"
#include <stddef.h>
#include <stdint.h>
#include "xhci.h"
#include "ehci.h"

extern UINTN gop_width;
extern UINTN gop_height;

void put_pixel(UINTN x, UINTN y, UINT32 color);

static MouseState g_mouse = {0};
static int g_prev_left = 0;
static int g_prev_right = 0;
static int g_mouse_cycle = 0;
static unsigned char g_mouse_packet[4];
static int g_is_wheel_mouse = 0;
static int g_ps2_mouse_present = 0;

/* =========================================================================
 * HARDWARE PORT I/O & TIMING
 * ========================================================================= */
static inline unsigned char inb_kbc(unsigned short port) {
    unsigned char res;
    __asm__ volatile("inb %1, %0" : "=a"(res) : "Nd"(port));
    return res;
}

static inline void outb_kbc(unsigned short port, unsigned char val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

static int kbc_wait_write(void) {
    int timeout = 50000;
    while (--timeout) {
        unsigned char s = inb_kbc(0x64);
        if (s == 0xFF) return 0;
        if (!(s & 0x02)) return 1;
        __asm__ volatile("pause");
    }
    return 0;
}

static int kbc_wait_read(void) {
    int timeout = 50000;
    while (--timeout) {
        unsigned char s = inb_kbc(0x64);
        if (s == 0xFF) return 0;
        if (s & 0x01) return 1;
        __asm__ volatile("pause");
    }
    return 0;
}

static int ps2_mouse_read(unsigned char *out) {
    if (!kbc_wait_read()) return 0;
    unsigned char s = inb_kbc(0x64);
    if (s == 0xFF || !(s & 0x01)) return 0;
    *out = inb_kbc(0x60);
    return 1;
}

static int ps2_mouse_write(unsigned char val) {
    if (!kbc_wait_write()) return 0;
    outb_kbc(0x64, 0xD4);
    if (!kbc_wait_write()) return 0;
    outb_kbc(0x60, val);

    unsigned char ack = 0;
    if (!ps2_mouse_read(&ack)) return 0;
    return ack == 0xFA;
}

static void ps2_set_sample_rate(unsigned char rate) {
    (void)ps2_mouse_write(0xF3);
    (void)ps2_mouse_write(rate);
}

/* =========================================================================
 * CURSOR BITMAPS
 * ========================================================================= */
static const unsigned char cursor_arrow[19][12] = {
    {2,0,0,0,0,0,0,0,0,0,0,0},
    {2,2,0,0,0,0,0,0,0,0,0,0},
    {2,1,2,0,0,0,0,0,0,0,0,0},
    {2,1,1,2,0,0,0,0,0,0,0,0},
    {2,1,1,1,2,0,0,0,0,0,0,0},
    {2,1,1,1,1,2,0,0,0,0,0,0},
    {2,1,1,1,1,1,2,0,0,0,0,0},
    {2,1,1,1,1,1,1,2,0,0,0,0},
    {2,1,1,1,1,1,1,1,2,0,0,0},
    {2,1,1,1,1,1,1,1,1,2,0,0},
    {2,1,1,1,1,1,2,2,2,2,0,0},
    {2,1,1,2,1,1,2,0,0,0,0,0},
    {2,1,2,0,2,1,1,2,0,0,0,0},
    {2,2,0,0,2,1,1,2,0,0,0,0},
    {2,0,0,0,0,2,1,1,2,0,0,0},
    {0,0,0,0,0,2,1,1,2,0,0,0},
    {0,0,0,0,0,0,2,1,1,2,0,0},
    {0,0,0,0,0,0,2,1,1,2,0,0},
    {0,0,0,0,0,0,0,2,2,0,0,0}
};

static const unsigned char cursor_hand[18][14] = {
    {0,0,0,0,2,2,0,0,0,0,0,0,0,0},
    {0,0,0,2,1,1,2,0,0,0,0,0,0,0},
    {0,0,0,2,1,1,2,0,0,0,0,0,0,0},
    {0,0,0,2,1,1,2,0,0,0,0,0,0,0},
    {0,0,0,2,1,1,2,0,0,0,0,0,0,0},
    {0,0,0,2,1,1,2,2,2,0,0,0,0,0},
    {0,2,2,2,1,1,2,1,1,2,2,0,0,0},
    {2,1,1,2,1,1,2,1,1,2,1,2,0,0},
    {2,1,1,2,1,1,2,1,1,2,1,1,2,0},
    {0,2,1,1,2,1,1,1,1,2,1,1,2,0},
    {0,2,1,1,1,1,1,1,1,1,1,1,2,0},
    {0,0,2,1,1,1,1,1,1,1,1,1,2,0},
    {0,0,2,1,1,1,1,1,1,1,1,1,2,0},
    {0,0,0,2,1,1,1,1,1,1,2,0,0,0},
    {0,0,0,2,1,1,1,1,1,2,0,0,0,0},
    {0,0,0,0,2,1,1,1,1,2,0,0,0,0},
    {0,0,0,0,2,1,1,1,1,2,0,0,0,0},
    {0,0,0,0,0,2,2,2,2,0,0,0,0,0}
};

static const unsigned char cursor_ibeam[15][7] = {
    {2,2,2,2,2,2,2},
    {2,1,1,1,1,1,2},
    {0,2,2,1,2,2,0},
    {0,0,2,1,2,0,0},
    {0,0,2,1,2,0,0},
    {0,0,2,1,2,0,0},
    {0,0,2,1,2,0,0},
    {0,0,2,1,2,0,0},
    {0,0,2,1,2,0,0},
    {0,0,2,1,2,0,0},
    {0,0,2,1,2,0,0},
    {0,0,2,1,2,0,0},
    {0,2,2,1,2,2,0},
    {2,1,1,1,1,1,2},
    {2,2,2,2,2,2,2}
};

/* =========================================================================
 * INITIALISIERUNG
 * ========================================================================= */
void mouse_init(void) {
    g_mouse.x = (int)gop_width / 2;
    g_mouse.y = (int)gop_height / 2;
    g_mouse.left_button = 0;
    g_mouse.right_button = 0;
    g_mouse.middle_button = 0;
    g_mouse.left_clicked = 0;
    g_mouse.right_clicked = 0;
    g_mouse.left_released = 0;
    g_mouse.scroll_z = 0;
    g_mouse.scroll_h = 0;
    g_mouse.cursor_type = CURSOR_ARROW;
    g_prev_left = 0;
    g_prev_right = 0;
    g_mouse_cycle = 0;
    g_ps2_mouse_present = 0;

    if (inb_kbc(0x64) == 0xFF) {
        return;
    }

    if (!kbc_wait_write()) return;
    outb_kbc(0x64, 0xA8);
    if (!kbc_wait_write()) return;
    outb_kbc(0x64, 0xAE);

    if (!kbc_wait_write()) return;
    outb_kbc(0x64, 0x20);
    if (!kbc_wait_read()) return;
    unsigned char cmd = inb_kbc(0x60);
    cmd |= (1u << 0);
    cmd |= (1u << 1);
    cmd &= ~(1u << 4);
    cmd &= ~(1u << 5);
    if (!kbc_wait_write()) return;
    outb_kbc(0x64, 0x60);
    if (!kbc_wait_write()) return;
    outb_kbc(0x60, cmd);

    if (!ps2_mouse_write(0xF6)) {
        /* Kein PS/2-Mausgerät vorhanden (z. B. reines USB-System) */
        return;
    }

    g_ps2_mouse_present = 1;

    ps2_set_sample_rate(200);
    ps2_set_sample_rate(100);
    ps2_set_sample_rate(80);

    unsigned char dev_id = 0;
    if (ps2_mouse_write(0xF2) && ps2_mouse_read(&dev_id)) {
        g_is_wheel_mouse = (dev_id == 3 || dev_id == 4) ? 1 : 0;
    } else {
        g_is_wheel_mouse = 1;
    }

    (void)ps2_mouse_write(0xF4);
}

void mouse_set_cursor(int cursor_type) {
    g_mouse.cursor_type = cursor_type;
}

int mouse_update(void) {
    int moved = 0;
    g_mouse.left_clicked = 0;
    g_mouse.right_clicked = 0;
    g_mouse.left_released = 0;
    g_mouse.scroll_z = 0;
    g_mouse.scroll_h = 0;
    xhci_poll();
    ehci_poll();

    if (g_ps2_mouse_present) {
        int max_bytes = 32;
        while (max_bytes-- > 0) {
            unsigned char stat = inb_kbc(0x64);
            if (stat == 0xFF || !(stat & 0x01) || !(stat & 0x20)) break;

            unsigned char b = inb_kbc(0x60);

            if (g_mouse_cycle == 0) {
                if (b & 0x08) {
                    g_mouse_packet[0] = b;
                    g_mouse_cycle = 1;
                }
            } else if (g_mouse_cycle == 1) {
                g_mouse_packet[1] = b;
                g_mouse_cycle = 2;
            } else if (g_mouse_cycle == 2) {
                g_mouse_packet[2] = b;
                if (g_is_wheel_mouse) {
                    g_mouse_cycle = 3;
                } else {
                    g_mouse_cycle = 0;
                    int dx = (int)g_mouse_packet[1];
                    int dy = (int)g_mouse_packet[2];
                    if (g_mouse_packet[0] & 0x10) dx -= 256;
                    if (g_mouse_packet[0] & 0x20) dy -= 256;

                    if (!(g_mouse_packet[0] & 0xC0)) {
                        g_mouse.x += dx;
                        g_mouse.y -= dy;
                        moved = 1;
                    }
                    g_mouse.left_button = (g_mouse_packet[0] & 0x01) ? 1 : 0;
                    g_mouse.right_button = (g_mouse_packet[0] & 0x02) ? 1 : 0;
                }
            } else if (g_mouse_cycle == 3) {
                g_mouse_packet[3] = b;
                g_mouse_cycle = 0;

                int dx = (int)g_mouse_packet[1];
                int dy = (int)g_mouse_packet[2];
                if (g_mouse_packet[0] & 0x10) dx -= 256;
                if (g_mouse_packet[0] & 0x20) dy -= 256;

                if (!(g_mouse_packet[0] & 0xC0)) {
                    g_mouse.x += dx;
                    g_mouse.y -= dy;
                    moved = 1;
                }

                signed char wheel_raw = (signed char)(g_mouse_packet[3] & 0x0F);
                if (wheel_raw & 0x08) {
                    wheel_raw |= 0xF0;
                }

                if (wheel_raw > 0) {
                    g_mouse.scroll_z = 1;
                    moved = 1;
                } else if (wheel_raw < 0) {
                    g_mouse.scroll_z = -1;
                    moved = 1;
                }

                g_mouse.left_button = (g_mouse_packet[0] & 0x01) ? 1 : 0;
                g_mouse.right_button = (g_mouse_packet[0] & 0x02) ? 1 : 0;
                g_mouse.middle_button = (g_mouse_packet[0] & 0x04) ? 1 : 0;
            }
        }
    }

    unsigned char usb_report[4];
    int usb_report_length;
    while ((usb_report_length = xhci_read_mouse_report(usb_report)) > 0 ||
           (usb_report_length = ehci_read_mouse_report(usb_report)) > 0) {
        int dx = (signed char)usb_report[1];
        int dy = (signed char)usb_report[2];
        g_mouse.x += dx;
        g_mouse.y += dy;
        g_mouse.left_button = (usb_report[0] & 1) != 0;
        g_mouse.right_button = (usb_report[0] & 2) != 0;
        g_mouse.middle_button = (usb_report[0] & 4) != 0;
        if (usb_report_length >= 4) {
            signed char wheel = (signed char)usb_report[3];
            if (wheel > 0) g_mouse.scroll_z = 1;
            else if (wheel < 0) g_mouse.scroll_z = -1;
        }
        moved |= dx != 0 || dy != 0 || g_mouse.scroll_z != 0;
    }

    if (g_mouse.x < 0) g_mouse.x = 0;
    if (g_mouse.y < 0) g_mouse.y = 0;
    if (g_mouse.x >= (int)gop_width) g_mouse.x = (int)gop_width - 1;
    if (g_mouse.y >= (int)gop_height) g_mouse.y = (int)gop_height - 1;

    if (g_mouse.left_button && !g_prev_left) { g_mouse.left_clicked = 1; moved = 1; }
    if (!g_mouse.left_button && g_prev_left) { g_mouse.left_released = 1; moved = 1; }
    if (g_mouse.right_button && !g_prev_right) { g_mouse.right_clicked = 1; moved = 1; }

    g_prev_left = g_mouse.left_button;
    g_prev_right = g_mouse.right_button;

    return moved;
}

MouseState* mouse_get_state(void) {
    return &g_mouse;
}

void mouse_draw_cursor(void) {
    int mx = g_mouse.x;
    int my = g_mouse.y;

    if (g_mouse.cursor_type == CURSOR_HAND) {
        for (int y = 0; y < 18; y++) {
            int py = my + y;
            if (py < 0 || py >= (int)gop_height) continue;
            for (int x = 0; x < 14; x++) {
                int px = mx + x;
                if (px < 0 || px >= (int)gop_width) continue;
                unsigned char p = cursor_hand[y][x];
                if (p == 1) put_pixel((UINTN)px, (UINTN)py, 0x00FFFFFF);
                else if (p == 2) put_pixel((UINTN)px, (UINTN)py, 0x00000000);
            }
        }
    } else if (g_mouse.cursor_type == CURSOR_IBEAM) {
        for (int y = 0; y < 15; y++) {
            int py = my - 7 + y;
            if (py < 0 || py >= (int)gop_height) continue;
            for (int x = 0; x < 7; x++) {
                int px = mx - 3 + x;
                if (px < 0 || px >= (int)gop_width) continue;
                unsigned char p = cursor_ibeam[y][x];
                if (p == 1) put_pixel((UINTN)px, (UINTN)py, 0x00FFFFFF);
                else if (p == 2) put_pixel((UINTN)px, (UINTN)py, 0x00000000);
            }
        }
    } else {
        for (int y = 0; y < 19; y++) {
            int py = my + y;
            if (py < 0 || py >= (int)gop_height) continue;
            for (int x = 0; x < 12; x++) {
                int px = mx + x;
                if (px < 0 || px >= (int)gop_width) continue;
                unsigned char p = cursor_arrow[y][x];
                if (p == 1) put_pixel((UINTN)px, (UINTN)py, 0x00FFFFFF);
                else if (p == 2) put_pixel((UINTN)px, (UINTN)py, 0x00000000);
            }
        }
    }
}