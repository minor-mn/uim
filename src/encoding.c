#include "encoding.h"

#include <stdlib.h>
#include <string.h>

// src/cp932.g.c
extern const uint16_t cp932_single[256];
extern const uint16_t cp932_double[60 * 189];

const char *encoding_label(TextEncoding encoding) {
  switch (encoding) {
    case ENC_UTF8: return "UTF-8";
    case ENC_UTF8_BOM: return "UTF-8 BOM";
    case ENC_UTF16LE: return "UTF-16LE";
    case ENC_UTF16BE: return "UTF-16BE";
    case ENC_UTF32LE: return "UTF-32LE";
    case ENC_UTF32BE: return "UTF-32BE";
    case ENC_CP932: return "CP932";
  }
  return "";
}

const char *line_ending_label(LineEnding ending) {
  return ending == EOL_CRLF ? "CRLF" : ending == EOL_CR ? "CR" : "LF";
}

const char *line_ending_text(LineEnding ending) {
  return ending == EOL_CRLF ? "\r\n" : ending == EOL_CR ? "\r" : "\n";
}

LineEnding detect_line_ending(const uint32_t *text, size_t len) {
  for (size_t i = 0; i < len; i++) {
    if (text[i] == '\n') return EOL_LF;
    if (text[i] == '\r') {
      return i + 1 < len && text[i + 1] == '\n' ? EOL_CRLF : EOL_CR;
    }
  }
  return EOL_LF;
}

/// Joins each high surrogate followed by a low one into one code point.
static void pair_surrogates(U32 *v) {
  size_t n = 0;
  for (size_t i = 0; i < v->len; i++) {
    uint32_t c = v->data[i];
    if (is_hi_surrogate(c) && i + 1 < v->len &&
        is_lo_surrogate(v->data[i + 1])) {
      c = 0x10000 + ((c - 0xd800) << 10) + (v->data[++i] - 0xdc00);
    }
    v->data[n++] = c;
  }
  v->len = n;
}

/// The text after the BOM, or false if a value is above U+10FFFF.
static bool decode_utf32(U32 *out, const uint8_t *b, size_t len, bool big) {
  for (size_t i = 4; i < len; i += 4) {
    uint32_t c = big ? (uint32_t)b[i] << 24 | (uint32_t)b[i + 1] << 16 |
                           (uint32_t)b[i + 2] << 8 | b[i + 3]
                     : (uint32_t)b[i + 3] << 24 | (uint32_t)b[i + 2] << 16 |
                           (uint32_t)b[i + 1] << 8 | b[i];
    if (c > 0x10ffff) {
      out->len = 0;
      return false;
    }
    u32_push(out, c);
  }
  pair_surrogates(out);
  return true;
}

/// The text after the BOM. Unpaired surrogates are kept as they are, so they
/// are written back unchanged.
static void decode_utf16(U32 *out, const uint8_t *b, size_t len, bool big) {
  U16 units = {0};
  for (size_t i = 2; i < len; i += 2) {
    u16_push(&units, big ? (uint16_t)(b[i] << 8 | b[i + 1])
                         : (uint16_t)(b[i + 1] << 8 | b[i]));
  }
  utf16_decode(out, units.data, units.len);
  u16_free(&units);
}

static bool starts(const uint8_t *b, size_t len, const char *bom, size_t n) {
  return len >= n && memcmp(b, bom, n) == 0;
}

/// UTF-16 or UTF-32 by its BOM, when the length is a whole number of units.
/// UTF-32LE is checked first, as its BOM starts with that of UTF-16LE.
/// False if there is no such BOM, or UTF-32 has a value that is not a
/// character.
static bool decode_wide(U32 *out, const uint8_t *b, size_t len,
                        TextEncoding *encoding) {
  if (len % 4 == 0) {
    if (starts(b, len, "\x00\x00\xfe\xff", 4)) {
      *encoding = ENC_UTF32BE;
      return decode_utf32(out, b, len, true);
    }
    if (starts(b, len, "\xff\xfe\x00\x00", 4)) {
      *encoding = ENC_UTF32LE;
      return decode_utf32(out, b, len, false);
    }
  }
  if (len % 2 == 0) {
    if (starts(b, len, "\xfe\xff", 2)) {
      *encoding = ENC_UTF16BE;
      decode_utf16(out, b, len, true);
      return true;
    }
    if (starts(b, len, "\xff\xfe", 2)) {
      *encoding = ENC_UTF16LE;
      decode_utf16(out, b, len, false);
      return true;
    }
  }
  return false;
}

static int lead_index(int b) {
  return b >= 0x81 && b <= 0x9f ? b - 0x81
         : b >= 0xe0 && b <= 0xfc ? b - 0xe0 + 31
         : -1;
}

static bool decode_cp932(U32 *out, const uint8_t *b, size_t len) {
  for (size_t i = 0; i < len; i++) {
    int lead = lead_index(b[i]);
    uint16_t u;
    if (lead < 0) {
      u = cp932_single[b[i]];
      if (u == 0 && b[i] != 0) goto fail;
    } else {
      if (i + 1 >= len) goto fail;
      int trail = b[++i];
      if (trail < 0x40 || trail > 0xfc) goto fail;
      u = cp932_double[lead * 189 + trail - 0x40];
      if (u == 0) goto fail;
    }
    u32_push(out, u);
  }
  return true;
fail:
  out->len = 0;
  return false;
}

/// Code point to CP932 bytes (one byte, or lead << 8 | trail); 0xffff for
/// none. For a character with several codes, the first in byte order, which
/// is what Windows (and Python's cp932) writes.
static const uint16_t *cp932_encode_table(void) {
  static uint16_t *table;
  if (table) return table;
  table = xmalloc(0x10000 * sizeof *table);
  memset(table, 0xff, 0x10000 * sizeof *table);
  for (int i = 0; i < 60 * 189; i++) {
    uint16_t u = cp932_double[i];
    if (u == 0 || table[u] != 0xffff) continue;
    int index = i / 189;
    int lead = index < 31 ? 0x81 + index : 0xe0 + index - 31;
    table[u] = (uint16_t)(lead << 8 | (0x40 + i % 189));
  }
  for (int b = 0; b < 256; b++) {
    uint16_t u = cp932_single[b];
    if ((u != 0 || b == 0) && lead_index(b) < 0 && table[u] == 0xffff) {
      table[u] = (uint16_t)b;
    }
  }
  return table;
}

static bool encode_cp932(Str *out, const uint32_t *text, size_t len) {
  const uint16_t *table = cp932_encode_table();
  for (size_t i = 0; i < len; i++) {
    if (text[i] > 0xffff) return false;
    uint16_t code = table[text[i]];
    if (code == 0xffff) return false;
    if (code > 0xff) str_addc(out, (char)(code >> 8));
    str_addc(out, (char)(code & 0xff));
  }
  return true;
}

TextEncoding decode_text(U32 *out, const uint8_t *b, size_t len) {
  TextEncoding wide;
  if (decode_wide(out, b, len, &wide)) return wide;
  if (starts(b, len, "\xef\xbb\xbf", 3)) {
    utf8_decode(out, b + 3, len - 3);
    return ENC_UTF8_BOM;
  }
  if (utf8_valid(b, len)) {
    utf8_decode(out, b, len);
    return ENC_UTF8;
  }
  if (decode_cp932(out, b, len)) return ENC_CP932;
  utf8_decode(out, b, len);
  return ENC_UTF8;
}

static void add_utf16(Str *out, const uint32_t *text, size_t len, bool big) {
  U16 units = {0};
  utf16_encode(&units, text, len);
  str_add(out, big ? "\xfe\xff" : "\xff\xfe", 2);
  for (size_t i = 0; i < units.len; i++) {
    uint16_t u = units.data[i];
    char pair[2] = {(char)(big ? u >> 8 : u & 0xff),
                    (char)(big ? u & 0xff : u >> 8)};
    str_add(out, pair, 2);
  }
  u16_free(&units);
}

static void add_utf32(Str *out, const uint32_t *text, size_t len, bool big) {
  // A high surrogate followed by a low one is one character.
  U32 runes = {0};
  u32_add(&runes, text, len);
  pair_surrogates(&runes);
  str_add(out, big ? "\x00\x00\xfe\xff" : "\xff\xfe\x00\x00", 4);
  for (size_t i = 0; i < runes.len; i++) {
    uint32_t c = runes.data[i];
    char b[4] = {(char)(c >> 24), (char)(c >> 16 & 0xff),
                 (char)(c >> 8 & 0xff), (char)(c & 0xff)};
    if (!big) {
      char t = b[0];
      b[0] = b[3];
      b[3] = t;
      t = b[1];
      b[1] = b[2];
      b[2] = t;
    }
    str_add(out, b, 4);
  }
  u32_free(&runes);
}

bool encode_text(Str *out, const uint32_t *text, size_t len,
                 TextEncoding encoding) {
  switch (encoding) {
    case ENC_UTF8:
      utf8_encode(out, text, len);
      return true;
    case ENC_UTF8_BOM:
      str_add(out, "\xef\xbb\xbf", 3);
      utf8_encode(out, text, len);
      return true;
    case ENC_UTF16LE:
    case ENC_UTF16BE:
      add_utf16(out, text, len, encoding == ENC_UTF16BE);
      return true;
    case ENC_UTF32LE:
    case ENC_UTF32BE:
      add_utf32(out, text, len, encoding == ENC_UTF32BE);
      return true;
    case ENC_CP932:
      return encode_cp932(out, text, len);
  }
  return false;
}
