#include "regex.h"

#include <stdlib.h>
#include <string.h>

#include "libregexp.h"
#include "util.h"

struct Regex {
  uint8_t *bytecode;
  char *pattern;
  uint32_t *cps;
  size_t cps_len;
  bool unicode;
  bool ignore_case;
  int captures;  // with the whole match
  uint8_t **slots;
};

// Called by libregexp.

int lre_check_stack_overflow(void *opaque, size_t alloca_size) {
  (void)opaque;
  (void)alloca_size;
  return 0;
}

int lre_check_timeout(void *opaque) {
  (void)opaque;
  return 0;
}

void *lre_realloc(void *opaque, void *ptr, size_t size) {
  (void)opaque;
  if (size == 0) {
    free(ptr);
    return NULL;
  }
  return realloc(ptr, size);
}

Regex *regex_new(const uint32_t *pattern, size_t len, bool unicode,
                 bool ignore_case, char *error, size_t error_size) {
  // libregexp reads UTF-8 with the `u` flag, and otherwise UTF-16 code units
  // as three bytes each.
  Str source = {0};
  if (unicode) {
    utf8_encode(&source, pattern, len);
  } else {
    cesu8_encode(&source, pattern, len);
  }
  str_add(&source, "", 0);
  int flags = (unicode ? LRE_FLAG_UNICODE : 0) |
              (ignore_case ? LRE_FLAG_IGNORECASE : 0);
  int bytecode_len = 0;
  if (error_size) error[0] = 0;
  uint8_t *bytecode = lre_compile(&bytecode_len, error, (int)error_size,
                                  source.data, source.len, flags, NULL);
  str_free(&source);
  if (!bytecode) return NULL;

  Regex *re = xcalloc(1, sizeof *re);
  re->bytecode = bytecode;
  re->unicode = unicode;
  re->ignore_case = ignore_case;
  re->cps = xmalloc((len ? len : 1) * sizeof *re->cps);
  if (len) memcpy(re->cps, pattern, len * sizeof *pattern);
  re->cps_len = len;
  Str shown = {0};
  utf8_encode(&shown, pattern, len);
  re->pattern = xstrdup(str_cstr(&shown));
  str_free(&shown);
  re->captures = lre_get_capture_count(bytecode);
  re->slots = xcalloc((size_t)lre_get_alloc_count(bytecode) + 1,
                      sizeof *re->slots);
  return re;
}

Regex *regex_new_utf8(const char *pattern, bool unicode, bool ignore_case,
                      char *error, size_t error_size) {
  U32 cps = {0};
  utf8_decode(&cps, (const uint8_t *)pattern, strlen(pattern));
  Regex *re =
      regex_new(cps.data, cps.len, unicode, ignore_case, error, error_size);
  u32_free(&cps);
  return re;
}

void regex_free(Regex *re) {
  if (!re) return;
  free(re->bytecode);
  free(re->pattern);
  free(re->cps);
  free(re->slots);
  free(re);
}

const char *regex_pattern(const Regex *re) { return re->pattern; }

const uint32_t *regex_pattern_cps(const Regex *re, size_t *len) {
  *len = re->cps_len;
  return re->cps;
}

bool regex_ignores_case(const Regex *re) { return re->ignore_case; }

int regex_group_count(const Regex *re) { return re->captures - 1; }

bool regex_search(Regex *re, const uint16_t *text, int len, int from,
                  int *caps) {
  static const uint16_t empty[1] = {0};
  if (!text) text = empty;
  if (from < 0 || from > len) return false;
  const uint8_t *base = (const uint8_t *)text;
  if (lre_exec(re->slots, re->bytecode, base, from, len, 1, NULL) != 1) {
    return false;
  }
  for (int i = 0; i < re->captures; i++) {
    const uint8_t *start = re->slots[2 * i];
    const uint8_t *end = re->slots[2 * i + 1];
    if (start && end) {
      caps[2 * i] = (int)((start - base) / 2);
      caps[2 * i + 1] = (int)((end - base) / 2);
    } else {
      caps[2 * i] = caps[2 * i + 1] = -1;
    }
  }
  return true;
}

int regex_next_from(const Regex *re, const uint16_t *text, int len, int start,
                    int end) {
  if (end > start) return end;
  if (end >= len) return len + 1;
  // Step over a whole surrogate pair only with the `u` flag, as JavaScript
  // does.
  if (re->unicode && is_hi_surrogate(text[end]) && end + 1 < len &&
      is_lo_surrogate(text[end + 1])) {
    return end + 2;
  }
  return end + 1;
}

int regex_named_group(const Regex *re, const char *name, const int *caps) {
  const char *p = lre_get_groupnames(re->bytecode);
  if (!p) return -1;
  int first = -1;
  for (int i = 1; i < re->captures; i++) {
    if (*p && strcmp(p, name) == 0) {
      if (first < 0) first = i;
      if (caps[2 * i] >= 0) return i;
    }
    p += strlen(p) + LRE_GROUP_NAME_TRAILER_LEN;
  }
  return first;
}
