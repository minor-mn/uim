#include "colors.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

// src/colors.g.c: config/color.json5
extern const char default_colors[];

struct Colors {
  Json5Entry *styles;
  size_t count, cap;
  char *error;
  char *cursor;
  char *search;
  char *search_current;
};

static Json5Entry *find(const Colors *colors, const char *key, size_t len) {
  for (size_t i = 0; i < colors->count; i++) {
    const char *k = colors->styles[i].key;
    if (strncmp(k, key, len) == 0 && k[len] == 0) return &colors->styles[i];
  }
  return NULL;
}

static int hex_pair(const char *s) {
  int value = 0;
  for (int i = 0; i < 2; i++) {
    char c = s[i];
    int d = c >= '0' && c <= '9'   ? c - '0'
            : c >= 'a' && c <= 'f' ? c - 'a' + 10
            : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                   : -1;
    if (d < 0) return -1;
    value = value * 16 + d;
  }
  return value;
}

static bool ends_with(const char *s, const char *suffix) {
  size_t n = strlen(s), m = strlen(suffix);
  return n >= m && strcmp(s + n - m, suffix) == 0;
}

/// Turns `#rrggbb` into the SGR parameters of that 24-bit color, as the
/// background color for keys ending in `.background`. NULL if it is not one.
static char *rgb(const char *key, const char *value) {
  if (strlen(value) != 7) return NULL;
  int r = hex_pair(value + 1), g = hex_pair(value + 3), b = hex_pair(value + 5);
  if (r < 0 || g < 0 || b < 0) return NULL;
  return xasprintf("%d;2;%d;%d;%d", ends_with(key, ".background") ? 48 : 38, r,
                   g, b);
}

/// Parses `text` into entries with `#rrggbb` turned into SGR parameters;
/// NULL with a message in `*error`.
static Json5Entry *parse(const char *text, size_t len, size_t *count,
                         char **error) {
  Json5Entry *entries = json5_parse(text, len, count, error);
  if (!entries) return NULL;
  for (size_t i = 0; i < *count; i++) {
    char *value = entries[i].value;
    if (!value || value[0] != '#') continue;
    char *sgr = rgb(entries[i].key, value);
    if (!sgr) {
      *error = xasprintf("\"%s\": \"%s\" is not a #rrggbb color",
                         entries[i].key, value);
      json5_free(entries, *count);
      return NULL;
    }
    free(value);
    entries[i].value = sgr;
  }
  return entries;
}

/// Sets the entries, which are then owned by `colors`; a later one replaces
/// an earlier one of the same key.
static void add_all(Colors *colors, Json5Entry *entries, size_t count) {
  for (size_t i = 0; i < count; i++) {
    Json5Entry *old = find(colors, entries[i].key, strlen(entries[i].key));
    if (old) {
      free(old->value);
      old->value = entries[i].value;
      free(entries[i].key);
      continue;
    }
    if (colors->count == colors->cap) {
      colors->cap = colors->cap ? colors->cap * 2 : 256;
      colors->styles =
          xrealloc(colors->styles, colors->cap * sizeof *colors->styles);
    }
    colors->styles[colors->count++] = entries[i];
  }
  free(entries);
}

static char *search_style(const Colors *colors, const char *prefix) {
  Str out = {0};
  static const char *const parts[] = {".foreground", ".background"};
  for (int i = 0; i < 2; i++) {
    char *key = xasprintf("%s%s", prefix, parts[i]);
    const Json5Entry *e = find(colors, key, strlen(key));
    free(key);
    if (!e || !e->value || !e->value[0]) continue;
    if (out.len) str_addc(&out, ';');
    str_adds(&out, e->value);
  }
  char *style = xstrdup(str_cstr(&out));
  str_free(&out);
  return style;
}

Colors *colors_load(void) {
  Colors *colors = xcalloc(1, sizeof *colors);
  size_t count = 0;
  char *error = NULL;
  Json5Entry *entries =
      parse(default_colors, strlen(default_colors), &count, &error);
  if (entries) add_all(colors, entries, count);
  free(error);

  const char *home = getenv("HOME");
  if (home) {
    char *path = xasprintf("%s/.config/uim/color.json5", home);
    size_t len;
    char *text = read_file(path, &len);
    if (text) {
      error = NULL;
      entries = parse(text, len, &count, &error);
      if (entries) {
        add_all(colors, entries, count);
      } else {
        colors->error = xasprintf("~/.config/uim/color.json5: %s", error);
        free(error);
      }
      free(text);
    } else if (errno != ENOENT && errno != ENOTDIR && errno != EISDIR) {
      colors->error =
          xasprintf("~/.config/uim/color.json5: %s", strerror(errno));
    }
    free(path);
  }
  colors->cursor = search_style(colors, "cursor");
  colors->search = search_style(colors, "search");
  colors->search_current = search_style(colors, "search.current");
  return colors;
}

const char *colors_error(const Colors *colors) { return colors->error; }

void colors_free(Colors *colors) {
  if (!colors) return;
  json5_free(colors->styles, colors->count);
  free(colors->error);
  free(colors->cursor);
  free(colors->search);
  free(colors->search_current);
  free(colors);
}

const char *colors_style_for(const Colors *colors, const char *name) {
  // Captures that are not about highlighting (Neovim spell checking).
  if (strcmp(name, "spell") == 0 || strcmp(name, "nospell") == 0) return NULL;
  if (name[0] == '_') return NULL;
  size_t len = strlen(name);
  for (;;) {
    const Json5Entry *e = find(colors, name, len);
    if (e && e->value) return e->value;
    size_t dot = len;
    while (dot > 0 && name[dot - 1] != '.') dot--;
    if (dot == 0) return "";
    len = dot - 1;
  }
}

const char *colors_search_style(const Colors *colors, bool current) {
  return current ? colors->search_current : colors->search;
}

const char *colors_cursor_style(const Colors *colors) {
  return colors->cursor;
}
