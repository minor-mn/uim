// The part of JSON5 that color.json5 is written in.
#include <stdlib.h>
#include <string.h>

#include "colors.h"
#include "util.h"

typedef struct {
  const char *p;
  const char *end;
  const char *start;
  char *error;
} Parser;

static void fail(Parser *ps, const char *message) {
  if (ps->error) return;
  int line = 1;
  for (const char *q = ps->start; q < ps->p && q < ps->end; q++) {
    if (*q == '\n') line++;
  }
  ps->error = xasprintf("line %d: %s", line, message);
}

/// Skips white space and comments.
static void skip(Parser *ps) {
  while (ps->p < ps->end) {
    unsigned char c = (unsigned char)*ps->p;
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' ||
        c == '\f') {
      ps->p++;
    } else if (c == 0xc2 && ps->p + 1 < ps->end &&
               (unsigned char)ps->p[1] == 0xa0) {
      ps->p += 2;  // no-break space
    } else if (c == 0xef && ps->p + 2 < ps->end &&
               (unsigned char)ps->p[1] == 0xbb &&
               (unsigned char)ps->p[2] == 0xbf) {
      ps->p += 3;  // BOM
    } else if (c == '/' && ps->p + 1 < ps->end && ps->p[1] == '/') {
      while (ps->p < ps->end && *ps->p != '\n' && *ps->p != '\r') ps->p++;
    } else if (c == '/' && ps->p + 1 < ps->end && ps->p[1] == '*') {
      const char *q = ps->p + 2;
      while (q + 1 < ps->end && !(q[0] == '*' && q[1] == '/')) q++;
      if (q + 1 >= ps->end) {
        fail(ps, "unterminated comment");
        ps->p = ps->end;
        return;
      }
      ps->p = q + 2;
    } else {
      return;
    }
  }
}

static int hex_value(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

/// Reads `count` hex digits; -1 if they are not there.
static long hex(Parser *ps, int count) {
  if (ps->end - ps->p < count) return -1;
  long value = 0;
  for (int i = 0; i < count; i++) {
    int d = hex_value(ps->p[i]);
    if (d < 0) return -1;
    value = value * 16 + d;
  }
  ps->p += count;
  return value;
}

/// A string in double or single quotes; NULL after an error.
static char *string(Parser *ps) {
  char quote = *ps->p++;
  Str out = {0};
  str_add(&out, "", 0);
  for (;;) {
    if (ps->p >= ps->end || *ps->p == '\n' || *ps->p == '\r') {
      fail(ps, "unterminated string");
      str_free(&out);
      return NULL;
    }
    char c = *ps->p++;
    if (c == quote) break;
    if (c != '\\') {
      str_addc(&out, c);
      continue;
    }
    if (ps->p >= ps->end) continue;
    c = *ps->p++;
    switch (c) {
      case 'b': str_addc(&out, '\b'); break;
      case 'f': str_addc(&out, '\f'); break;
      case 'n': str_addc(&out, '\n'); break;
      case 'r': str_addc(&out, '\r'); break;
      case 't': str_addc(&out, '\t'); break;
      case 'v': str_addc(&out, '\v'); break;
      case '0': str_addc(&out, '\0'); break;
      case '\r':
        // A line continuation.
        if (ps->p < ps->end && *ps->p == '\n') ps->p++;
        break;
      case '\n': break;
      case 'x':
      case 'u': {
        long value = hex(ps, c == 'x' ? 2 : 4);
        if (value < 0) {
          fail(ps, "invalid escape in a string");
          str_free(&out);
          return NULL;
        }
        // A surrogate pair written as two escapes.
        if (value >= 0xd800 && value < 0xdc00 && ps->end - ps->p >= 6 &&
            ps->p[0] == '\\' && ps->p[1] == 'u') {
          const char *saved = ps->p;
          ps->p += 2;
          long low = hex(ps, 4);
          if (low >= 0xdc00 && low < 0xe000) {
            value = 0x10000 + ((value - 0xd800) << 10) + (low - 0xdc00);
          } else {
            ps->p = saved;
          }
        }
        str_add_cp(&out, (uint32_t)value);
        break;
      }
      default: str_addc(&out, c);
    }
  }
  return out.data;
}

static bool is_identifier_char(unsigned char c, bool first) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
         c == '$' || c >= 0x80 || (!first && c >= '0' && c <= '9');
}

/// A key: a string or an identifier; NULL after an error.
static char *key(Parser *ps) {
  if (*ps->p == '"' || *ps->p == '\'') return string(ps);
  const char *start = ps->p;
  while (ps->p < ps->end &&
         is_identifier_char((unsigned char)*ps->p, ps->p == start)) {
    ps->p++;
  }
  if (ps->p == start) {
    fail(ps, "expected a key");
    return NULL;
  }
  return xstrndup(start, (size_t)(ps->p - start));
}

static bool word(Parser *ps, const char *text) {
  size_t n = strlen(text);
  if ((size_t)(ps->end - ps->p) < n || memcmp(ps->p, text, n) != 0) {
    return false;
  }
  if (ps->p + n < ps->end && is_identifier_char((unsigned char)ps->p[n], false)) {
    return false;
  }
  ps->p += n;
  return true;
}

Json5Entry *json5_parse(const char *text, size_t len, size_t *count,
                        char **error) {
  Parser ps = {text, text + len, text, NULL};
  Json5Entry *entries = NULL;
  size_t n = 0, cap = 0;

  skip(&ps);
  if (!ps.error && (ps.p >= ps.end || *ps.p != '{')) {
    fail(&ps, "expected an object");
  }
  if (!ps.error) ps.p++;
  while (!ps.error) {
    skip(&ps);
    if (ps.error) break;
    if (ps.p >= ps.end) {
      fail(&ps, "expected }");
      break;
    }
    if (*ps.p == '}') {
      ps.p++;
      skip(&ps);
      if (!ps.error && ps.p < ps.end) fail(&ps, "unexpected text after }");
      break;
    }
    char *k = key(&ps);
    if (!k) break;
    if (n == cap) {
      cap = cap ? cap * 2 : 64;
      entries = xrealloc(entries, cap * sizeof *entries);
    }
    entries[n++] = (Json5Entry){k, NULL};
    skip(&ps);
    if (ps.error) break;
    if (ps.p >= ps.end || *ps.p != ':') {
      fail(&ps, "expected :");
      break;
    }
    ps.p++;
    skip(&ps);
    if (ps.error) break;
    if (ps.p < ps.end && (*ps.p == '"' || *ps.p == '\'')) {
      entries[n - 1].value = string(&ps);
      if (!entries[n - 1].value) break;
    } else if (!word(&ps, "null")) {
      char *message = xasprintf("\"%s\" must be a string or null", k);
      fail(&ps, message);
      free(message);
      break;
    }
    skip(&ps);
    if (ps.error) break;
    if (ps.p < ps.end && *ps.p == ',') {
      ps.p++;
    } else if (ps.p >= ps.end || *ps.p != '}') {
      fail(&ps, "expected , or }");
    }
  }

  if (ps.error) {
    json5_free(entries, n);
    *error = ps.error;
    return NULL;
  }
  *count = n;
  if (!entries) entries = xmalloc(sizeof *entries);
  return entries;
}

void json5_free(Json5Entry *entries, size_t count) {
  for (size_t i = 0; i < count; i++) {
    free(entries[i].key);
    free(entries[i].value);
  }
  free(entries);
}
