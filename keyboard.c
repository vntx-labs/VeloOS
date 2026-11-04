#include "keyboard.h"
#include <stddef.h>
#include <stdint.h>

static int g_current_layout = LAYOUT_QWERTZ;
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
        if (!(inb_kbc_key(0x64) & 0x02)) return 1;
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
    [0x0D] = '`',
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
    [0x12] = 'E',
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

void init_keyboard(void) {
    keyboard_wait_input_clear();
    outb_kbc_key(0x64, 0xAD);

    for (uint32_t i = 0; i < 256; i++) {
        unsigned char status = inb_kbc_key(0x64);
        if (!(status & 0x01)) break;
        (void)inb_kbc_key(0x60);
    }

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

    keyboard_wait_input_clear();
    outb_kbc_key(0x64, 0xAE);
    keyboard_wait_input_clear();
    keyboard_drain();
}

void keyboard_drain(void) {
    for (uint32_t i = 0; i < 256; i++) {
        unsigned char status = inb_kbc_key(0x64);
        if (!(status & 0x01)) break;
        (void)inb_kbc_key(0x60);
    }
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

char poll_keyboard_ascii(void) {
    delete_active = 0;

    unsigned char stat = inb_kbc_key(0x64);
    if (!(stat & 0x01)) return 0;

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