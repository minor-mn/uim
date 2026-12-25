#include "width.h"

static bool is_zero_width(uint32_t r) {
  return (r >= 0x0300 && r <= 0x036f) || (r >= 0x200b && r <= 0x200f) ||
         (r >= 0x3099 && r <= 0x309a) || (r >= 0xfe00 && r <= 0xfe0f);
}

static bool is_wide(uint32_t r) {
  return (r >= 0x1100 && r <= 0x115f) || (r >= 0x2e80 && r <= 0x303e) ||
         (r >= 0x3041 && r <= 0x33ff) || (r >= 0x3400 && r <= 0x4dbf) ||
         (r >= 0x4e00 && r <= 0x9fff) || (r >= 0xa000 && r <= 0xa4cf) ||
         (r >= 0xac00 && r <= 0xd7a3) || (r >= 0xf900 && r <= 0xfaff) ||
         (r >= 0xfe30 && r <= 0xfe4f) || (r >= 0xff00 && r <= 0xff60) ||
         (r >= 0xffe0 && r <= 0xffe6) || (r >= 0x1f300 && r <= 0x1f64f) ||
         (r >= 0x1f900 && r <= 0x1f9ff) || (r >= 0x20000 && r <= 0x3fffd);
}

int cell_width(uint32_t cp) {
  if (cp == 0x09) return TAB_WIDTH;
  if (cp < 0x20 || cp == 0x7f) return 2;  // shown as ^X
  if (is_zero_width(cp)) return 0;
  return is_wide(cp) ? 2 : 1;
}

void add_glyph(Str *out, uint32_t cp, int width) {
  if (cp == 0x09) {
    str_spaces(out, width);
  } else if (cp < 0x20 || cp == 0x7f) {
    str_addc(out, '^');
    str_addc(out, (char)(cp ^ 0x40));
  } else {
    str_add_cp(out, cp);
  }
}

int disp_col(const uint32_t *line, int len, int col) {
  int d = 0;
  for (int i = 0; i < col && i < len; i++) d += cell_width(line[i]);
  return d;
}

int col_at_disp(const uint32_t *line, int len, int want) {
  int d = 0;
  for (int i = 0; i < len; i++) {
    int w = cell_width(line[i]);
    if (want < d + w) return i;
    d += w;
  }
  return len == 0 ? 0 : len - 1;
}

int text_width(const uint32_t *text, int len) {
  int d = 0;
  for (int i = 0; i < len; i++) d += cell_width(text[i]);
  return d;
}

int add_fitted(Str *out, const uint32_t *text, int len, int cols) {
  int d = 0;
  for (int i = 0; i < len; i++) {
    int w = cell_width(text[i]);
    if (d + w > cols) break;
    add_glyph(out, text[i], w);
    d += w;
  }
  return d;
}
