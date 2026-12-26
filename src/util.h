// Memory, growable buffers and Unicode conversions.
#ifndef UIM_UTIL_H
#define UIM_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void *xmalloc(size_t size);
void *xcalloc(size_t count, size_t size);
void *xrealloc(void *p, size_t size);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
char *xasprintf(const char *format, ...)
    __attribute__((format(printf, 1, 2)));

/// Bytes. `data` is always followed by a NUL once anything was added.
typedef struct {
  char *data;
  size_t len, cap;
} Str;

void str_add(Str *s, const void *data, size_t len);
void str_adds(Str *s, const char *text);
void str_addc(Str *s, char c);
void str_addf(Str *s, const char *format, ...)
    __attribute__((format(printf, 2, 3)));
void str_spaces(Str *s, int count);
/// Adds a code point as UTF-8; a surrogate becomes U+FFFD.
void str_add_cp(Str *s, uint32_t cp);
void str_clear(Str *s);
void str_free(Str *s);
/// The contents as a C string ("" if nothing was added).
const char *str_cstr(Str *s);

/// Unicode code points.
typedef struct {
  uint32_t *data;
  size_t len, cap;
} U32;

void u32_push(U32 *v, uint32_t cp);
void u32_add(U32 *v, const uint32_t *data, size_t len);
void u32_free(U32 *v);

/// UTF-16 code units.
typedef struct {
  uint16_t *data;
  size_t len, cap;
} U16;

void u16_push(U16 *v, uint16_t unit);
void u16_add(U16 *v, const uint16_t *data, size_t len);
void u16_free(U16 *v);

static inline bool is_hi_surrogate(uint32_t c) { return c >= 0xd800 && c < 0xdc00; }
static inline bool is_lo_surrogate(uint32_t c) { return c >= 0xdc00 && c < 0xe000; }

/// Whether `data` is well-formed UTF-8.
bool utf8_valid(const uint8_t *data, size_t len);

/// Decodes UTF-8, replacing each ill-formed part by U+FFFD.
void utf8_decode(U32 *out, const uint8_t *data, size_t len);

/// Decodes the complete characters at the start of `data` and returns how
/// many bytes they took; the rest is the start of a character cut off at the
/// end, to be decoded with what follows.
size_t utf8_decode_stream(U32 *out, const uint8_t *data, size_t len);

/// Encodes code points as UTF-8. A high surrogate followed by a low one is
/// one character; other surrogates become U+FFFD.
void utf8_encode(Str *out, const uint32_t *cps, size_t len);

/// Number of bytes `utf8_encode` produces for `cps`.
size_t utf8_encoded_len(const uint32_t *cps, size_t len);

/// As utf8_encode, but with every code point above U+FFFF as two surrogates
/// of three bytes each (CESU-8).
void cesu8_encode(Str *out, const uint32_t *cps, size_t len);

void utf16_encode(U16 *out, const uint32_t *cps, size_t len);

/// Decodes UTF-16; unpaired surrogates are kept as they are.
void utf16_decode(U32 *out, const uint16_t *units, size_t len);

/// Whether this character is Unicode whitespace.
bool is_space_cp(uint32_t cp);

/// Reads a whole file; NULL (with errno set) if it cannot be read.
char *read_file(const char *path, size_t *len);

/// Writes `data` to `path`, replacing it, and syncs it if `sync`.
bool write_file(const char *path, const void *data, size_t len, bool sync);

/// Creates the directory of `path` and its parents.
bool make_parent_dirs(const char *path);

#endif
