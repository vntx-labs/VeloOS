#include "font.h"

#include <stdint.h>

extern const unsigned char g_console_psf_start[];
extern const unsigned char g_console_psf_end[];
extern const unsigned char g_ui_ttf_start[];
extern const unsigned char g_ui_ttf_end[];
extern const unsigned char *font_get_legacy_glyph(unsigned char code);

static int font_floor(float value);
static int font_ceil(float value);
static void *font_scratch_alloc(size_t size, void *userdata);
static void font_scratch_free(void *memory, void *userdata);

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_ifloor(x) font_floor(x)
#define STBTT_iceil(x) font_ceil(x)
#define STBTT_sqrt(x) __builtin_sqrtf(x)
#define STBTT_pow(x, y) __builtin_powf((x), (y))
#define STBTT_fabs(x) __builtin_fabsf(x)
#define STBTT_cos(x) __builtin_cosf(x)
#define STBTT_acos(x) __builtin_acosf(x)
#define STBTT_fmod(x, y) __builtin_fmodf((x), (y))
#define STBTT_malloc(x, u) font_scratch_alloc((x), (u))
#define STBTT_free(x, u) font_scratch_free((x), (u))
#define STBTT_assert(x) ((void)0)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "third_party/stb/stb_truetype.h"
#pragma GCC diagnostic pop

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t header_size;
    uint32_t flags;
    uint32_t glyph_count;
    uint32_t glyph_size;
    uint32_t height;
    uint32_t width;
} Psf2Header;

static stbtt_fontinfo g_ui_font;
static int g_font_state;
static unsigned char g_font_scratch[256 * 1024];
static size_t g_font_scratch_used;
static volatile int g_font_scratch_lock;

static void *font_scratch_alloc(size_t size, void *userdata) {
    (void)userdata;
    size = (size + 15U) & ~(size_t)15U;
    if (size > sizeof(g_font_scratch) - g_font_scratch_used) return 0;
    void *result = &g_font_scratch[g_font_scratch_used];
    g_font_scratch_used += size;
    return result;
}

static void font_scratch_free(void *memory, void *userdata) {
    (void)memory;
    (void)userdata;
}

static int font_floor(float value) {
    int result = (int)value;
    return (float)result > value ? result - 1 : result;
}

static int font_ceil(float value) {
    int result = (int)value;
    return (float)result < value ? result + 1 : result;
}

static const Psf2Header *console_header(void) {
    const unsigned char *font = g_console_psf_start;
    size_t size = (size_t)(g_console_psf_end - g_console_psf_start);
    if (size < sizeof(Psf2Header)) return 0;

    const Psf2Header *header = (const Psf2Header *)font;
    if (header->magic != 0x864AB572U || header->version != 0 ||
        header->header_size < sizeof(Psf2Header) ||
        header->header_size > size ||
        header->glyph_count < 256 || header->width != FONT_WIDTH ||
        header->height != FONT_HEIGHT ||
        header->glyph_size < FONT_HEIGHT ||
        header->glyph_count > (size - header->header_size) / header->glyph_size) {
        return 0;
    }
    return header;
}

const unsigned char *font_get_glyph(unsigned char code) {
    static const unsigned char euro_glyph[FONT_HEIGHT] = {
        0x00, 0x1C, 0x36, 0x60, 0xC0, 0xFE, 0xC0, 0xFC,
        0x60, 0x36, 0x1C, 0x00, 0x00, 0x00, 0x00, 0x00
    };

    if (code == 0x9F) return euro_glyph;
    const Psf2Header *header = console_header();
    if (!header) return font_get_legacy_glyph(code);

    return g_console_psf_start + header->header_size +
           (size_t)code * header->glyph_size;
}

int font_init(void) {
    if (g_font_state == 1) return 1;
    if (g_font_state == -1) return 0;

    if (!console_header()) {
        g_font_state = -1;
        return 0;
    }

    size_t font_size = (size_t)(g_ui_ttf_end - g_ui_ttf_start);
    if (!font_size || font_size > 0x7FFFFFFFU) {
        g_font_state = -1;
        return 0;
    }
    int offset = stbtt_GetFontOffsetForIndex(g_ui_ttf_start, 0);
    if (offset < 0 ||
        !stbtt_InitFont(&g_ui_font, g_ui_ttf_start, offset)) {
        g_font_state = -1;
        return 0;
    }
    g_font_state = 1;
    return 1;
}

static float font_scale(int pixel_height) {
    if (!font_init() || pixel_height < 1 ||
        pixel_height > FONT_MAX_PIXEL_HEIGHT) return 0;
    return stbtt_ScaleForPixelHeight(&g_ui_font, (float)pixel_height);
}

int font_ttf_line_metrics(int pixel_height, int *ascent, int *line_height) {
    float scale = font_scale(pixel_height);
    if (!scale) return 0;

    int font_ascent, font_descent, line_gap;
    stbtt_GetFontVMetrics(&g_ui_font, &font_ascent, &font_descent, &line_gap);
    if (ascent) *ascent = (int)(font_ascent * scale + 0.5f);
    if (line_height) {
        int height = (int)((font_ascent - font_descent + line_gap) * scale + 0.5f);
        *line_height = height > 0 ? height : pixel_height;
    }
    return 1;
}

int font_ttf_glyph(uint32_t codepoint, int pixel_height,
                   unsigned char *bitmap, size_t capacity,
                   FontGlyphMetrics *metrics) {
    if (!bitmap || !metrics) return 0;
    float scale = font_scale(pixel_height);
    if (!scale) return 0;
    if (codepoint == 0x9F) codepoint = 0x20AC;

    if (!stbtt_FindGlyphIndex(&g_ui_font, (int)codepoint))
        codepoint = 0xFFFD;
    int x0, y0, x1, y1;
    stbtt_GetCodepointBitmapBox(&g_ui_font, (int)codepoint, scale, scale,
                               &x0, &y0, &x1, &y1);
    int width = x1 - x0;
    int height = y1 - y0;
    if (width < 0 || height < 0 || width > FONT_MAX_GLYPH_WIDTH ||
        height > FONT_MAX_PIXEL_HEIGHT ||
        (size_t)width * (size_t)height > capacity) return 0;

    int advance, bearing;
    stbtt_GetCodepointHMetrics(&g_ui_font, (int)codepoint, &advance, &bearing);
    metrics->width = width;
    metrics->height = height;
    metrics->x_offset = x0;
    metrics->y_offset = y0;
    metrics->advance = (int)(advance * scale + 0.5f);

    if (width && height) {
        for (size_t i = 0; i < (size_t)width * (size_t)height; i++)
            bitmap[i] = 0;
        if (__sync_lock_test_and_set(&g_font_scratch_lock, 1)) return 1;
        g_font_scratch_used = 0;
        stbtt_MakeCodepointBitmap(&g_ui_font, bitmap, width, height, width,
                                  scale, scale, (int)codepoint);
        __sync_lock_release(&g_font_scratch_lock);
    }
    return 1;
}

int font_ttf_kerning(uint32_t left, uint32_t right, int pixel_height) {
    float scale = font_scale(pixel_height);
    if (!scale) return 0;
    int adjustment = stbtt_GetCodepointKernAdvance(&g_ui_font, (int)left,
                                                   (int)right);
    return (int)(adjustment * scale + (adjustment >= 0 ? 0.5f : -0.5f));
}

uint32_t font_utf8_next(const char **text) {
    const unsigned char *s = (const unsigned char *)*text;
    if (!s || !*s) return 0;

    uint32_t codepoint = s[0];
    if (s[0] < 0x80) {
        *text += 1;
        return codepoint;
    }

    int length = 0;
    if (s[0] >= 0xC2 && s[0] <= 0xDF) {
        codepoint = s[0] & 0x1F;
        length = 2;
    } else if (s[0] >= 0xE0 && s[0] <= 0xEF) {
        codepoint = s[0] & 0x0F;
        length = 3;
    } else if (s[0] >= 0xF0 && s[0] <= 0xF4) {
        codepoint = s[0] & 0x07;
        length = 4;
    } else {
        *text += 1;
        return s[0];
    }

    uint32_t minimum = length == 2 ? 0x80 : (length == 3 ? 0x800 : 0x10000);
    for (int i = 1; i < length; i++) {
        if (!s[i] || (s[i] & 0xC0) != 0x80) {
            *text += 1;
            return 0xFFFD;
        }
        codepoint = (codepoint << 6) | (s[i] & 0x3F);
    }
    if (codepoint < minimum || codepoint > 0x10FFFF ||
        (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
        *text += length;
        return 0xFFFD;
    }
    *text += length;
    return codepoint;
}
