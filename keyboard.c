#include "keyboard.h"
#include <stddef.h>
#include <stdint.h>
#include "xhci.h"
#include "ehci.h"

static int g_current_layout = LAYOUT_QWERTZ;
static int g_ps2_keyboard_present = 0;
static int shift_left_active = 0;
static int shift_right_active = 0;
static int ctrl_left_active = 0;
static int ctrl_right_active = 0;
static int alt_left_active = 0;
static int alt_right_active = 0;
static int altgr_active = 0;
static int delete_active = 0;
static int e0_prefix = 0;
static int e1_bytes_remaining = 0;
static uint8_t g_hid_previous_keys[6];
static char g_hid_key_queue[32];
static uint8_t g_hid_queue_read, g_hid_queue_write;

int keyboard_is_ctrl(void)   { return ctrl_left_active || ctrl_right_active; }
int keyboard_is_alt(void)    { return alt_left_active || alt_right_active; }
int keyboard_is_shift(void)  { return shift_left_active || shift_right_active; }
int keyboard_is_delete(void) { return delete_active; }

static inline unsigned char inb_kbc_key(unsigned short port) {
    unsigned char result;
    __asm__ volatile("inb %1, %0" : "=a"(result) : "Nd"(port));
    return result;
}

static inline void outb_kbc_key(unsigned short port, unsigned char val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

static int keyboard_wait_input_clear(void) {
    for (uint32_t i = 0; i < 100000; i++) {
        unsigned char s = inb_kbc_key(0x64);
        if (s == 0xFF) return 0;
        if (!(s & 0x02)) return 1;
    }
    return 0;
}

void keyboard_set_layout(int layout) {
    g_current_layout = layout;
}

int keyboard_get_layout(void) {
    return g_current_layout;
}

char keyboard_translate_char(char c) {
    return c;
}

/* =========================================================================
 * PS/2 SCANCODE TABELLEN (PORT 0x60 / SET 1)
 * ========================================================================= */

/* 1. QWERTZ Normal */
static const char keymap_qwertz[128] = {
    [0x02] = '1', [0x03] = '2', [0x04] = '3', [0x05] = '4', [0x06] = '5',
    [0x07] = '6', [0x08] = '7', [0x09] = '8', [0x0A] = '9', [0x0B] = '0',
    [0x0C] = (char)0xDF, /* ß */
    [0x0D] = (char)0xB4, /* acute accent */
    [0x0E] = '\b', [0x0F] = '\t',
    [0x10] = 'q', [0x11] = 'w', [0x12] = 'e', [0x13] = 'r', [0x14] = 't',
    [0x15] = 'z', [0x16] = 'u', [0x17] = 'i', [0x18] = 'o', [0x19] = 'p',
    [0x1A] = (char)0xFC, /* ü */
    [0x1B] = '+', [0x1C] = '\n',
    [0x1E] = 'a', [0x1F] = 's', [0x20] = 'd', [0x21] = 'f', [0x22] = 'g',
    [0x23] = 'h', [0x24] = 'j', [0x25] = 'k', [0x26] = 'l',
    [0x27] = (char)0xF6, /* ö */
    [0x28] = (char)0xE4, /* ä */
    [0x29] = '^', 
    [0x2B] = '#',        /* Taste rechts neben Ä */
    [0x2C] = 'y', [0x2D] = 'x', [0x2E] = 'c', [0x2F] = 'v', [0x30] = 'b',
    [0x31] = 'n', [0x32] = 'm', 
    [0x33] = ',', 
    [0x34] = '.', 
    [0x35] = '-',
    [0x39] = ' ', 
    [0x56] = '<'         /* Taste zwischen Shift-Links und Y */
};

/* 2. QWERTZ Shift */
static const char keymap_qwertz_shift[128] = {
    [0x02] = '!', [0x03] = '"', [0x04] = (char)0xA7, /* § */
    [0x05] = '$', [0x06] = '%', [0x07] = '&', [0x08] = '/', [0x09] = '(', 
    [0x0A] = ')', [0x0B] = '=',
    [0x0C] = '?', [0x0D] = '`',  [0x0E] = '\b', [0x0F] = '\t',
    [0x10] = 'Q', [0x11] = 'W', [0x12] = 'E', [0x13] = 'R', [0x14] = 'T',
    [0x15] = 'Z', [0x16] = 'U', [0x17] = 'I', [0x18] = 'O', [0x19] = 'P',
    [0x1A] = (char)0xDC, /* Ü */
    [0x1B] = '*', [0x1C] = '\n',
    [0x1E] = 'A', [0x1F] = 'S', [0x20] = 'D', [0x21] = 'F', [0x22] = 'G',
    [0x23] = 'H', [0x24] = 'J', [0x25] = 'K', [0x26] = 'L',
    [0x27] = (char)0xD6, /* Ö */
    [0x28] = (char)0xC4, /* Ä */
    [0x29] = (char)0xB0, /* ° */
    [0x2B] = '\'',       /* Shift + # = ' */
    [0x2C] = 'Y', [0x2D] = 'X', [0x2E] = 'C', [0x2F] = 'V', [0x30] = 'B',
    [0x31] = 'N', [0x32] = 'M', 
    [0x33] = ';',        /* Shift + , = ; */
    [0x34] = ':',        /* Shift + . = : */
    [0x35] = '_',        /* Shift + - = _ */
    [0x39] = ' ', 
    [0x56] = '>'         /* Shift + Taste zwischen Shift-Links und Y */
};

/* 3. QWERTZ AltGr */
static const char keymap_qwertz_altgr[128] = {
    [0x03] = (char)0xB2, /* ² */
    [0x04] = (char)0xB3, /* ³ */
    [0x08] = '{',
    [0x09] = '[',
    [0x0A] = ']',
    [0x0B] = '}',
    [0x0C] = '\\',
    [0x10] = '@',
    [0x12] = KEY_EURO,
    [0x1B] = '~',
    [0x56] = '|'         /* AltGr + Taste zwischen Shift-Links und Y */
};

/* 4. QWERTY Normal */
static const char keymap_qwerty[128] = {
    [0x02] = '1', [0x03] = '2', [0x04] = '3', [0x05] = '4', [0x06] = '5',
    [0x07] = '6', [0x08] = '7', [0x09] = '8', [0x0A] = '9', [0x0B] = '0',
    [0x0C] = '-', [0x0D] = '=', [0x0E] = '\b', [0x0F] = '\t',
    [0x10] = 'q', [0x11] = 'w', [0x12] = 'e', [0x13] = 'r', [0x14] = 't',
    [0x15] = 'y', [0x16] = 'u', [0x17] = 'i', [0x18] = 'o', [0x19] = 'p',
    [0x1A] = '[', [0x1B] = ']', [0x1C] = '\n',
    [0x1E] = 'a', [0x1F] = 's', [0x20] = 'd', [0x21] = 'f', [0x22] = 'g',
    [0x23] = 'h', [0x24] = 'j', [0x25] = 'k', [0x26] = 'l',
    [0x27] = ';', [0x28] = '\'', [0x29] = '`', [0x2B] = '\\',
    [0x2C] = 'z', [0x2D] = 'x', [0x2E] = 'c', [0x2F] = 'v', [0x30] = 'b',
    [0x31] = 'n', [0x32] = 'm', [0x33] = ',', [0x34] = '.', [0x35] = '/', 
    [0x39] = ' ', [0x56] = '<'
};

/* 5. QWERTY Shift */
static const char keymap_qwerty_shift[128] = {
    [0x02] = '!', [0x03] = '@', [0x04] = '#', [0x05] = '$', [0x06] = '%',
    [0x07] = '^', [0x08] = '&', [0x09] = '*', [0x0A] = '(', [0x0B] = ')',
    [0x0C] = '_', [0x0D] = '+', [0x0E] = '\b', [0x0F] = '\t',
    [0x10] = 'Q', [0x11] = 'W', [0x12] = 'E', [0x13] = 'R', [0x14] = 'T',
    [0x15] = 'Y', [0x16] = 'U', [0x17] = 'I', [0x18] = 'O', [0x19] = 'P',
    [0x1A] = '{', [0x1B] = '}', [0x1C] = '\n',
    [0x1E] = 'A', [0x1F] = 'S', [0x20] = 'D', [0x21] = 'F', [0x22] = 'G',
    [0x23] = 'H', [0x24] = 'J', [0x25] = 'K', [0x26] = 'L',
    [0x27] = ':', [0x28] = '"', [0x29] = '~', [0x2B] = '|',
    [0x2C] = 'Z', [0x2D] = 'X', [0x2E] = 'C', [0x2F] = 'V', [0x30] = 'B',
    [0x31] = 'N', [0x32] = 'M', [0x33] = '<', [0x34] = '>', [0x35] = '?', 
    [0x39] = ' ', [0x56] = '>'
};

static void reset_modifier_state(void) {
    shift_left_active = 0;
    shift_right_active = 0;
    ctrl_left_active = 0;
    ctrl_right_active = 0;
    alt_left_active = 0;
    alt_right_active = 0;
    altgr_active = 0;
    delete_active = 0;
    e0_prefix = 0;
    e1_bytes_remaining = 0;
}

void init_keyboard(void) {
    reset_modifier_state();

    if (inb_kbc_key(0x64) == 0xFF) {
        g_ps2_keyboard_present = 0;
        return;
    }

    if (!keyboard_wait_input_clear()) {
        g_ps2_keyboard_present = 0;
        return;
    }
    outb_kbc_key(0x64, 0xAD);

    for (uint32_t i = 0; i < 256; i++) {
        unsigned char status = inb_kbc_key(0x64);
        if (status == 0xFF || !(status & 0x01)) break;
        (void)inb_kbc_key(0x60);
    }

    if (!keyboard_wait_input_clear()) {
        g_ps2_keyboard_present = 0;
        return;
    }
    outb_kbc_key(0x64, 0xAE);
    if (!keyboard_wait_input_clear()) {
        g_ps2_keyboard_present = 0;
        return;
    }

    g_ps2_keyboard_present = 1;
    keyboard_drain();
}

void keyboard_drain(void) {
    if (g_ps2_keyboard_present) {
        for (uint32_t i = 0; i < 256; i++) {
            unsigned char status = inb_kbc_key(0x64);
            if (status == 0xFF || !(status & 0x01)) break;
            (void)inb_kbc_key(0x60);
        }
    }
    reset_modifier_state();
}

char poll_keyboard_ascii(void) {
    delete_active = 0;
    xhci_poll();
    ehci_poll();
    uint8_t report[8];
    if (xhci_read_keyboard_report(report)) keyboard_hid_report(report);
    if (ehci_read_keyboard_report(report)) keyboard_hid_report(report);
    if (g_hid_queue_read != g_hid_queue_write) {
        char result = g_hid_key_queue[g_hid_queue_read];
        g_hid_queue_read = (g_hid_queue_read + 1) % sizeof(g_hid_key_queue);
        return result;
    }

    if (!g_ps2_keyboard_present) return 0;

    unsigned char stat = inb_kbc_key(0x64);
    if (stat == 0xFF || !(stat & 0x01)) return 0;

    unsigned char scancode = inb_kbc_key(0x60);
    if (stat & 0x20) return 0;

    if (e1_bytes_remaining) {
        e1_bytes_remaining--;
        return 0;
    }

    if (scancode == 0xE1) {
        e0_prefix = 0;
        e1_bytes_remaining = 5;
        return 0;
    }
    if (scancode == 0xE0) {
        e0_prefix = 1;
        return 0;
    }

    int extended = e0_prefix;
    e0_prefix = 0;
    unsigned char code = scancode & 0x7F;
    int released = (scancode & 0x80) != 0;

    if (code == 0x1D) {
        if (extended) ctrl_right_active = !released;
        else ctrl_left_active = !released;
        return 0;
    }
    if (code == 0x38) {
        if (extended) {
            alt_right_active = !released;
            altgr_active = !released;
        } else {
            alt_left_active = !released;
        }
        return 0;
    }
    if (code == 0x2A || code == 0x36) {
        if (code == 0x2A) shift_left_active = !released;
        else shift_right_active = !released;
        return 0;
    }
    if (released) return 0;

    if (extended) {
        if (code == 0x37) return KEY_SYSRQ;
        if (code == 0x5B || code == 0x5C) return KEY_SUPER;
        if (code == 0x48) return KEY_UP;
        if (code == 0x50) return KEY_DOWN;
        if (code == 0x4B) return KEY_LEFT;
        if (code == 0x4D) return KEY_RIGHT;
        if (code == 0x47) return KEY_HOME;
        if (code == 0x4F) return KEY_END;
        if (code == 0x53) { delete_active = 1; return KEY_DELETE; }
        if (code == 0x1C) return '\n';
        return 0;
    }

    if (code == 0x01) return KEY_ESC;
    if (code >= 0x3B && code <= 0x42) {
        static const char function_keys[] = {
            KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8
        };
        return function_keys[code - 0x3B];
    }
    if (code == 0x1C) return '\n';
    if (code == 0x0E) return '\b';
    if (code == 0x0F) return '\t';

    if (code < 128) {
        char c = 0;
        int is_ag = altgr_active || (keyboard_is_ctrl() && keyboard_is_alt());

        if (code == 0x56) {
            if (is_ag) return '|';
            if (keyboard_is_shift()) return '>';
            return '<';
        }

        if (code == 0x2B) {
            if (keyboard_is_shift()) return '\'';
            return '#';
        }

        if (g_current_layout == LAYOUT_QWERTZ) {
            if (is_ag && keymap_qwertz_altgr[code]) {
                c = keymap_qwertz_altgr[code];
            } else if (keyboard_is_shift()) {
                c = keymap_qwertz_shift[code];
            } else {
                c = keymap_qwertz[code];
            }
        } else {
            c = keyboard_is_shift() ? keymap_qwerty_shift[code] : keymap_qwerty[code];
        }

        if (keyboard_is_ctrl() && !keyboard_is_alt() && c != 0) {
            if (c == 'c' || c == 'C') return KEY_CTRL_C;
            if (c == 'd' || c == 'D') return KEY_CTRL_D;
            if (c == 'v' || c == 'V') return KEY_CTRL_V;
            if (c == 'x' || c == 'X') return KEY_CTRL_X;
            if (c == 'a' || c == 'A') return KEY_CTRL_A;
            if (c == 'z' || c == 'Z') return KEY_CTRL_Z;
            if (c == 'y' || c == 'Y') return KEY_CTRL_Y;
        }
        return c;
    }
    return 0;
}

static int hid_key_was_down(uint8_t usage) {
    for (uint8_t i = 0; i < 6; i++)
        if (g_hid_previous_keys[i] == usage) return 1;
    return 0;
}

static uint8_t hid_usage_to_scancode(uint8_t usage, int *extended) {
    *extended = 0;
    if (usage >= 0x04 && usage <= 0x1D) {
        static const uint8_t letters[26] = {
            0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17,
            0x24, 0x25, 0x26, 0x32, 0x31, 0x18, 0x19, 0x10, 0x13,
            0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C
        };
        return letters[usage - 0x04];
    }
    if (usage >= 0x1E && usage <= 0x27) {
        static const uint8_t digits[10] = {
            0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B
        };
        return digits[usage - 0x1E];
    }
    if (usage >= 0x3A && usage <= 0x41)
        return (uint8_t)(0x3B + usage - 0x3A);
    switch (usage) {
        case 0x29: return 0x01;
        case 0x28: return 0x1C;
        case 0x2A: return 0x0E;
        case 0x2B: return 0x0F;
        case 0x2C: return 0x39;
        case 0x2D: return 0x0C;
        case 0x2E: return 0x0D;
        case 0x2F: return 0x1A;
        case 0x30: return 0x1B;
        case 0x31: return 0x2B;
        case 0x32: return 0x56;
        case 0x33: return 0x27;
        case 0x34: return 0x28;
        case 0x35: return 0x29;
        case 0x36: return 0x33;
        case 0x37: return 0x34;
        case 0x38: return 0x35;
        case 0x42: return 0x43;
        case 0x43: return 0x44;
        case 0x44: return 0x57;
        case 0x45: return 0x58;
        case 0x46: *extended = 1; return 0x37;
        case 0x49: *extended = 1; return 0x52;
        case 0x4A: *extended = 1; return 0x47;
        case 0x4B: *extended = 1; return 0x49;
        case 0x4C: *extended = 1; return 0x53;
        case 0x4D: *extended = 1; return 0x4F;
        case 0x4E: *extended = 1; return 0x51;
        case 0x4F: *extended = 1; return 0x4D;
        case 0x50: *extended = 1; return 0x4B;
        case 0x51: *extended = 1; return 0x50;
        case 0x52: *extended = 1; return 0x48;
        case 0x54: *extended = 1; return 0x35;
        case 0x55: return 0x37;
        case 0x56: return 0x4A;
        case 0x57: return 0x4E;
        case 0x58: *extended = 1; return 0x1C;
        case 0x64: return 0x2B;
        default: return 0;
    }
}

void keyboard_hid_report(const uint8_t report[8]) {
    if (!report) return;
    uint8_t modifiers = report[0];
    ctrl_left_active = (modifiers & (1U << 0)) != 0;
    shift_left_active = (modifiers & (1U << 1)) != 0;
    alt_left_active = (modifiers & (1U << 2)) != 0;
    ctrl_right_active = (modifiers & (1U << 4)) != 0;
    shift_right_active = (modifiers & (1U << 5)) != 0;
    alt_right_active = (modifiers & (1U << 6)) != 0;
    altgr_active = alt_right_active;

    for (uint8_t i = 2; i < 8; i++) {
        uint8_t usage = report[i];
        if (!usage || usage == 1 || hid_key_was_down(usage)) continue;
        char key = 0;
        int extended = 0;
        uint8_t scan = hid_usage_to_scancode(usage, &extended);
        if (extended) {
            if (scan == 0x37) key = KEY_SYSRQ;
            else if (scan == 0x48) key = KEY_UP;
            else if (scan == 0x50) key = KEY_DOWN;
            else if (scan == 0x4B) key = KEY_LEFT;
            else if (scan == 0x4D) key = KEY_RIGHT;
            else if (scan == 0x47) key = KEY_HOME;
            else if (scan == 0x4F) key = KEY_END;
            else if (scan == 0x53) {
                key = KEY_DELETE;
                delete_active = 1;
            }
        } else if (usage == 0x29) key = KEY_ESC;
        else if (scan == 0x1C) key = '\n';
        else if (scan == 0x0E) key = '\b';
        else if (scan == 0x0F) key = '\t';
        else if (scan == 0x01) key = KEY_ESC;
        else if (scan >= 0x3B && scan <= 0x44) {
            static const char function_keys[] = {
                KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5,
                KEY_F6, KEY_F7, KEY_F8, 0, 0
            };
            key = function_keys[scan - 0x3B];
        } else if (scan) {
            if (scan == 0x56) {
                int is_ag = altgr_active ||
                            (keyboard_is_ctrl() && keyboard_is_alt());
                key = is_ag ? '|' : (keyboard_is_shift() ? '>' : '<');
            } else if (scan == 0x2B) {
                key = keyboard_is_shift() ? '\'' : '#';
            } else if (g_current_layout == LAYOUT_QWERTZ) {
                key = keyboard_is_shift() ? keymap_qwertz_shift[scan]
                                          : keymap_qwertz[scan];
                if ((altgr_active || (keyboard_is_ctrl() && keyboard_is_alt())) &&
                    keymap_qwertz_altgr[scan])
                    key = keymap_qwertz_altgr[scan];
            } else {
                key = keyboard_is_shift() ? keymap_qwerty_shift[scan]
                                          : keymap_qwerty[scan];
            }
            if (keyboard_is_ctrl() && !keyboard_is_alt()) {
                if (key == 'c' || key == 'C') key = KEY_CTRL_C;
                else if (key == 'd' || key == 'D') key = KEY_CTRL_D;
                else if (key == 'v' || key == 'V') key = KEY_CTRL_V;
                else if (key == 'x' || key == 'X') key = KEY_CTRL_X;
                else if (key == 'a' || key == 'A') key = KEY_CTRL_A;
                else if (key == 'z' || key == 'Z') key = KEY_CTRL_Z;
                else if (key == 'y' || key == 'Y') key = KEY_CTRL_Y;
            }
        }
        if (key) {
            uint8_t next = (uint8_t)((g_hid_queue_write + 1) %
                                     sizeof(g_hid_key_queue));
            if (next != g_hid_queue_read) {
                g_hid_key_queue[g_hid_queue_write] = key;
                g_hid_queue_write = next;
            }
        }
    }
    for (uint8_t i = 0; i < 6; i++) g_hid_previous_keys[i] = report[i + 2];
}
