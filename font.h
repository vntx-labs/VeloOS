#ifndef FONT_H
#define FONT_H

#include <stddef.h>
#include <stdint.h>

#define FONT_WIDTH   8
#define FONT_HEIGHT  16
#define FONT_GLYPH_BYTES FONT_HEIGHT
#define FONT_SCALE_LARGE 2
#define FONT_MAX_PIXEL_HEIGHT 64
#define FONT_MAX_GLYPH_WIDTH 64

typedef struct {
    int width;
    int height;
    int x_offset;
    int y_offset;
    int advance;
} FontGlyphMetrics;

extern const unsigned char fontdata_8x16[4096];
const unsigned char *font_get_glyph(unsigned char code);
int font_init(void);
int font_ttf_line_metrics(int pixel_height, int *ascent, int *line_height);
int font_ttf_glyph(uint32_t codepoint, int pixel_height,
                   unsigned char *bitmap, size_t capacity,
                   FontGlyphMetrics *metrics);
int font_ttf_kerning(uint32_t left, uint32_t right, int pixel_height);
uint32_t font_utf8_next(const char **text);

#endif /* FONT_H */