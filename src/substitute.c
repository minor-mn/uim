#include "substitute.h"

#include <stdlib.h>
#include <string.h>

/// Regex characters that keep their backslash when escaping the delimiter,
/// so that they stay literal.
static const char syntax[] = "^$\\.*+?()[]{}|/";

static Regex *command_regex(void) {
  static Regex *re;
  if (!re) {
    char error[64];
    re = regex_new_utf8(
        "^(?:(%)|(\\d+|\\.|\\$)(?:,(\\d+|\\.|\\$))?)?s(?:ubstitute)?"
        "([^\\w\\s\\\\\"|])(.*)$",
        false, false, error, sizeof error);
  }
  return re;
}

static char *ascii_copy(const uint16_t *text, int start, int end) {
  char *s = xmalloc((size_t)(end - start) + 1);
  for (int i = start; i < end; i++) s[i - start] = (char)text[i];
  s[end - start] = 0;
  return s;
}

/// Splits `text` at unescaped `delim`s into the pattern, the replacement and
/// the flags; missing parts are empty. A backslash escapes `delim` (and, in
/// the replacement, a backslash).
static void split(const uint16_t *text, int len, uint16_t delim, U16 parts[3]) {
  bool delim_is_syntax = delim < 0x80 && strchr(syntax, (int)delim) != NULL;
  int part = 0;
  for (int i = 0; i < len; i++) {
    uint16_t ch = text[i];
    if (part < 2 && ch == '\\' && i + 1 < len) {
      uint16_t next = text[++i];
      if (part == 0) {
        // Pattern: keep escapes for the regex.
        if (next != delim || delim_is_syntax) u16_push(&parts[part], ch);
        u16_push(&parts[part], next);
      } else {
        // Replacement.
        if (next != delim && next != '\\') u16_push(&parts[part], ch);
        u16_push(&parts[part], next);
      }
    } else if (part < 2 && ch == delim) {
      part++;
    } else {
      u16_push(&parts[part], ch);
    }
  }
}

int substitute_parse(const uint16_t *cmd, int len, Substitute **out,
                     char **error) {
  Regex *re = command_regex();
  int caps[12];
  if (!re || !regex_search(re, cmd, len, 0, caps)) return 0;
  uint16_t delim = cmd[caps[8]];
  U16 parts[3] = {{0}, {0}, {0}};
  split(cmd + caps[10], caps[11] - caps[10], delim, parts);

  bool global = false, ignore_case = false;
  for (size_t i = 0; i < parts[2].len; i++) {
    uint16_t f = parts[2].data[i];
    if (f == 'g') {
      global = true;
    } else if (f == 'i') {
      ignore_case = true;
    } else {
      U32 cps = {0};
      Str flags = {0};
      utf16_decode(&cps, parts[2].data, parts[2].len);
      utf8_encode(&flags, cps.data, cps.len);
      *error = xasprintf("E488: Trailing characters: %s", str_cstr(&flags));
      u32_free(&cps);
      str_free(&flags);
      for (int p = 0; p < 3; p++) u16_free(&parts[p]);
      return -1;
    }
  }

  Substitute *sub = xcalloc(1, sizeof *sub);
  if (caps[2] >= 0) {
    sub->has_range = true;
    sub->whole = true;
  } else if (caps[4] >= 0) {
    sub->has_range = true;
    sub->first = ascii_copy(cmd, caps[4], caps[5]);
    if (caps[6] >= 0) sub->last = ascii_copy(cmd, caps[6], caps[7]);
  }
  U32 pattern = {0};
  utf16_decode(&pattern, parts[0].data, parts[0].len);
  sub->pattern = pattern.data;
  sub->pattern_len = pattern.len;
  sub->replacement = parts[1].data;
  sub->replacement_len = (int)parts[1].len;
  sub->global = global;
  sub->ignore_case = ignore_case;
  u16_free(&parts[0]);
  u16_free(&parts[2]);
  *out = sub;
  return 1;
}

void substitute_free(Substitute *sub) {
  if (!sub) return;
  free(sub->first);
  free(sub->last);
  free(sub->pattern);
  free(sub->replacement);
  free(sub);
}

static void add_group(U16 *out, const uint16_t *text, const int *caps, int g) {
  if (caps[2 * g] < 0) return;
  u16_add(out, text + caps[2 * g], (size_t)(caps[2 * g + 1] - caps[2 * g]));
}

void substitute_expand(const Substitute *sub, const Regex *re,
                       const uint16_t *text, const int *caps, U16 *out) {
  const uint16_t *r = sub->replacement;
  int len = sub->replacement_len;
  int groups = regex_group_count(re);
  for (int i = 0; i < len; i++) {
    uint16_t ch = r[i];
    if (ch != '$' || i + 1 >= len) {
      u16_push(out, ch);
      continue;
    }
    uint16_t next = r[i + 1];
    int d1 = next >= '0' && next <= '9' ? next - '0' : -1;
    if (next == '$') {
      u16_push(out, '$');
      i++;
    } else if (next == '&') {
      add_group(out, text, caps, 0);
      i++;
    } else if (d1 >= 0) {
      // Two digits if that group exists, as in JavaScript.
      int d2 = i + 2 < len && r[i + 2] >= '0' && r[i + 2] <= '9'
                   ? r[i + 2] - '0'
                   : -1;
      int two = d2 < 0 ? 0 : d1 * 10 + d2;
      if (two >= 1 && two <= groups) {
        add_group(out, text, caps, two);
        i += 2;
      } else if (d1 >= 1 && d1 <= groups) {
        add_group(out, text, caps, d1);
        i++;
      } else {
        u16_push(out, ch);
      }
    } else if (next == '<') {
      int close = -1;
      for (int j = i + 2; j < len; j++) {
        if (r[j] == '>') {
          close = j;
          break;
        }
      }
      int group = -1;
      if (close >= 0) {
        U32 cps = {0};
        Str name = {0};
        utf16_decode(&cps, r + i + 2, (size_t)(close - i - 2));
        utf8_encode(&name, cps.data, cps.len);
        group = regex_named_group(re, str_cstr(&name), caps);
        u32_free(&cps);
        str_free(&name);
      }
      if (group >= 0) {
        add_group(out, text, caps, group);
        i = close;
      } else {
        u16_push(out, ch);
      }
    } else {
      u16_push(out, ch);
    }
  }
}
