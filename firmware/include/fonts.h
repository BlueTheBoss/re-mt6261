#ifndef FONTS_H
#define FONTS_H

#include <stdint.h>

/* 6x8 monospace ASCII (' '..'~', 95 glyphs, 8 rows x 6 bits MSB-left) */
extern const uint8_t font_6x8[95][8];

/* 3x5 tiny font (' '..'_', 64 glyphs, 5 rows x 3 bits MSB-left) */
extern const uint8_t font_3x5[64][5];

/* 10x16 large pixel clock numerals ('0'..'9', ':'; 11 glyphs, 16 rows) */
extern const uint16_t font_clk_10x16[11][16];

const uint8_t *font_6x8_glyph(char c);
const uint8_t *font_3x5_glyph(char c);
const uint16_t *font_clk_glyph(char c);

#endif /* FONTS_H */
