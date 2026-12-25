// Display width helpers. Columns are counted in terminal cells.
#ifndef UIM_WIDTH_H
#define UIM_WIDTH_H

#include <stdint.h>

#include "util.h"

/// Cells a tab takes, wherever it is (not up to the next tab stop).
#define TAB_WIDTH 4

/// Width in cells of a code point.
int cell_width(uint32_t cp);

/// Adds the text drawn for `cp` occupying `width` cells.
void add_glyph(Str *out, uint32_t cp, int width);

/// Display column where the code point at index `col` of the line starts.
int disp_col(const uint32_t *line, int len, int col);

/// Index of the code point of the line covering display column `want`.
int col_at_disp(const uint32_t *line, int len, int want);

int text_width(const uint32_t *text, int len);

/// Adds as much of the text as fits in `cols` cells and returns its width.
int add_fitted(Str *out, const uint32_t *text, int len, int cols);

#endif
