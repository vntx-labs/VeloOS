#ifndef FONT_H
#define FONT_H

#define FONT_WIDTH   8
#define FONT_HEIGHT  16
#define FONT_GLYPH_BYTES FONT_HEIGHT
#define FONT_SCALE_LARGE 2

/* Kompakte Konsolenschrift; optionale Skalierung fuer hervorgehobene UI-Texte. */
extern const unsigned char fontdata_8x16[4096];

#endif /* FONT_H */