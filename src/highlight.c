#include "highlight.h"

#include <stdlib.h>
#include <string.h>

#include "regex.h"
#include "util.h"

typedef enum { PRED_MATCH, PRED_NOT_MATCH, PRED_EQ, PRED_NOT_EQ, PRED_ANY_OF } PredicateKind;

/// A test on the text of one capture, such as `(#match? @name "^[A-Z]")`.
typedef struct {
  uint32_t capture_id;
  PredicateKind kind;
  Regex *regex;
  const char **values;
  uint32_t *value_lens;
  uint32_t value_count;
} Predicate;

typedef struct {
  Predicate *predicates;
  uint32_t count;
  /// A pattern with `(#is-not? local)`. uim does not track local variables,
  /// so these patterns never apply and more general ones take over.
  bool disabled;
} Pattern;

struct Highlighter {
  TSParser *parser;
  TSQuery *query;
  TSQueryCursor *cursor;
  const char **capture_styles;
  Pattern *patterns;
  TSTree *tree;
  char *text;
  size_t text_len;
};

static bool is_string(const TSQueryPredicateStep *step) {
  return step->type == TSQueryPredicateStepTypeString;
}

static bool value_is(const TSQuery *query, const TSQueryPredicateStep *step,
                     const char *text) {
  uint32_t len;
  const char *value = ts_query_string_value_for_id(query, step->value_id, &len);
  return len == strlen(text) && memcmp(value, text, len) == 0;
}

static void add_predicate(Pattern *pattern, Predicate predicate) {
  pattern->predicates = xrealloc(
      pattern->predicates, (pattern->count + 1) * sizeof *pattern->predicates);
  pattern->predicates[pattern->count++] = predicate;
}

/// Collects the `#match?`, `#not-match?`, `#eq?`, `#not-eq?` and `#any-of?`
/// predicates comparing a capture with strings, and notes `#is-not? local`.
/// Other predicates are ignored.
static void parse_predicates(Highlighter *h, uint32_t index) {
  Pattern *pattern = &h->patterns[index];
  uint32_t count;
  const TSQueryPredicateStep *steps =
      ts_query_predicates_for_pattern(h->query, index, &count);
  uint32_t start = 0;
  for (uint32_t i = 0; i < count; i++) {
    if (steps[i].type != TSQueryPredicateStepTypeDone) continue;
    const TSQueryPredicateStep *args = steps + start;
    uint32_t n = i - start;
    start = i + 1;

    bool strings_after = true;
    for (uint32_t k = 2; k < n; k++) strings_after &= is_string(&args[k]);
    if (n == 2 && is_string(&args[0]) && is_string(&args[1]) &&
        value_is(h->query, &args[0], "is-not?")) {
      pattern->disabled = true;
      continue;
    }
    if (n < 3 || !is_string(&args[0]) ||
        args[1].type != TSQueryPredicateStepTypeCapture || !strings_after) {
      continue;
    }

    Predicate p = {.capture_id = args[1].value_id, .value_count = n - 2};
    if (value_is(h->query, &args[0], "match?") && n == 3) {
      p.kind = PRED_MATCH;
    } else if (value_is(h->query, &args[0], "not-match?") && n == 3) {
      p.kind = PRED_NOT_MATCH;
    } else if (value_is(h->query, &args[0], "eq?") && n == 3) {
      p.kind = PRED_EQ;
    } else if (value_is(h->query, &args[0], "not-eq?") && n == 3) {
      p.kind = PRED_NOT_EQ;
    } else if (value_is(h->query, &args[0], "any-of?")) {
      p.kind = PRED_ANY_OF;
    } else {
      continue;
    }
    p.values = xmalloc(p.value_count * sizeof *p.values);
    p.value_lens = xmalloc(p.value_count * sizeof *p.value_lens);
    for (uint32_t k = 0; k < p.value_count; k++) {
      p.values[k] = ts_query_string_value_for_id(
          h->query, args[k + 2].value_id, &p.value_lens[k]);
    }
    if (p.kind == PRED_MATCH || p.kind == PRED_NOT_MATCH) {
      U32 source = {0};
      char error[64];
      utf8_decode(&source, (const uint8_t *)p.values[0], p.value_lens[0]);
      p.regex =
          regex_new(source.data, source.len, false, false, error, sizeof error);
      u32_free(&source);
      // A pattern whose test cannot be made never applies.
      if (!p.regex) pattern->disabled = true;
    }
    add_predicate(pattern, p);
  }
}

static Highlighter *highlighter_new(const Language *language,
                                    const Colors *colors) {
  const TSLanguage *ts_language = language->load();
  uint32_t error_offset;
  TSQueryError error_type;
  TSQuery *query =
      ts_query_new(ts_language, language->highlights,
                   (uint32_t)strlen(language->highlights), &error_offset,
                   &error_type);
  if (!query) return NULL;

  Highlighter *h = xcalloc(1, sizeof *h);
  h->parser = ts_parser_new();
  ts_parser_set_language(h->parser, ts_language);
  h->query = query;
  h->cursor = ts_query_cursor_new();

  uint32_t captures = ts_query_capture_count(query);
  h->capture_styles = xcalloc(captures, sizeof *h->capture_styles);
  for (uint32_t i = 0; i < captures; i++) {
    uint32_t len;
    const char *name = ts_query_capture_name_for_id(query, i, &len);
    char *copy = xstrndup(name, len);
    h->capture_styles[i] = colors_style_for(colors, copy);
    free(copy);
  }
  uint32_t patterns = ts_query_pattern_count(query);
  h->patterns = xcalloc(patterns, sizeof *h->patterns);
  for (uint32_t i = 0; i < patterns; i++) parse_predicates(h, i);
  return h;
}

Highlighter *highlighter_for_path(const char *path, const Colors *colors) {
  const Language *language = path ? language_for_path(path) : NULL;
  return language ? highlighter_new(language, colors) : NULL;
}

void highlighter_free(Highlighter *h) {
  if (!h) return;
  uint32_t patterns = ts_query_pattern_count(h->query);
  for (uint32_t i = 0; i < patterns; i++) {
    Pattern *pattern = &h->patterns[i];
    for (uint32_t k = 0; k < pattern->count; k++) {
      regex_free(pattern->predicates[k].regex);
      free(pattern->predicates[k].values);
      free(pattern->predicates[k].value_lens);
    }
    free(pattern->predicates);
  }
  free(h->patterns);
  free(h->capture_styles);
  if (h->tree) ts_tree_delete(h->tree);
  free(h->text);
  ts_query_cursor_delete(h->cursor);
  ts_query_delete(h->query);
  ts_parser_delete(h->parser);
  free(h);
}

static TSPoint point_at(const char *text, size_t offset) {
  uint32_t row = 0;
  size_t line_start = 0;
  for (size_t i = 0; i < offset; i++) {
    if (text[i] == '\n') {
      row++;
      line_start = i + 1;
    }
  }
  return (TSPoint){row, (uint32_t)(offset - line_start)};
}

/// Tells the old tree which byte range changed between the old text and
/// the new one.
static void edit_tree(Highlighter *h, const char *text, size_t len) {
  const char *old = h->text;
  size_t old_len = h->text_len;
  size_t limit = old_len < len ? old_len : len;
  size_t prefix = 0;
  while (prefix < limit && old[prefix] == text[prefix]) prefix++;
  size_t suffix = 0;
  while (suffix < limit - prefix &&
         old[old_len - 1 - suffix] == text[len - 1 - suffix]) {
    suffix++;
  }
  if (prefix == old_len && prefix == len) return;
  // Keep the edit on UTF-8 character boundaries. The end of the old text, as
  // when lines are added after the last one, is always a boundary.
  while (prefix > 0 && prefix < old_len && (old[prefix] & 0xc0) == 0x80) {
    prefix--;
  }
  while (suffix > 0 && (old[old_len - suffix] & 0xc0) == 0x80) suffix--;
  TSInputEdit edit = {
      .start_byte = (uint32_t)prefix,
      .old_end_byte = (uint32_t)(old_len - suffix),
      .new_end_byte = (uint32_t)(len - suffix),
      .start_point = point_at(old, prefix),
      .old_end_point = point_at(old, old_len - suffix),
      .new_end_point = point_at(text, len - suffix),
  };
  ts_tree_edit(h->tree, &edit);
}

void highlighter_update(Highlighter *h, char *text, size_t len) {
  if (h->tree) edit_tree(h, text, len);
  TSTree *tree = ts_parser_parse_string(h->parser, h->tree, text, (uint32_t)len);
  if (h->tree) ts_tree_delete(h->tree);
  h->tree = tree;
  free(h->text);
  h->text = text;
  h->text_len = len;
}

static bool test_predicate(const Predicate *p, const char *text, size_t len) {
  switch (p->kind) {
    case PRED_MATCH:
    case PRED_NOT_MATCH: {
      U32 cps = {0};
      U16 units = {0};
      int caps[2 * 256];
      utf8_decode(&cps, (const uint8_t *)text, len);
      utf16_encode(&units, cps.data, cps.len);
      bool found = regex_group_count(p->regex) < 256 &&
                   regex_search(p->regex, units.data, (int)units.len, 0, caps);
      u32_free(&cps);
      u16_free(&units);
      return found == (p->kind == PRED_MATCH);
    }
    case PRED_EQ:
    case PRED_NOT_EQ: {
      bool equal =
          len == p->value_lens[0] && memcmp(text, p->values[0], len) == 0;
      return equal == (p->kind == PRED_EQ);
    }
    case PRED_ANY_OF:
      for (uint32_t i = 0; i < p->value_count; i++) {
        if (len == p->value_lens[i] && memcmp(text, p->values[i], len) == 0) {
          return true;
        }
      }
      return false;
  }
  return false;
}

static bool predicates_hold(const Highlighter *h, const TSQueryMatch *m) {
  const Pattern *pattern = &h->patterns[m->pattern_index];
  if (pattern->disabled) return false;
  for (uint32_t k = 0; k < pattern->count; k++) {
    const Predicate *p = &pattern->predicates[k];
    for (uint16_t i = 0; i < m->capture_count; i++) {
      const TSQueryCapture *capture = &m->captures[i];
      if (capture->index != p->capture_id) continue;
      uint32_t start = ts_node_start_byte(capture->node);
      uint32_t end = ts_node_end_byte(capture->node);
      if (end > h->text_len) end = (uint32_t)h->text_len;
      if (start > end) start = end;
      if (!test_predicate(p, h->text + start, end - start)) return false;
    }
  }
  return true;
}

static int utf8_len(uint32_t r) {
  return r < 0x80 ? 1 : r < 0x800 ? 2 : r < 0x10000 ? 3 : 4;
}

void highlighter_styles(Highlighter *h, const uint32_t *const *lines,
                        const int *lens, int first, int last,
                        const char ***styles) {
  int rows = last - first;
  for (int i = 0; i < rows; i++) {
    for (int c = 0; c < lens[i]; c++) styles[i][c] = NULL;
  }
  if (!h->tree || first >= last) return;

  // Byte offset (within its line) of each code point.
  uint32_t **offsets = xmalloc((size_t)rows * sizeof *offsets);
  // Size and pattern of the capture that set each style: smaller nodes win,
  // and among equal nodes the later pattern wins.
  int64_t **sizes = xmalloc((size_t)rows * sizeof *sizes);
  int32_t **patterns = xmalloc((size_t)rows * sizeof *patterns);
  for (int i = 0; i < rows; i++) {
    size_t n = (size_t)lens[i];
    offsets[i] = xmalloc(n * sizeof **offsets);
    sizes[i] = xmalloc(n * sizeof **sizes);
    patterns[i] = xmalloc(n * sizeof **patterns);
    uint32_t b = 0;
    for (size_t c = 0; c < n; c++) {
      offsets[i][c] = b;
      b += (uint32_t)utf8_len(lines[i][c]);
      sizes[i][c] = -1;
      patterns[i][c] = -1;
    }
  }

  ts_query_cursor_set_point_range(h->cursor, (TSPoint){(uint32_t)first, 0},
                                  (TSPoint){(uint32_t)last, 0});
  ts_query_cursor_exec(h->cursor, h->query, ts_tree_root_node(h->tree));
  TSQueryMatch m;
  uint32_t index;
  while (ts_query_cursor_next_capture(h->cursor, &m, &index)) {
    if (!predicates_hold(h, &m)) {
      ts_query_cursor_remove_match(h->cursor, m.id);
      continue;
    }
    const TSQueryCapture *capture = &m.captures[index];
    const char *style = h->capture_styles[capture->index];
    if (!style) continue;
    TSNode node = capture->node;
    int64_t size =
        (int64_t)ts_node_end_byte(node) - (int64_t)ts_node_start_byte(node);
    TSPoint from = ts_node_start_point(node);
    TSPoint to = ts_node_end_point(node);
    int64_t first_row = (int64_t)from.row < first ? first : (int64_t)from.row;
    int64_t last_row = (int64_t)to.row < last ? (int64_t)to.row : last - 1;
    for (int64_t r = first_row; r <= last_row; r++) {
      int i = (int)(r - first);
      uint32_t start_byte = r == (int64_t)from.row ? from.column : 0;
      uint32_t end_byte = r == (int64_t)to.row ? to.column : UINT32_MAX;
      const uint32_t *line_offsets = offsets[i];
      // The first code point at or after the start of the node.
      int lo = 0, hi = lens[i];
      while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (line_offsets[mid] < start_byte) {
          lo = mid + 1;
        } else {
          hi = mid;
        }
      }
      for (int c = lo; c < lens[i]; c++) {
        if (line_offsets[c] >= end_byte) break;
        int64_t old_size = sizes[i][c];
        if (old_size < 0 || size < old_size ||
            (size == old_size && (int32_t)m.pattern_index >= patterns[i][c])) {
          styles[i][c] = style;
          sizes[i][c] = size;
          patterns[i][c] = (int32_t)m.pattern_index;
        }
      }
    }
  }

  for (int i = 0; i < rows; i++) {
    free(offsets[i]);
    free(sizes[i]);
    free(patterns[i]);
  }
  free(offsets);
  free(sizes);
  free(patterns);
}
