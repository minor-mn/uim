#include "editor.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "colors.h"
#include "encoding.h"
#include "highlight.h"
#include "regex.h"
#include "state.h"
#include "substitute.h"
#include "width.h"

typedef enum { MODE_NORMAL, MODE_INSERT, MODE_VISUAL, MODE_COMMAND, MODE_CONFIRM } Mode;

/// A line of text as Unicode code points. Lines are never changed, so buffer
/// diffs share them, counting their users.
typedef struct {
  int refs;
  int len;
  int utf8_len;
  uint32_t cp[];
} Line;

typedef struct {
  Line **v;
  int n, cap;
} Lines;

typedef struct {
  int row, col;
} Pos;

typedef struct {
  /// Linewise: whole lines. Charwise: pieces of text separated by newlines.
  Lines parts;
  bool linewise;
} Register;

/// One changed span of lines: at row `at` (in the buffer after the change),
/// `before` was replaced by `after`.
typedef struct {
  int at;
  Lines before, after;
  int after_n;
} Hunk;

typedef struct {
  Hunk *v;
  int n, cap;
} Hunks;

typedef struct {
  int id;
  Hunks hunks;
  Pos cursor_before, cursor_after;
} Change;

typedef struct {
  Change *v;
  int n, cap;
} Changes;

/// A `:s` without `g` going through its matches, asking about each one.
typedef struct {
  Substitute *sub;
  /// The last search pattern, which stays the same while asking.
  Regex *regex;
  /// Row of the match, and the last row of the range.
  int row, last_row;
  /// Cursor before the command, for the undo entry.
  Pos cursor_before;
  /// UTF-16 offset in `row` to look for the next match from.
  int from;
  /// The match being asked about, in `text`.
  U16 text;
  int *caps;
  bool found;
  int count;
  int changed_rows;
  int last_changed;
} Confirm;

struct Editor {
  char *path;
  Colors *colors;
  Highlighter *highlighter;
  /// `version` when the highlighter last parsed the buffer.
  long highlighted;

  Lines lines;
  /// Goes up with every change of `lines`.
  long version;
  /// Total UTF-8 bytes of `lines` (with a trailing LF per line) and a cached
  /// row offset, for O(1) incremental edits to the syntax tree.
  size_t total_bytes;
  int cached_row;
  size_t cached_byte;

  /// Whether the file was empty (or did not exist) when loaded. A buffer of
  /// one empty line is then written as an empty file, as vim does.
  bool loaded_empty;

  /// Encoding and line ending of the file, kept when writing it.
  TextEncoding encoding;
  LineEnding line_ending;

  int row, col;
  /// Display column the cursor tries to keep when moving up and down.
  int want_disp;

  Mode mode;
  Pos anchor;

  /// `:` for an Ex command, `/` for a search.
  char cmd_prefix;
  U32 cmdline;
  /// Cursor on the command line, in code points.
  int cmd_pos;

  /// Pattern of the last `/` or `#` search, for `n` and `N`.
  Regex *last_search;
  /// Direction of the last search (`true` for `/`, `false` for `#`).
  bool search_forward;
  /// Whether matches of `last_search` are colored; `:noh` turns it off until
  /// the next search.
  bool hlsearch;

  /// History entries read when the command line opened, oldest first.
  StrList history;
  /// Entry shown on the command line; `history.len` while showing what was
  /// typed.
  size_t history_index;
  /// What was typed before going through the history: only entries starting
  /// with it are shown.
  U32 history_typed;

  /// The `:s` asking about each match, in MODE_CONFIRM.
  Confirm *confirm;
  char *message;
  bool message_is_error;

  /// First key of `yy` or `dd` while waiting for the second one; 0 for none.
  char pending_op;
  /// Count typed before a command, such as the 3 of `3yy`.
  bool has_count;
  int count;
  Register *reg;

  /// Active change being recorded across one or more buffer splices.
  bool recording;
  Hunks pending_hunks;
  Pos pending_cursor;

  /// Line given an indent by Enter in insert mode with nothing typed on it
  /// since, whose indent is removed again on leaving it; -1 for none.
  int auto_indent_row;

  Changes undo, redo;
  int next_id;
  int saved_id;

  int top, left;
  /// Height of the text area at the last render.
  int text_rows;
  /// The next render shows the cursor line in the middle of the screen if it
  /// would be off the screen, for the position restored when opening a file.
  bool center_on_render;

  /// What the terminal shows since the last render: the escape sequences of
  /// each row (the text rows, then the status line) and of the cursor. Only
  /// the rows that differ from these are sent. `screen_rows` is 0 when the
  /// terminal may show something else, and everything is sent.
  Str *screen;
  int screen_rows, screen_cols;
  Str screen_cursor;

  bool quit;

  /// Where escape sequences for the terminal go; set by the main loop.
  Str *out;
  int shared_register;
  int register_request;
  /// The latest yank could not be written to the file.
  bool register_file_failed;
  bool waiting_for_register;
  Keys queued;
  size_t queued_next;
};

/// Spaces the Tab key types in insert mode, and BS deletes at once in an
/// indent of spaces.
#define TAB_SPACES 2

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }

// Lines.

static Line *line_join(const uint32_t *a, int an, const uint32_t *b, int bn,
                       const uint32_t *c, int cn) {
  int len = an + bn + cn;
  Line *l = xmalloc(sizeof *l + (size_t)len * sizeof l->cp[0]);
  l->refs = 1;
  l->len = len;
  if (an) memcpy(l->cp, a, (size_t)an * sizeof *a);
  if (bn) memcpy(l->cp + an, b, (size_t)bn * sizeof *b);
  if (cn) memcpy(l->cp + an + bn, c, (size_t)cn * sizeof *c);
  l->utf8_len = (int)utf8_encoded_len(l->cp, (size_t)len);
  return l;
}

static Line *line_new(const uint32_t *cp, int len) {
  return line_join(cp, len, NULL, 0, NULL, 0);
}

static Line *line_ref(Line *l) {
  l->refs++;
  return l;
}

static void line_unref(Line *l) {
  if (--l->refs == 0) free(l);
}

static void lines_reserve(Lines *l, int n) {
  if (n <= l->cap) return;
  int cap = l->cap ? l->cap : 16;
  while (cap < n) cap *= 2;
  l->v = xrealloc(l->v, (size_t)cap * sizeof *l->v);
  l->cap = cap;
}

static void lines_push(Lines *l, Line *line) {
  lines_reserve(l, l->n + 1);
  l->v[l->n++] = line;
}

static void lines_free(Lines *l) {
  for (int i = 0; i < l->n; i++) line_unref(l->v[i]);
  free(l->v);
  l->v = NULL;
  l->n = l->cap = 0;
}

/// The lines `from` to `to` (exclusive), sharing them.
static Lines lines_slice(const Lines *l, int from, int to) {
  Lines copy = {0};
  lines_reserve(&copy, to - from);
  for (int i = from; i < to; i++) copy.v[copy.n++] = line_ref(l->v[i]);
  return copy;
}

static void lines_append_slice(Lines *dst, const Lines *src, int from, int to) {
  if (to <= from) return;
  lines_reserve(dst, dst->n + (to - from));
  for (int i = from; i < to; i++) dst->v[dst->n++] = line_ref(src->v[i]);
}

static void lines_append_owned(Lines *dst, Lines *src) {
  if (src->n > 0) {
    lines_reserve(dst, dst->n + src->n);
    memcpy(dst->v + dst->n, src->v, (size_t)src->n * sizeof *src->v);
    dst->n += src->n;
  }
  free(src->v);
  *src = (Lines){0};
}

/// Replaces `count` lines at `at` by the `n` lines of `ins`, which are then
/// owned by `l`.
static void lines_splice(Lines *l, int at, int count, Line **ins, int n) {
  for (int i = 0; i < count; i++) line_unref(l->v[at + i]);
  lines_reserve(l, l->n - count + n);
  memmove(l->v + at + n, l->v + at + count,
          (size_t)(l->n - at - count) * sizeof *l->v);
  if (n) memcpy(l->v + at, ins, (size_t)n * sizeof *ins);
  l->n += n - count;
}

static bool line_same(const Line *x, const Line *y) {
  if (x == y) return true;
  if (x->len != y->len) return false;
  return memcmp(x->cp, y->cp, (size_t)x->len * sizeof x->cp[0]) == 0;
}

static size_t line_doc_bytes(const Line *l) {
  return (size_t)l->utf8_len + 1;
}

static void line_utf16(const Line *l, U16 *out) {
  out->len = 0;
  utf16_encode(out, l->cp, (size_t)l->len);
}

static Line *line_from_utf16(const U16 *text) {
  U32 cps = {0};
  utf16_decode(&cps, text->data, text->len);
  Line *l = line_new(cps.data, (int)cps.len);
  u32_free(&cps);
  return l;
}

/// UTF-16 offset of column `col` in the line.
static int utf16_offset(const Line *l, int col) {
  int offset = 0;
  for (int i = 0; i < col && i < l->len; i++) {
    offset += l->cp[i] > 0xffff ? 2 : 1;
  }
  return offset;
}

/// Column of UTF-16 offset `offset` in the line.
static int col_at(const Line *l, int offset) {
  int col = 0;
  for (int o = 0; o < offset && col < l->len; col++) {
    o += l->cp[col] > 0xffff ? 2 : 1;
  }
  return col;
}

static int first_non_blank(const Line *l) {
  int col = 0;
  while (col < l->len && (l->cp[col] == 0x20 || l->cp[col] == 0x09)) col++;
  return col;
}

// The buffer.

static void record_splice(Hunks *h, const Lines *buf, int s_at, int s_count,
                          int ins_n) {
  int s_end = s_at + s_count;
  int delta = ins_n - s_count;
  int lo = 0, hi = h->n;
  while (lo < hi) {
    int mid = lo + (hi - lo) / 2;
    if (h->v[mid].at + h->v[mid].after_n < s_at) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  int first = lo;
  int last = first;
  while (last < h->n && h->v[last].at <= s_end) last++;

  if (first == last) {
    if (h->n == h->cap) {
      h->cap = h->cap ? h->cap * 2 : 8;
      h->v = xrealloc(h->v, (size_t)h->cap * sizeof *h->v);
    }
    memmove(h->v + first + 1, h->v + first,
            (size_t)(h->n - first) * sizeof *h->v);
    h->v[first] = (Hunk){
        .at = s_at,
        .before = lines_slice(buf, s_at, s_end),
        .after = {0},
        .after_n = ins_n,
    };
    h->n++;
  } else if (last == first + 1 && s_at >= h->v[first].at &&
             s_end <= h->v[first].at + h->v[first].after_n) {
    h->v[first].after_n += delta;
  } else {
    int u_start = imin(s_at, h->v[first].at);
    int u_end = imax(s_end, h->v[last - 1].at + h->v[last - 1].after_n);
    Lines merged = {0};
    lines_append_slice(&merged, buf, u_start, h->v[first].at);
    lines_append_owned(&merged, &h->v[first].before);
    for (int k = first + 1; k < last; k++) {
      int prev_end = h->v[k - 1].at + h->v[k - 1].after_n;
      lines_append_slice(&merged, buf, prev_end, h->v[k].at);
      lines_append_owned(&merged, &h->v[k].before);
    }
    int tail_start = h->v[last - 1].at + h->v[last - 1].after_n;
    lines_append_slice(&merged, buf, tail_start, u_end);

    h->v[first].at = u_start;
    h->v[first].before = merged;
    h->v[first].after_n = (u_end - u_start) + delta;
    if (last > first + 1) {
      memmove(h->v + first + 1, h->v + last,
              (size_t)(h->n - last) * sizeof *h->v);
      h->n -= last - (first + 1);
    }
  }
  for (int k = first + 1; k < h->n; k++) h->v[k].at += delta;
}

static void buf_splice(Editor *e, int at, int count, Line **ins, int n) {
  if (e->recording) record_splice(&e->pending_hunks, &e->lines, at, count, n);

  int dist_start = at;
  int dist_cache = abs(at - e->cached_row);
  int dist_end = e->lines.n - at;
  size_t at_byte;
  if (dist_cache <= dist_start && dist_cache <= dist_end) {
    at_byte = e->cached_byte;
    while (e->cached_row < at) {
      at_byte += line_doc_bytes(e->lines.v[e->cached_row++]);
    }
    while (e->cached_row > at) {
      at_byte -= line_doc_bytes(e->lines.v[--e->cached_row]);
    }
  } else if (dist_start <= dist_end) {
    at_byte = 0;
    for (int i = 0; i < at; i++) at_byte += line_doc_bytes(e->lines.v[i]);
  } else {
    at_byte = e->total_bytes;
    for (int i = e->lines.n; i > at; i--) {
      at_byte -= line_doc_bytes(e->lines.v[i - 1]);
    }
  }

  size_t old_bytes = 0;
  for (int i = 0; i < count; i++) {
    old_bytes += line_doc_bytes(e->lines.v[at + i]);
  }
  size_t new_bytes = 0;
  for (int i = 0; i < n; i++) new_bytes += line_doc_bytes(ins[i]);

  if (e->highlighter) {
    if (count == 1 && n == 1) {
      const Line *old_l = e->lines.v[at], *new_l = ins[0];
      int pre = 0;
      while (pre < old_l->len && pre < new_l->len &&
             old_l->cp[pre] == new_l->cp[pre]) {
        pre++;
      }
      if (pre > 0 && is_hi_surrogate(old_l->cp[pre - 1])) pre--;
      int suf = 0;
      while (suf < old_l->len - pre && suf < new_l->len - pre &&
             old_l->cp[old_l->len - 1 - suf] ==
                 new_l->cp[new_l->len - 1 - suf]) {
        suf++;
      }
      if (suf > 0 && is_lo_surrogate(old_l->cp[old_l->len - suf])) suf--;
      if (pre < old_l->len || pre < new_l->len) {
        size_t pre_b = utf8_encoded_len(old_l->cp, (size_t)pre);
        size_t suf_b =
            utf8_encoded_len(old_l->cp + (old_l->len - suf), (size_t)suf);
        size_t old_end_col = (size_t)old_l->utf8_len - suf_b;
        size_t new_end_col = (size_t)new_l->utf8_len - suf_b;
        TSInputEdit edit = {
            .start_byte = (uint32_t)(at_byte + pre_b),
            .old_end_byte = (uint32_t)(at_byte + old_end_col),
            .new_end_byte = (uint32_t)(at_byte + new_end_col),
            .start_point = {(uint32_t)at, (uint32_t)pre_b},
            .old_end_point = {(uint32_t)at, (uint32_t)old_end_col},
            .new_end_point = {(uint32_t)at, (uint32_t)new_end_col},
        };
        highlighter_edit(e->highlighter, &edit);
      }
    } else if (count > 0 || n > 0) {
      TSInputEdit edit = {
          .start_byte = (uint32_t)at_byte,
          .old_end_byte = (uint32_t)(at_byte + old_bytes),
          .new_end_byte = (uint32_t)(at_byte + new_bytes),
          .start_point = {(uint32_t)at, 0},
          .old_end_point = {(uint32_t)(at + count), 0},
          .new_end_point = {(uint32_t)(at + n), 0},
      };
      highlighter_edit(e->highlighter, &edit);
    }
  }

  e->total_bytes = e->total_bytes - old_bytes + new_bytes;
  e->cached_row = at + n;
  e->cached_byte = at_byte + new_bytes;

  lines_splice(&e->lines, at, count, ins, n);
  e->version++;
}

static void buf_set(Editor *e, int row, Line *line) {
  buf_splice(e, row, 1, &line, 1);
}

static Line *cur_line(const Editor *e) { return e->lines.v[e->row]; }

// Messages.

static void set_message(Editor *e, bool error, const char *format,
                        va_list args) {
  va_list copy;
  va_copy(copy, args);
  int n = vsnprintf(NULL, 0, format, copy);
  va_end(copy);
  free(e->message);
  e->message = xmalloc((size_t)imax(n, 0) + 1);
  vsnprintf(e->message, (size_t)imax(n, 0) + 1, format, args);
  e->message_is_error = error;
}

__attribute__((format(printf, 2, 3)))
static void info(Editor *e, const char *format, ...) {
  va_list args;
  va_start(args, format);
  set_message(e, false, format, args);
  va_end(args);
}

__attribute__((format(printf, 2, 3)))
static void error(Editor *e, const char *format, ...) {
  va_list args;
  va_start(args, format);
  set_message(e, true, format, args);
  va_end(args);
}

static void clear_message(Editor *e) {
  free(e->message);
  e->message = NULL;
}

// The cursor.

/// Last cursor column; in insert mode the cursor may sit after the end.
static int max_col(const Editor *e, int row) {
  int len = e->lines.v[row]->len;
  return e->mode == MODE_INSERT ? len : imax(0, len - 1);
}

static int col_at_want(const Editor *e) {
  const Line *l = cur_line(e);
  if (e->mode == MODE_INSERT && e->want_disp >= disp_col(l->cp, l->len, l->len)) {
    return l->len;
  }
  return col_at_disp(l->cp, l->len, e->want_disp);
}

static void set_cursor(Editor *e, int row, int col) {
  e->row = imax(0, imin(row, e->lines.n - 1));
  e->col = imax(0, imin(col, max_col(e, e->row)));
  e->want_disp = disp_col(cur_line(e)->cp, cur_line(e)->len, e->col);
}

static bool move(Editor *e, const Key *key) {
  switch (key->type) {
    case KEY_LEFT:
      if (e->col > 0) e->col--;
      e->want_disp = disp_col(cur_line(e)->cp, cur_line(e)->len, e->col);
      return true;
    case KEY_RIGHT:
      if (e->col < max_col(e, e->row)) e->col++;
      e->want_disp = disp_col(cur_line(e)->cp, cur_line(e)->len, e->col);
      return true;
    case KEY_DOWN:
      if (e->row < e->lines.n - 1) {
        e->row++;
        e->col = col_at_want(e);
      }
      return true;
    case KEY_UP:
      if (e->row > 0) {
        e->row--;
        e->col = col_at_want(e);
      }
      return true;
    case KEY_PAGE_DOWN:
      // Like vim: keep two lines of context, cursor to the top line.
      if (e->top < e->lines.n - 1) {
        e->top = imin(e->top + imax(1, e->text_rows - 2), e->lines.n - 1);
        e->row = e->top;
        e->col = col_at_want(e);
      }
      return true;
    case KEY_PAGE_UP:
      // Cursor goes to the bottom line of the new view.
      if (e->top > 0) {
        e->top = imax(0, e->top - imax(1, e->text_rows - 2));
        e->row = imin(e->top + e->text_rows - 1, e->lines.n - 1);
        e->col = col_at_want(e);
      }
      return true;
    default:
      return false;
  }
}

static void selection(const Editor *e, Pos *s, Pos *t) {
  Pos a = e->anchor, c = {e->row, e->col};
  bool anchor_first = a.row != c.row ? a.row < c.row : a.col <= c.col;
  *s = anchor_first ? a : c;
  *t = anchor_first ? c : a;
}

// Undo.

static void hunks_free(Hunks *h) {
  for (int i = 0; i < h->n; i++) {
    lines_free(&h->v[i].before);
    lines_free(&h->v[i].after);
  }
  free(h->v);
  *h = (Hunks){0};
}

static void changes_push(Changes *list, Change change) {
  if (list->n == list->cap) {
    list->cap = list->cap ? list->cap * 2 : 16;
    list->v = xrealloc(list->v, (size_t)list->cap * sizeof *list->v);
  }
  list->v[list->n++] = change;
}

static void changes_clear(Changes *list) {
  for (int i = 0; i < list->n; i++) hunks_free(&list->v[i].hunks);
  list->n = 0;
}

static int current_id(const Editor *e) {
  return e->undo.n == 0 ? 0 : e->undo.v[e->undo.n - 1].id;
}

static bool modified(const Editor *e) { return current_id(e) != e->saved_id; }

static void begin_change(Editor *e) {
  hunks_free(&e->pending_hunks);
  e->pending_cursor = (Pos){e->row, e->col};
  e->recording = true;
}

static void cancel_change(Editor *e) {
  hunks_free(&e->pending_hunks);
  e->recording = false;
}

/// Finalizes the active change and adds it to the undo list if any line
/// differs from before.
static void commit_change(Editor *e) {
  e->recording = false;
  Hunks *h = &e->pending_hunks;
  int out = 0;
  for (int i = 0; i < h->n; i++) {
    Hunk *hk = &h->v[i];
    Lines after = lines_slice(&e->lines, hk->at, hk->at + hk->after_n);
    int pre = 0;
    while (pre < hk->before.n && pre < after.n &&
           line_same(hk->before.v[pre], after.v[pre])) {
      pre++;
    }
    int suf = 0;
    while (hk->before.n - suf > pre && after.n - suf > pre &&
           line_same(hk->before.v[hk->before.n - 1 - suf],
                     after.v[after.n - 1 - suf])) {
      suf++;
    }
    int bn = hk->before.n - pre - suf;
    int an = after.n - pre - suf;
    if (bn == 0 && an == 0) {
      lines_free(&hk->before);
      lines_free(&after);
      continue;
    }
    if (pre > 0 || suf > 0) {
      Lines tb = lines_slice(&hk->before, pre, hk->before.n - suf);
      Lines ta = lines_slice(&after, pre, after.n - suf);
      lines_free(&hk->before);
      lines_free(&after);
      hk->before = tb;
      after = ta;
    }
    hk->at += pre;
    hk->after = after;
    hk->after_n = an;
    h->v[out++] = *hk;
  }
  h->n = out;
  if (out == 0) {
    hunks_free(h);
    return;
  }
  Change change = {
      .id = e->next_id++,
      .hunks = *h,
      .cursor_before = e->pending_cursor,
      .cursor_after = {e->row, e->col},
  };
  *h = (Hunks){0};
  changes_push(&e->undo, change);
  changes_clear(&e->redo);
}

static void apply_lines(Editor *e, int at, int delete_count, const Lines *ins) {
  Line **copy = NULL;
  if (ins->n > 0) {
    copy = xmalloc((size_t)ins->n * sizeof *copy);
    for (int i = 0; i < ins->n; i++) copy[i] = line_ref(ins->v[i]);
  }
  buf_splice(e, at, delete_count, copy, ins->n);
  free(copy);
}

static void undo_change(Editor *e) {
  if (e->undo.n == 0) {
    info(e, "Already at oldest change");
    return;
  }
  Change c = e->undo.v[--e->undo.n];
  changes_push(&e->redo, c);
  for (int i = c.hunks.n - 1; i >= 0; i--) {
    const Hunk *hk = &c.hunks.v[i];
    apply_lines(e, hk->at, hk->after.n, &hk->before);
  }
  set_cursor(e, c.cursor_before.row, c.cursor_before.col);
}

static void redo_change(Editor *e) {
  if (e->redo.n == 0) {
    info(e, "Already at newest change");
    return;
  }
  Change c = e->redo.v[--e->redo.n];
  changes_push(&e->undo, c);
  for (int i = 0; i < c.hunks.n; i++) {
    const Hunk *hk = &c.hunks.v[i];
    apply_lines(e, hk->at, hk->before.n, &hk->after);
  }
  set_cursor(e, c.cursor_after.row, c.cursor_after.col);
}

// The register.

static void register_free(Register *reg) {
  if (!reg) return;
  lines_free(&reg->parts);
  free(reg);
}

static const char base64_chars[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void base64_encode(Str *out, const char *data, size_t len) {
  const unsigned char *d = (const unsigned char *)data;
  for (size_t i = 0; i < len; i += 3) {
    size_t left = len - i;
    unsigned v = (unsigned)d[i] << 16;
    if (left > 1) v |= (unsigned)d[i + 1] << 8;
    if (left > 2) v |= d[i + 2];
    str_addc(out, base64_chars[v >> 18 & 63]);
    str_addc(out, base64_chars[v >> 12 & 63]);
    str_addc(out, left > 1 ? base64_chars[v >> 6 & 63] : '=');
    str_addc(out, left > 2 ? base64_chars[v & 63] : '=');
  }
}

static int base64_value(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+' || c == '-') return 62;
  if (c == '/' || c == '_') return 63;
  return -1;
}

/// Decodes Base64 with padding, in the usual or the URL-safe alphabet.
/// False if it is malformed.
static bool base64_decode(Str *out, const char *data, size_t len) {
  if (len % 4 != 0) return false;
  for (size_t i = 0; i < len; i += 4) {
    int v[4];
    int pad = 0;
    for (int k = 0; k < 4; k++) {
      char c = data[i + k];
      if (c == '=' && i + 4 == len && k >= 2) {
        pad++;
        v[k] = 0;
        continue;
      }
      if (pad) return false;
      v[k] = base64_value(c);
      if (v[k] < 0) return false;
    }
    // The bits that are not part of a byte must be zero.
    if (pad == 2 && (v[1] & 0x0f)) return false;
    if (pad == 1 && (v[2] & 0x03)) return false;
    unsigned bits = (unsigned)v[0] << 18 | (unsigned)v[1] << 12 |
                    (unsigned)v[2] << 6 | (unsigned)v[3];
    str_addc(out, (char)(bits >> 16));
    if (pad < 2) str_addc(out, (char)(bits >> 8 & 0xff));
    if (pad < 1) str_addc(out, (char)(bits & 0xff));
  }
  return true;
}

/// Decodes a reply (`line;Base64`, `char;Base64` or `empty`); NULL if it is
/// empty or malformed.
static Register *decode_register(const char *reply, size_t len) {
  const char *semicolon = memchr(reply, ';', len);
  if (!semicolon) return NULL;
  size_t kind_len = (size_t)(semicolon - reply);
  bool linewise = kind_len == 4 && memcmp(reply, "line", 4) == 0;
  if (!linewise && !(kind_len == 4 && memcmp(reply, "char", 4) == 0)) {
    return NULL;
  }
  Str bytes = {0};
  if (!base64_decode(&bytes, semicolon + 1, len - kind_len - 1)) {
    str_free(&bytes);
    return NULL;
  }
  U32 text = {0};
  if (bytes.len) utf8_decode(&text, (const uint8_t *)bytes.data, bytes.len);
  str_free(&bytes);

  size_t end = text.len;
  if (linewise && end > 0 && text.data[end - 1] == '\n') end--;
  Register *reg = xcalloc(1, sizeof *reg);
  reg->linewise = linewise;
  size_t start = 0;
  for (size_t i = 0; i <= end; i++) {
    if (i < end && text.data[i] != '\n') continue;
    lines_push(&reg->parts, line_new(text.data + start, (int)(i - start)));
    start = i + 1;
  }
  u32_free(&text);
  return reg;
}

/// Writes to the terminal.
static void emit(Editor *e, const char *text, size_t len) {
  if (e->out) str_add(e->out, text, len);
}

/// Sets the register (which then owns `parts`) and shares it, with the
/// terminal and in the file until it is known whether the terminal has a
/// shared register.
static void set_register(Editor *e, Lines parts, bool linewise) {
  register_free(e->reg);
  e->reg = xcalloc(1, sizeof *e->reg);
  e->reg->parts = parts;
  e->reg->linewise = linewise;

  Str text = {0};
  for (int i = 0; i < parts.n; i++) {
    if (!linewise && i > 0) str_addc(&text, '\n');
    utf8_encode(&text, parts.v[i]->cp, (size_t)parts.v[i]->len);
    if (linewise) str_addc(&text, '\n');
  }
  Str contents = {0};
  str_adds(&contents, linewise ? "line;" : "char;");
  base64_encode(&contents, text.data, text.len);
  str_free(&text);

  if (e->shared_register != 1) {
    e->register_file_failed =
        !register_file_write(contents.data, contents.len);
  }
  if (e->shared_register != 0 && e->out) {
    static const char set[] = "\x1b]7520;set;";
    emit(e, set, sizeof set - 1);
    emit(e, contents.data, contents.len);
    emit(e, "\x07", 1);
  }
  str_free(&contents);
}

static void request_register(Editor *e) {
  e->register_request++;
  static const char get[] = "\x1b]7520;get\x07";
  emit(e, get, sizeof get - 1);
}

/// Keeps this uim's own register if the file is empty or does not hold its
/// latest yank.
static void read_register_file(Editor *e) {
  if (e->register_file_failed) return;
  size_t len;
  char *contents = register_file_read(&len);
  if (!contents) return;
  Register *reg = decode_register(contents, len);
  free(contents);
  if (!reg) return;
  register_free(e->reg);
  e->reg = reg;
}

// Editing.

/// `yy` with a count: yanks `count` lines from the cursor line, or up to the
/// last line if there are fewer, as vim does.
static void yank_lines(Editor *e, int count) {
  int end = count > e->lines.n ? e->lines.n : imin(e->row + count, e->lines.n);
  int n = end - e->row;
  set_register(e, lines_slice(&e->lines, e->row, end), true);
  if (n == 1) {
    info(e, "1 line yanked");
  } else {
    info(e, "%d lines yanked", n);
  }
}

/// Text from `s` to `t` inclusive, as charwise register parts.
static Lines selected_text(const Editor *e, Pos s, Pos t) {
  Lines parts = {0};
  if (s.row == t.row) {
    const Line *l = e->lines.v[s.row];
    if (l->len == 0) {
      // Only the line break is selected.
      lines_push(&parts, line_new(NULL, 0));
      lines_push(&parts, line_new(NULL, 0));
    } else {
      int end = imin(t.col + 1, l->len);
      int start = imin(s.col, end);
      lines_push(&parts, line_new(l->cp + start, end - start));
    }
  } else {
    const Line *first = e->lines.v[s.row];
    int start = imin(s.col, first->len);
    lines_push(&parts, line_new(first->cp + start, first->len - start));
    for (int r = s.row + 1; r < t.row; r++) {
      lines_push(&parts, line_ref(e->lines.v[r]));
    }
    const Line *last = e->lines.v[t.row];
    lines_push(&parts, line_new(last->cp, imin(t.col + 1, last->len)));
    if (last->len == 0) lines_push(&parts, line_new(NULL, 0));
  }
  return parts;
}

static void yank_selection(Editor *e) {
  Pos s, t;
  selection(e, &s, &t);
  set_register(e, selected_text(e, s, t), false);
  e->mode = MODE_NORMAL;
  set_cursor(e, s.row, s.col);
  int n = t.row - s.row + 1;
  if (n > 2) info(e, "%d lines yanked", n);
}

static void delete_selection(Editor *e) {
  Pos s, t;
  selection(e, &s, &t);
  set_register(e, selected_text(e, s, t), false);
  begin_change(e);
  const Line *first = e->lines.v[s.row];
  const Line *last = e->lines.v[t.row];
  int head = imin(s.col, first->len);
  Line *joined;
  int count;
  if (last->len == 0 && t.row + 1 < e->lines.n) {
    // The selection ends on a line break: join with the following line.
    const Line *next = e->lines.v[t.row + 1];
    joined = line_join(first->cp, head, next->cp, next->len, NULL, 0);
    count = t.row + 2 - s.row;
  } else {
    int tail = last->len == 0 ? 0 : imin(t.col + 1, last->len);
    joined = line_join(first->cp, head, last->cp + tail, last->len - tail,
                       NULL, 0);
    count = t.row + 1 - s.row;
  }
  buf_splice(e, s.row, count, &joined, 1);
  e->mode = MODE_NORMAL;
  set_cursor(e, s.row, s.col);
  commit_change(e);
  int n = t.row - s.row + 1;
  if (n == 1) {
    info(e, "1 line deleted");
  } else {
    info(e, "%d lines deleted", n);
  }
}

/// `dd` with a count: deletes `count` lines from the cursor line, or up to
/// the last line if there are fewer, as vim does.
static void delete_lines(Editor *e, int count) {
  int end = count > e->lines.n ? e->lines.n : imin(e->row + count, e->lines.n);
  set_register(e, lines_slice(&e->lines, e->row, end), true);
  begin_change(e);
  buf_splice(e, e->row, end - e->row, NULL, 0);
  if (e->lines.n == 0) {
    Line *empty = line_new(NULL, 0);
    buf_splice(e, 0, 0, &empty, 1);
    info(e, "--No lines in buffer--");
  } else {
    int n = end - e->row;
    if (n == 1) {
      info(e, "1 line deleted");
    } else {
      info(e, "%d lines deleted", n);
    }
  }
  int row = imin(e->row, e->lines.n - 1);
  set_cursor(e, row, first_non_blank(e->lines.v[row]));
  commit_change(e);
}

/// `x`: deletes the character under the cursor into the register, as vim
/// does. Nothing happens on an empty line.
static void delete_char(Editor *e) {
  const Line *l = cur_line(e);
  if (l->len == 0) return;
  Lines parts = {0};
  lines_push(&parts, line_new(l->cp + e->col, 1));
  set_register(e, parts, false);
  begin_change(e);
  buf_set(e, e->row,
          line_join(l->cp, e->col, l->cp + e->col + 1, l->len - e->col - 1,
                    NULL, 0));
  set_cursor(e, e->row, e->col);
  commit_change(e);
}

/// Inserts `parts` (text separated by newlines) at `at` and returns the
/// position right after the inserted text.
static Pos insert_text(Editor *e, Pos at, const Lines *parts) {
  const Line *l = e->lines.v[at.row];
  const Line *first = parts->v[0];
  if (parts->n == 1) {
    buf_set(e, at.row,
            line_join(l->cp, at.col, first->cp, first->len, l->cp + at.col,
                      l->len - at.col));
    return (Pos){at.row, at.col + first->len};
  }
  const Line *last = parts->v[parts->n - 1];
  Line **ins = xmalloc((size_t)parts->n * sizeof *ins);
  ins[0] = line_join(l->cp, at.col, first->cp, first->len, NULL, 0);
  for (int i = 1; i < parts->n - 1; i++) ins[i] = line_ref(parts->v[i]);
  ins[parts->n - 1] =
      line_join(last->cp, last->len, l->cp + at.col, l->len - at.col, NULL, 0);
  int last_len = last->len;
  int count = parts->n;
  buf_splice(e, at.row, 1, ins, count);
  free(ins);
  return (Pos){at.row + count - 1, last_len};
}

static void paste(Editor *e) {
  const Register *reg = e->reg;
  if (!reg) {
    error(e, "E353: Nothing in register \"");
    return;
  }
  begin_change(e);
  if (reg->linewise) {
    Line **ins = xmalloc((size_t)reg->parts.n * sizeof *ins);
    for (int i = 0; i < reg->parts.n; i++) ins[i] = line_ref(reg->parts.v[i]);
    buf_splice(e, e->row + 1, 0, ins, reg->parts.n);
    free(ins);
    e->row++;
    set_cursor(e, e->row, first_non_blank(cur_line(e)));
  } else {
    int at = cur_line(e)->len == 0 ? 0 : e->col + 1;
    Pos end = insert_text(e, (Pos){e->row, at}, &reg->parts);
    if (reg->parts.n == 1) {
      set_cursor(e, e->row, end.col - 1);
    } else {
      set_cursor(e, e->row, at);
    }
  }
  commit_change(e);
}

static void set_cmdline(Editor *e, const uint32_t *text, size_t len);
static void insert_cmd(Editor *e, const uint32_t *text, size_t len);

/// Text pasted from the terminal (bracketed paste): typed in insert mode,
/// inserted before the cursor in normal mode, as vim does.
static void paste_text(Editor *e, const uint32_t *text, size_t len) {
  Lines parts = {0};
  size_t start = 0;
  for (size_t i = 0; i <= len; i++) {
    if (i < len && text[i] != '\n' && text[i] != '\r') continue;
    lines_push(&parts, line_new(text + start, (int)(i - start)));
    if (i < len && text[i] == '\r' && i + 1 < len && text[i + 1] == '\n') i++;
    start = i + 1;
  }
  switch (e->mode) {
    case MODE_INSERT: {
      e->auto_indent_row = -1;
      Pos end = insert_text(e, (Pos){e->row, e->col}, &parts);
      set_cursor(e, end.row, end.col);
      break;
    }
    case MODE_NORMAL: {
      e->pending_op = 0;
      e->has_count = false;
      begin_change(e);
      Pos end = insert_text(e, (Pos){e->row, e->col}, &parts);
      set_cursor(e, end.row, end.col - 1);
      commit_change(e);
      break;
    }
    case MODE_COMMAND:
      insert_cmd(e, parts.v[0]->cp, (size_t)parts.v[0]->len);
      break;
    case MODE_VISUAL:
    case MODE_CONFIRM:
      break;
  }
  lines_free(&parts);
}

// Insert mode.

static void start_insert(Editor *e, int col) {
  begin_change(e);
  e->mode = MODE_INSERT;
  clear_message(e);
  set_cursor(e, e->row, col);
}

/// Empties the line given an indent by Enter if nothing but that indent is
/// on it, as vim does on leaving the line (Esc, Enter, or moving to another
/// line) without typing anything there.
static void drop_auto_indent(Editor *e) {
  int row = e->auto_indent_row;
  e->auto_indent_row = -1;
  if (row < 0 || row >= e->lines.n) return;
  const Line *l = e->lines.v[row];
  if (first_non_blank(l) < l->len) return;
  buf_set(e, row, line_new(NULL, 0));
  if (e->row == row) set_cursor(e, row, 0);
}

static void leave_insert(Editor *e) {
  drop_auto_indent(e);
  e->mode = MODE_NORMAL;
  set_cursor(e, e->row, e->col - 1);
  commit_change(e);
}

static void insert_key(Editor *e, const Key *key) {
  int row = e->row;
  if (move(e, key)) {
    if (e->row != row) {
      drop_auto_indent(e);
    } else {
      e->auto_indent_row = -1;
    }
    return;
  }
  const Line *l = cur_line(e);
  switch (key->type) {
    case KEY_ESC:
      leave_insert(e);
      break;
    case KEY_CR: {
      // The new line starts with the indent of this one (only the part
      // before the cursor, when it is inside the indent).
      int indent_len = imin(first_non_blank(l), e->col);
      uint32_t *indent = xmalloc((size_t)imax(indent_len, 1) * sizeof *indent);
      memcpy(indent, l->cp, (size_t)indent_len * sizeof *indent);
      drop_auto_indent(e);
      const Line *current = cur_line(e);
      Line *ins[2] = {
          line_new(current->cp, e->col),
          line_join(indent, indent_len, current->cp + e->col,
                    current->len - e->col, NULL, 0),
      };
      free(indent);
      buf_splice(e, e->row, 1, ins, 2);
      set_cursor(e, e->row + 1, indent_len);
      e->auto_indent_row = indent_len == 0 ? -1 : e->row;
      break;
    }
    case KEY_BS:
      if (e->col > 0) {
        // With only spaces before the cursor, a multiple of what Tab types,
        // deletes as many as Tab types.
        bool spaces = e->col % TAB_SPACES == 0;
        for (int i = 0; spaces && i < e->col; i++) spaces = l->cp[i] == 0x20;
        int n = spaces ? TAB_SPACES : 1;
        // Like vim, deleting part of the indent still lets it be dropped.
        int col = e->col;
        buf_set(e, e->row,
                line_join(l->cp, col - n, l->cp + col, l->len - col, NULL, 0));
        set_cursor(e, e->row, col - n);
      } else if (e->row > 0) {
        e->auto_indent_row = -1;
        const Line *prev = e->lines.v[e->row - 1];
        int prev_len = prev->len;
        Line *joined = line_join(prev->cp, prev->len, l->cp, l->len, NULL, 0);
        buf_splice(e, e->row - 1, 2, &joined, 1);
        set_cursor(e, e->row - 1, prev_len);
      }
      break;
    case KEY_CHAR: {
      e->auto_indent_row = -1;
      uint32_t text[TAB_SPACES];
      int n = 1;
      if (key->cp == '\t') {
        for (n = 0; n < TAB_SPACES; n++) text[n] = 0x20;
      } else {
        text[0] = key->cp;
      }
      int col = e->col;
      buf_set(e, e->row,
              line_join(l->cp, col, text, n, l->cp + col, l->len - col));
      set_cursor(e, e->row, col + n);
      break;
    }
    default:
      break;
  }
}

// Searching.

static int *caps_for(const Regex *re) {
  return xmalloc(2 * (size_t)(regex_group_count(re) + 1) * sizeof(int));
}

/// First column at or after `from` where `re` matches in the line, or -1.
/// The text before `from` still counts for `\b` and lookbehind.
static int index_of(const Line *l, Regex *re, int from) {
  if (from > l->len) return -1;
  U16 text = {0};
  line_utf16(l, &text);
  int *caps = caps_for(re);
  int col = -1;
  if (regex_search(re, text.data, (int)text.len, utf16_offset(l, from), caps)) {
    col = col_at(l, caps[0]);
  }
  free(caps);
  u16_free(&text);
  return col;
}

/// Last column at or before `before` where `re` matches in the line, or -1.
/// Overlapping matches count, as in vim.
static int last_index_of(const Line *l, Regex *re, int before) {
  U16 text = {0};
  line_utf16(l, &text);
  int *caps = caps_for(re);
  int found = -1;
  int col = 0;
  while (col <= imin(before, l->len)) {
    if (!regex_search(re, text.data, (int)text.len, utf16_offset(l, col),
                      caps)) {
      break;
    }
    int c = col_at(l, caps[0]);
    if (c > before) break;
    found = c;
    col = c + 1;
  }
  free(caps);
  u16_free(&text);
  return found;
}

static void add_history(char prefix, const uint32_t *cmd, size_t len);

/// Loads the newest `/` entry from the shared history into `e->last_search`
/// if no search has been run in this editor yet.
static void load_last_search(Editor *e) {
  if (e->last_search) return;
  StrList history = {0};
  history_read(&history);
  char message[128];
  for (size_t i = history.len; i-- > 0;) {
    const char *entry = history.data[i];
    if (entry[0] != '/' || !entry[1]) continue;
    Regex *re = regex_new_utf8(entry + 1, true, false, message, sizeof message);
    if (re) {
      e->last_search = re;
      break;
    }
  }
  strlist_free(&history);
}

/// Moves to the next match of the last search starting after (or before)
/// `(from_row, from_col)`, wrapping around the end of the buffer.
static void search_again_from(Editor *e, bool forward, int from_row,
                              int from_col) {
  load_last_search(e);
  Regex *re = e->last_search;
  if (!re) {
    error(e, "E35: No previous regular expression");
    return;
  }
  e->hlsearch = true;
  int n = e->lines.n;
  // The last step comes back to the starting line, for a match on the other
  // side of the cursor.
  for (int i = 0; i <= n; i++) {
    int r = forward ? from_row + i : from_row - i;
    int wrapped = ((r % n) + n) % n;
    const Line *l = e->lines.v[wrapped];
    int col = forward ? index_of(l, re, i == 0 ? from_col + 1 : 0)
                      : last_index_of(l, re, i == 0 ? from_col - 1 : l->len);
    if (col < 0) continue;
    set_cursor(e, wrapped, col);
    if (r >= n) {
      info(e, "search hit BOTTOM, continuing at TOP");
    } else if (r < 0) {
      info(e, "search hit TOP, continuing at BOTTOM");
    } else {
      info(e, "%c%s", forward ? '/' : '?', regex_pattern(re));
    }
    return;
  }
  error(e, "E486: Pattern not found: %s", regex_pattern(re));
}

static void search_again(Editor *e, bool forward) {
  search_again_from(e, forward, e->row, e->col);
}

static bool is_word_cp(uint32_t c) {
  return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
         (c >= 'a' && c <= 'z') || c == '_';
}

/// `#`: searches backward for the word under (or after) the cursor, with
/// word boundaries, as vim does.
static void search_word(Editor *e, bool forward) {
  const Line *l = cur_line(e);
  int pos = e->col;
  if (pos >= l->len || !is_word_cp(l->cp[pos])) {
    while (pos < l->len && !is_word_cp(l->cp[pos])) pos++;
    if (pos >= l->len) {
      error(e, "E348: No string under cursor");
      return;
    }
  }
  int start = pos;
  while (start > 0 && is_word_cp(l->cp[start - 1])) start--;
  int end = pos;
  while (end < l->len && is_word_cp(l->cp[end])) end++;

  U32 pattern = {0};
  u32_push(&pattern, '\\');
  u32_push(&pattern, 'b');
  u32_add(&pattern, l->cp + start, (size_t)(end - start));
  u32_push(&pattern, '\\');
  u32_push(&pattern, 'b');

  char message[128];
  Regex *re =
      regex_new(pattern.data, pattern.len, true, false, message, sizeof message);
  if (!re) {
    u32_free(&pattern);
    error(e, "E383: Invalid search string: %s", message);
    return;
  }
  add_history('/', pattern.data, pattern.len);
  u32_free(&pattern);
  regex_free(e->last_search);
  e->last_search = re;
  e->search_forward = forward;
  search_again_from(e, forward, e->row, forward ? end - 1 : start);
}

/// `/` followed by Enter: searches for `text`, a JavaScript regular
/// expression. An empty `text` repeats the last search, as in vim.
static void start_search(Editor *e, const uint32_t *text, size_t len) {
  if (len > 0) {
    char message[128];
    Regex *re = regex_new(text, len, true, false, message, sizeof message);
    if (!re) {
      error(e, "E383: Invalid search string: %s", message);
      return;
    }
    regex_free(e->last_search);
    e->last_search = re;
  }
  e->search_forward = true;
  search_again(e, true);
}

// Substituting.

static void confirm_free(Confirm *c) {
  if (!c) return;
  substitute_free(c->sub);
  u16_free(&c->text);
  free(c->caps);
  free(c);
}

static void report_substitutions(Editor *e, int count, int lines) {
  if (count > 2) {
    info(e, "%d substitutions on %d line%s", count, lines,
         lines == 1 ? "" : "s");
  }
}

/// Ends the `:s` being confirmed: what was replaced becomes one change.
static void finish_confirm(Editor *e) {
  Confirm *c = e->confirm;
  e->confirm = NULL;
  e->mode = MODE_NORMAL;
  if (!c->found) {
    set_cursor(e, c->cursor_before.row, c->cursor_before.col);
    cancel_change(e);
    error(e, "E486: Pattern not found: %s", regex_pattern(c->regex));
  } else if (c->count == 0) {
    set_cursor(e, c->cursor_before.row, c->cursor_before.col);
    cancel_change(e);
  } else {
    set_cursor(e, c->last_changed,
               first_non_blank(e->lines.v[c->last_changed]));
    commit_change(e);
    report_substitutions(e, c->count, c->changed_rows);
  }
  confirm_free(c);
}

/// Moves to the next match of the `:s` being confirmed, or finishes it when
/// there is none.
static void confirm_next(Editor *e) {
  Confirm *c = e->confirm;
  while (c->row <= c->last_row) {
    const Line *l = e->lines.v[c->row];
    line_utf16(l, &c->text);
    if (c->from <= (int)c->text.len &&
        regex_search(c->regex, c->text.data, (int)c->text.len, c->from,
                     c->caps)) {
      c->found = true;
      set_cursor(e, c->row, col_at(l, c->caps[0]));
      return;
    }
    c->row++;
    c->from = 0;
  }
  finish_confirm(e);
}

/// Where to look for the match after the one being asked about, which ends
/// at `end` in `text`: one character further after an empty match, so it is
/// not found again.
static int next_from(const Confirm *c, const U16 *text, int end) {
  if (c->caps[1] > c->caps[0]) return end;
  if (end >= (int)text->len) return (int)text->len + 1;
  if (is_hi_surrogate(text->data[end]) && end + 1 < (int)text->len &&
      is_lo_surrogate(text->data[end + 1])) {
    return end + 2;
  }
  return end + 1;
}

/// `y` or Enter replaces the match, `n` skips it, Esc stops.
static void confirm_key(Editor *e, const Key *key) {
  Confirm *c = e->confirm;
  if (key->type == KEY_CR || (key->type == KEY_CHAR && key->cp == 'y')) {
    int start = c->caps[0], end = c->caps[1];
    U16 out = {0};
    u16_add(&out, c->text.data, (size_t)start);
    size_t before = out.len;
    substitute_expand(c->sub, c->regex, c->text.data, c->caps, &out);
    int replacement_len = (int)(out.len - before);
    u16_add(&out, c->text.data + end, c->text.len - (size_t)end);
    buf_set(e, c->row, line_from_utf16(&out));
    c->count++;
    if (c->last_changed != c->row) c->changed_rows++;
    c->last_changed = c->row;
    // Not inside the replacement.
    c->from = next_from(c, &out, start + replacement_len);
    u16_free(&out);
  } else if (key->type == KEY_CHAR && key->cp == 'n') {
    c->from = next_from(c, &c->text, c->caps[1]);
  } else if (key->type == KEY_ESC) {
    finish_confirm(e);
    return;
  } else {
    return;
  }
  confirm_next(e);
}

static int saturating_number(const char *digits) {
  long value = 0;
  for (; *digits; digits++) {
    value = value * 10 + (*digits - '0');
    if (value > INT_MAX / 2) value = INT_MAX / 2;
  }
  return (int)value;
}

static int address_row(const Editor *e, const char *address) {
  if (strcmp(address, ".") == 0) return e->row;
  if (strcmp(address, "$") == 0) return e->lines.n - 1;
  // Line 0 means line 1 here, as in vim.
  return imax(1, saturating_number(address)) - 1;
}

/// Rows of a command range, or false after showing an error.
static bool range_rows(Editor *e, const Substitute *sub, int *first,
                       int *last) {
  if (!sub->has_range) {
    *first = *last = e->row;
    return true;
  }
  if (sub->whole) {
    *first = 0;
    *last = e->lines.n - 1;
    return true;
  }
  *first = address_row(e, sub->first);
  *last = sub->last ? address_row(e, sub->last) : *first;
  if (*first >= e->lines.n || *last >= e->lines.n) {
    error(e, "E16: Invalid range");
    return false;
  }
  if (*first > *last) {
    error(e, "E493: Backwards range given");
    return false;
  }
  return true;
}

/// `:s`: replaces matches in the lines of its range (the cursor line by
/// default) as one change, and leaves the cursor on the last changed line,
/// as vim does. Its pattern becomes the last search pattern. `sub` is then
/// owned by this.
static void substitute(Editor *e, Substitute *sub) {
  int first, last;
  if (!range_rows(e, sub, &first, &last)) {
    substitute_free(sub);
    return;
  }
  Regex *re;
  char message[128];
  if (sub->pattern_len == 0) {
    load_last_search(e);
    const Regex *previous = e->last_search;
    if (!previous) {
      error(e, "E35: No previous regular expression");
      substitute_free(sub);
      return;
    }
    size_t len;
    const uint32_t *pattern = regex_pattern_cps(previous, &len);
    re = regex_new(pattern, len, true,
                   sub->ignore_case || regex_ignores_case(previous), message,
                   sizeof message);
  } else {
    re = regex_new(sub->pattern, sub->pattern_len, true, sub->ignore_case,
                   message, sizeof message);
  }
  if (!re) {
    error(e, "E383: Invalid search string: %s", message);
    substitute_free(sub);
    return;
  }
  regex_free(e->last_search);
  e->last_search = re;
  e->search_forward = true;
  e->hlsearch = true;

  begin_change(e);
  Pos cursor_before = {e->row, e->col};
  if (!sub->global) {
    Confirm *c = xcalloc(1, sizeof *c);
    c->sub = sub;
    c->regex = re;
    c->row = first;
    c->last_row = last;
    c->cursor_before = cursor_before;
    c->caps = caps_for(re);
    c->last_changed = -1;
    e->confirm = c;
    e->mode = MODE_CONFIRM;
    clear_message(e);
    confirm_next(e);
    return;
  }

  int count = 0, lines = 0, last_row = -1;
  int *caps = caps_for(re);
  U16 text = {0}, out = {0};
  for (int r = first; r <= last; r++) {
    line_utf16(e->lines.v[r], &text);
    int len = (int)text.len;
    out.len = 0;
    int n = 0, copied = 0, pos = 0;
    while (pos <= len && regex_search(re, text.data, len, pos, caps)) {
      n++;
      u16_add(&out, text.data + copied, (size_t)(caps[0] - copied));
      substitute_expand(sub, re, text.data, caps, &out);
      copied = caps[1];
      pos = regex_next_from(re, text.data, len, caps[0], caps[1]);
    }
    if (n == 0) continue;
    u16_add(&out, text.data + copied, (size_t)(len - copied));
    count += n;
    lines++;
    last_row = r;
    if (out.len != text.len ||
        memcmp(out.data, text.data, out.len * sizeof *out.data) != 0) {
      buf_set(e, r, line_from_utf16(&out));
    }
  }
  free(caps);
  u16_free(&text);
  u16_free(&out);
  substitute_free(sub);
  if (count == 0) {
    cancel_change(e);
    error(e, "E486: Pattern not found: %s", regex_pattern(re));
    return;
  }
  set_cursor(e, last_row, first_non_blank(e->lines.v[last_row]));
  commit_change(e);
  report_substitutions(e, count, lines);
}

// Writing the file.

static bool is_regular_file(const char *path) {
  struct stat st;
  return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static bool is_writable(const char *path) {
  int fd = open(path, O_WRONLY | O_APPEND);
  if (fd < 0) return false;
  close(fd);
  return true;
}

static bool write_buffer(Editor *e, bool force) {
  const char *p = e->path;
  if (!p) {
    error(e, "E32: No file name");
    return false;
  }
  bool exists = is_regular_file(p);
  bool empty = e->loaded_empty && e->lines.n == 1 && e->lines.v[0]->len == 0;
  U32 text = {0};
  if (!empty) {
    const char *eol = line_ending_text(e->line_ending);
    for (int i = 0; i < e->lines.n; i++) {
      u32_add(&text, e->lines.v[i]->cp, (size_t)e->lines.v[i]->len);
      for (const char *c = eol; *c; c++) u32_push(&text, (uint32_t)*c);
    }
  }
  Str data = {0};
  bool encoded = encode_text(&data, text.data, text.len, e->encoding);
  u32_free(&text);
  if (!encoded) {
    error(e, "E513: Write error, conversion failed (%s)",
          encoding_label(e->encoding));
    str_free(&data);
    return false;
  }
  if (exists && !force && !is_writable(p)) {
    error(e, "E45: 'readonly' option is set (add ! to override)");
    str_free(&data);
    return false;
  }
  bool ok = write_file(p, data.data ? data.data : "", data.len, true);
  size_t size = data.len;
  str_free(&data);
  if (!ok) {
    error(e, "E212: Can't open file for writing");
    return false;
  }
  e->saved_id = current_id(e);
  info(e, "\"%s\" %s%dL, %zuB written", p, exists ? "" : "[New] ",
       empty ? 0 : e->lines.n, size);
  return true;
}

/// Quits, remembering where the cursor was for the next time.
static void quit(Editor *e) {
  if (e->path) positions_set(e->path, e->row, e->col);
  e->quit = true;
}

// The command line.

/// Sets the command line to `text`, with the cursor at its end.
static void set_cmdline(Editor *e, const uint32_t *text, size_t len) {
  e->cmdline.len = 0;
  u32_add(&e->cmdline, text, len);
  e->cmd_pos = (int)len;
}

/// Inserts `text` at the cursor of the command line.
static void insert_cmd(Editor *e, const uint32_t *text, size_t len) {
  U32 next = {0};
  u32_add(&next, e->cmdline.data, (size_t)e->cmd_pos);
  u32_add(&next, text, len);
  u32_add(&next, e->cmdline.data + e->cmd_pos,
          e->cmdline.len - (size_t)e->cmd_pos);
  u32_free(&e->cmdline);
  e->cmdline = next;
  e->cmd_pos += (int)len;
  e->history_index = e->history.len;
}

/// Up / Down on the command line: shows the previous or next history entry
/// for this prompt that starts with what was typed, as vim does. Going past
/// the newest one shows what was typed again.
static void browse_history(Editor *e, bool older) {
  if (e->history_index == e->history.len) {
    e->history_typed.len = 0;
    u32_add(&e->history_typed, e->cmdline.data, e->cmdline.len);
  }
  Str start = {0};
  str_addc(&start, e->cmd_prefix);
  utf8_encode(&start, e->history_typed.data, e->history_typed.len);
  long i = (long)e->history_index;
  for (;;) {
    i += older ? -1 : 1;
    if (i < 0) break;
    if (i >= (long)e->history.len) {
      e->history_index = e->history.len;
      set_cmdline(e, e->history_typed.data, e->history_typed.len);
      break;
    }
    const char *entry = e->history.data[i];
    if (strncmp(entry, start.data, start.len) != 0) continue;
    e->history_index = (size_t)i;
    U32 text = {0};
    utf8_decode(&text, (const uint8_t *)entry + 1, strlen(entry + 1));
    set_cmdline(e, text.data, text.len);
    u32_free(&text);
    break;
  }
  str_free(&start);
}

static void add_history(char prefix, const uint32_t *cmd, size_t len) {
  Str entry = {0};
  str_addc(&entry, prefix);
  utf8_encode(&entry, cmd, len);
  history_add(entry.data);
  str_free(&entry);
}

static void execute(Editor *e, const uint32_t *cmd, size_t len) {
  // Not trimmed at the end: trailing spaces may be part of a replacement.
  size_t start = 0;
  while (start < len && is_space_cp(cmd[start])) start++;
  U16 units = {0};
  utf16_encode(&units, cmd + start, len - start);
  Substitute *sub = NULL;
  char *message = NULL;
  int parsed = substitute_parse(units.data, (int)units.len, &sub, &message);
  u16_free(&units);
  if (parsed < 0) {
    error(e, "%s", message);
    free(message);
    return;
  }
  if (parsed > 0) {
    substitute(e, sub);
    return;
  }

  size_t end = len;
  while (end > start && is_space_cp(cmd[end - 1])) end--;
  Str trimmed = {0};
  utf8_encode(&trimmed, cmd + start, end - start);
  const char *c = str_cstr(&trimmed);
  size_t n = strlen(c);
  bool digits = n > 0 && strspn(c, "0123456789") == n;
  if (n == 0) {
    // Nothing.
  } else if (digits) {
    // :N jumps to line N, clamped to the buffer, at its first non-blank.
    int row = imax(0, imin(saturating_number(c) - 1, e->lines.n - 1));
    set_cursor(e, row, first_non_blank(e->lines.v[row]));
  } else if (strcmp(c, "w") == 0) {
    write_buffer(e, false);
  } else if (strcmp(c, "w!") == 0) {
    write_buffer(e, true);
  } else if (strcmp(c, "q") == 0) {
    if (modified(e)) {
      error(e, "E37: No write since last change (add ! to override)");
    } else {
      quit(e);
    }
  } else if (strcmp(c, "q!") == 0) {
    quit(e);
  } else if (strcmp(c, "wq") == 0) {
    if (write_buffer(e, false)) quit(e);
  } else if (n >= 3 && strncmp("nohlsearch", c, n) == 0) {
    // :noh, :nohl, ... :nohlsearch
    e->hlsearch = false;
  } else {
    error(e, "E492: Not an editor command: %s", c);
  }
  str_free(&trimmed);
}

static void command_key(Editor *e, const Key *key) {
  switch (key->type) {
    case KEY_ESC:
      e->mode = MODE_NORMAL;
      set_cmdline(e, NULL, 0);
      break;
    case KEY_CR: {
      U32 cmd = e->cmdline;
      e->cmdline = (U32){0};
      e->mode = MODE_NORMAL;
      e->cmd_pos = 0;
      if (e->cmd_prefix == '/') {
        if (cmd.len > 0) add_history('/', cmd.data, cmd.len);
        start_search(e, cmd.data, cmd.len);
      } else {
        // Of `:` commands, only those on every line (`:%s/...`) are kept.
        if (cmd.len > 0 && cmd.data[0] == '%') {
          add_history(':', cmd.data, cmd.len);
        }
        execute(e, cmd.data, cmd.len);
      }
      u32_free(&cmd);
      break;
    }
    case KEY_BS:
      if (e->cmdline.len == 0) {
        e->mode = MODE_NORMAL;
      } else if (e->cmd_pos > 0) {
        // Deletes the character before the cursor; nothing at the start, as
        // in vim.
        memmove(e->cmdline.data + e->cmd_pos - 1, e->cmdline.data + e->cmd_pos,
                (e->cmdline.len - (size_t)e->cmd_pos) * sizeof(uint32_t));
        e->cmdline.len--;
        e->cmd_pos--;
        e->history_index = e->history.len;
      }
      break;
    case KEY_LEFT:
      if (e->cmd_pos > 0) e->cmd_pos--;
      break;
    case KEY_RIGHT:
      if (e->cmd_pos < (int)e->cmdline.len) e->cmd_pos++;
      break;
    case KEY_UP:
      browse_history(e, true);
      break;
    case KEY_DOWN:
      browse_history(e, false);
      break;
    case KEY_CHAR:
      insert_cmd(e, &key->cp, 1);
      break;
    default:
      break;
  }
}

// Normal and visual mode.

static void finish_paste(Editor *e);

/// `p`: pastes the shared register, as it holds the latest yank of any uim:
/// that of the terminal if it has one, otherwise that in the file.
static void request_paste(Editor *e) {
  if (!e->out || e->shared_register == 0) {
    read_register_file(e);
    paste(e);
    return;
  }
  e->waiting_for_register = true;
  request_register(e);
}

static void normal_key(Editor *e, const Key *key) {
  uint32_t ch = key->type == KEY_CHAR ? key->cp : 0;
  char op = e->pending_op;
  bool has_count = e->has_count;
  int count = e->count;
  if (op) {
    e->pending_op = 0;
    e->has_count = false;
    if (ch == (uint32_t)op) {
      if (op == 'y') {
        yank_lines(e, has_count ? count : 1);
      } else {
        delete_lines(e, has_count ? count : 1);
      }
    }
    return;
  }
  // A count: 1-9, then any digits (0 alone is not one).
  if (ch >= '0' && ch <= '9' && (has_count || ch != '0')) {
    long next = (long)(has_count ? count : 0) * 10 + (long)(ch - '0');
    e->count = next > INT_MAX / 2 ? INT_MAX / 2 : (int)next;
    e->has_count = true;
    return;
  }
  // Only `yy` and `dd` use the count; other commands drop it.
  if (ch != 'y' && ch != 'd') e->has_count = false;
  if (move(e, key)) return;
  if (key->type == KEY_CTRL_R) {
    redo_change(e);
    return;
  }
  switch (ch) {
    case 'i':
      start_insert(e, e->col);
      break;
    case 'a':
      start_insert(e, cur_line(e)->len == 0 ? 0 : e->col + 1);
      break;
    case 'v':
      e->mode = MODE_VISUAL;
      e->anchor = (Pos){e->row, e->col};
      clear_message(e);
      break;
    case 'y':
    case 'd':
      e->pending_op = (char)ch;
      break;
    case 'x':
      delete_char(e);
      break;
    case 'p':
      request_paste(e);
      break;
    case 'u':
      undo_change(e);
      break;
    case ':':
    case '/':
      e->mode = MODE_COMMAND;
      e->cmd_prefix = (char)ch;
      set_cmdline(e, NULL, 0);
      clear_message(e);
      // Read each time, for entries added by other uims.
      strlist_free(&e->history);
      history_read(&e->history);
      e->history_index = e->history.len;
      break;
    case '#':
      search_word(e, false);
      break;
    case 'n':
      search_again(e, e->search_forward);
      break;
    case 'N':
      search_again(e, !e->search_forward);
      break;
    default:
      break;
  }
}

static void visual_key(Editor *e, const Key *key) {
  if (move(e, key)) return;
  uint32_t ch = key->type == KEY_CHAR ? key->cp : 0;
  if (ch == 'y') {
    yank_selection(e);
  } else if (ch == 'd' || ch == 'x') {
    // `x` deletes the selection, as `d` does.
    delete_selection(e);
  } else if (ch == 'v' || key->type == KEY_ESC) {
    e->mode = MODE_NORMAL;
  }
}

// The shared register.

static void receive_register(Editor *e, const Key *key) {
  e->shared_register = 1;
  Str reply = {0};
  utf8_encode(&reply, key->text, key->text_len);
  Register *reg = decode_register(str_cstr(&reply), reply.len);
  str_free(&reply);
  if (reg) {
    register_free(e->reg);
    e->reg = reg;
  }
  if (e->waiting_for_register) finish_paste(e);
}

static void finish_paste(Editor *e) {
  e->waiting_for_register = false;
  paste(e);
  while (e->queued_next < e->queued.len && !e->waiting_for_register &&
         !e->quit) {
    // The key stays in the list while it is handled, which may add more.
    Key key = e->queued.data[e->queued_next];
    e->queued.data[e->queued_next++].text = NULL;
    editor_handle_key(e, &key);
    free(key.text);
  }
  if (e->queued_next == e->queued.len) {
    keys_free(&e->queued);
    e->queued_next = 0;
  }
}

static void queue_key(Editor *e, const Key *key) {
  Keys *q = &e->queued;
  if (q->len == q->cap) {
    q->cap = q->cap ? q->cap * 2 : 16;
    q->data = xrealloc(q->data, q->cap * sizeof *q->data);
  }
  Key copy = *key;
  if (key->text) {
    copy.text = xmalloc((key->text_len ? key->text_len : 1) * sizeof *key->text);
    memcpy(copy.text, key->text, key->text_len * sizeof *key->text);
  }
  q->data[q->len++] = copy;
}

void editor_handle_key(Editor *e, const Key *key) {
  if (key->type == KEY_REGISTER) {
    receive_register(e, key);
    return;
  }
  if (e->waiting_for_register) {
    queue_key(e, key);
    return;
  }
  if (key->type == KEY_PASTE) {
    paste_text(e, key->text, key->text_len);
    return;
  }
  switch (e->mode) {
    case MODE_NORMAL: normal_key(e, key); break;
    case MODE_INSERT: insert_key(e, key); break;
    case MODE_VISUAL: visual_key(e, key); break;
    case MODE_COMMAND: command_key(e, key); break;
    case MODE_CONFIRM: confirm_key(e, key); break;
  }
}

void editor_interrupt(Editor *e) {
  e->pending_op = 0;
  e->has_count = false;
  if (e->mode == MODE_NORMAL) {
    info(e, "Type  :q!  and press <Enter> to abandon all changes and exit uim");
  } else if (e->mode == MODE_INSERT) {
    leave_insert(e);
  } else if (e->mode == MODE_CONFIRM) {
    // Stops asking, keeping what was replaced so far.
    finish_confirm(e);
  } else {
    e->mode = MODE_NORMAL;
    set_cmdline(e, NULL, 0);
  }
}

bool editor_quit(const Editor *e) { return e->quit; }

void editor_set_output(Editor *e, Str *out) { e->out = out; }

void editor_probe_shared_register(Editor *e) { request_register(e); }

int editor_shared_register(const Editor *e) { return e->shared_register; }

int editor_register_request(const Editor *e) { return e->register_request; }

bool editor_waiting_for_register(const Editor *e) {
  return e->waiting_for_register;
}

void editor_register_timed_out(Editor *e, int request) {
  if (request != e->register_request) return;
  if (e->shared_register < 0) e->shared_register = 0;
  if (!e->waiting_for_register) return;
  if (e->shared_register == 0) read_register_file(e);
  finish_paste(e);
}

// Opening a file.

/// Moves the cursor to where the file was left last time, as vim's
/// defaults.vim does: not if that line no longer exists, and to the end of
/// the line if it is now shorter.
static void restore_position(Editor *e) {
  int row, col;
  if (!e->path || !positions_get(e->path, &row, &col)) return;
  if (row >= e->lines.n) return;
  set_cursor(e, row, col);
  e->center_on_render = true;
}

static bool load(Editor *e, char **message) {
  const char *p = e->path;
  if (!p) return true;
  struct stat st;
  if (stat(p, &st) != 0 && errno == ENOENT) {
    info(e, "\"%s\" [New]", p);
    return true;
  }
  size_t size;
  char *bytes = read_file(p, &size);
  if (!bytes) {
    *message = xasprintf("%s: %s", p, strerror(errno));
    return false;
  }
  U32 text = {0};
  e->encoding = decode_text(&text, (const uint8_t *)bytes, size);
  free(bytes);
  e->line_ending = detect_line_ending(text.data, text.len);

  // Lines end at any of CRLF, CR and LF; what follows the last line break
  // is a line only if there is something.
  lines_free(&e->lines);
  size_t start = 0;
  for (size_t i = 0; i < text.len; i++) {
    uint32_t c = text.data[i];
    if (c != '\n' && c != '\r') continue;
    lines_push(&e->lines, line_new(text.data + start, (int)(i - start)));
    if (c == '\r' && i + 1 < text.len && text.data[i + 1] == '\n') i++;
    start = i + 1;
  }
  if (start < text.len || text.len == 0) {
    lines_push(&e->lines,
               line_new(text.data + start, (int)(text.len - start)));
  }
  e->loaded_empty = text.len == 0;
  info(e, "\"%s\" %dL, %zuB", p, text.len == 0 ? 0 : e->lines.n, size);
  u32_free(&text);
  return true;
}

Editor *editor_new(const char *path, char **message) {
  Editor *e = xcalloc(1, sizeof *e);
  e->path = path ? xstrdup(path) : NULL;
  e->colors = colors_load();
  e->highlighter = highlighter_for_path(path, e->colors);
  e->highlighted = -1;
  lines_push(&e->lines, line_new(NULL, 0));
  e->loaded_empty = true;
  e->encoding = ENC_UTF8;
  e->line_ending = EOL_LF;
  e->cmd_prefix = ':';
  e->search_forward = true;
  e->auto_indent_row = -1;
  e->next_id = 1;
  e->text_rows = 1;
  e->shared_register = -1;
  if (!load(e, message)) {
    editor_free(e);
    return NULL;
  }
  for (int i = 0; i < e->lines.n; i++) {
    e->total_bytes += line_doc_bytes(e->lines.v[i]);
  }
  restore_position(e);
  if (colors_error(e->colors)) error(e, "%s", colors_error(e->colors));
  return e;
}

void editor_free(Editor *e) {
  if (!e) return;
  free(e->path);
  highlighter_free(e->highlighter);
  colors_free(e->colors);
  lines_free(&e->lines);
  u32_free(&e->cmdline);
  regex_free(e->last_search);
  strlist_free(&e->history);
  u32_free(&e->history_typed);
  confirm_free(e->confirm);
  free(e->message);
  register_free(e->reg);
  hunks_free(&e->pending_hunks);
  changes_clear(&e->undo);
  free(e->undo.v);
  changes_clear(&e->redo);
  free(e->redo.v);
  for (int i = 0; i < e->screen_rows; i++) str_free(&e->screen[i]);
  free(e->screen);
  str_free(&e->screen_cursor);
  keys_free(&e->queued);
  free(e);
}

// The screen.

/// Column ranges (start inclusive, end exclusive) of the search matches in
/// the line, left to right, as pairs in `out`; none when search highlighting
/// is off. Matches do not overlap, and empty ones are left out as they have
/// nothing to color.
static void search_matches(const Editor *e, const Line *l, U32 *out) {
  out->len = 0;
  Regex *re = e->last_search;
  if (!e->hlsearch || !re) return;
  U16 text = {0};
  line_utf16(l, &text);
  int len = (int)text.len;
  int *caps = caps_for(re);
  int pos = 0;
  while (pos <= len && regex_search(re, text.data, len, pos, caps)) {
    if (caps[1] > caps[0]) {
      u32_push(out, (uint32_t)col_at(l, caps[0]));
      u32_push(out, (uint32_t)col_at(l, caps[1]));
    }
    pos = regex_next_from(re, text.data, len, caps[0], caps[1]);
  }
  free(caps);
  u16_free(&text);
}

static void render_line(const Editor *e, Str *out, int r, int cols,
                        const Pos *sel, const char **styles,
                        const U32 *matches) {
  const Line *l = e->lines.v[r];
  const char *cursor_style = colors_cursor_style(e->colors);
  const char *match_style = colors_search_style(e->colors, false);
  const char *current_style = colors_search_style(e->colors, true);
  size_t m = 0;
  int right = e->left + cols;
  // Current attributes; no style is the default color.
  bool reversed = false;
  Str style = {0};
  Str s = {0};
  bool has_style = false;
  int d = 0;
  for (int i = 0; i < l->len; i++) {
    int w = cell_width(l->cp[i]);
    int start = d;
    d += w;
    if (d <= e->left && w > 0) continue;
    if (start >= right) break;
    bool rev = false;
    if (sel) {
      bool after_start =
          sel[0].row != r ? sel[0].row < r : sel[0].col <= i;
      bool before_end = sel[1].row != r ? r < sel[1].row : i <= sel[1].col;
      rev = after_start && before_end;
    }
    // Search style of this column (columns are asked for in order).
    const char *search = NULL;
    while (m < matches->len && (int)matches->data[m + 1] <= i) m += 2;
    if (m < matches->len && i >= (int)matches->data[m]) {
      bool current = r == e->row && (int)matches->data[m] <= e->col &&
                     e->col < (int)matches->data[m + 1];
      search = current ? current_style : match_style;
    }
    // The search colors go after the syntax color, and the cursor color goes
    // last so the character under the cursor stays readable.
    str_clear(&s);
    if (styles && styles[i] && styles[i][0]) str_adds(&s, styles[i]);
    if (search && search[0]) {
      if (s.len) str_addc(&s, ';');
      str_adds(&s, search);
    }
    if (e->mode != MODE_COMMAND && r == e->row && i == e->col && cursor_style &&
        cursor_style[0]) {
      if (s.len) str_addc(&s, ';');
      str_adds(&s, cursor_style);
    }
    bool same_style = s.len == 0
                          ? !has_style
                          : has_style && s.len == style.len &&
                                memcmp(s.data, style.data, s.len) == 0;
    if (rev != reversed || !same_style) {
      str_adds(out, "\x1b[0m");
      if (rev) str_adds(out, "\x1b[7m");
      if (s.len) str_addf(out, "\x1b[%sm", s.data);
      reversed = rev;
      has_style = s.len > 0;
      str_clear(&style);
      if (s.len) str_add(&style, s.data, s.len);
    }
    if (start < e->left || d > right) {
      // Partially visible wide character or tab.
      str_spaces(out, imin(d, right) - imax(start, e->left));
    } else {
      add_glyph(out, l->cp[i], w);
    }
  }
  if (reversed || has_style) str_adds(out, "\x1b[0m");
  if (l->len == 0 && e->left == 0 && sel) {
    bool after_start = sel[0].row != r ? sel[0].row < r : sel[0].col <= 0;
    bool before_end = sel[1].row != r ? r < sel[1].row : 0 <= sel[1].col;
    if (after_start && before_end) str_adds(out, "\x1b[7m \x1b[0m");
  }
  str_free(&style);
  str_free(&s);
}

/// Adds the command line in `cols` with the character at the cursor reversed
/// (a space after the end), and returns its width. When it does not fit, its
/// start is cut so that the cursor stays in view.
static int add_cmdline(const Editor *e, Str *out, int cols) {
  const uint32_t *runes = e->cmdline.data;
  int len = (int)e->cmdline.len;
  uint32_t at = e->cmd_pos < len ? runes[e->cmd_pos] : ' ';
  int at_width = cell_width(at);
  U32 before = {0};
  u32_push(&before, (uint32_t)e->cmd_prefix);
  u32_add(&before, runes, (size_t)e->cmd_pos);
  int skip = 0;
  while (skip < (int)before.len &&
         text_width(before.data + skip, (int)before.len - skip) + at_width >
             cols) {
    skip++;
  }
  int used = add_fitted(out, before.data + skip, (int)before.len - skip, cols);
  u32_free(&before);
  if (used + at_width > cols) return used;
  str_adds(out, "\x1b[7m");
  used += add_fitted(out, &at, 1, cols - used);
  str_adds(out, "\x1b[27m");
  if (e->cmd_pos + 1 < len) {
    used += add_fitted(out, runes + e->cmd_pos + 1, len - e->cmd_pos - 1,
                       cols - used);
  }
  return used;
}

static int add_fitted_utf8(Str *out, const char *text, int cols) {
  U32 cps = {0};
  utf8_decode(&cps, (const uint8_t *)text, strlen(text));
  int used = add_fitted(out, cps.data, (int)cps.len, cols);
  u32_free(&cps);
  return used;
}

/// The bottom line: black on white, with the mode, command line or message
/// on the left and the file's encoding and line ending on the right.
static void render_status(const Editor *e, Str *out, int cols) {
  static const char bar[] = "\x1b[0;30;107m";
  char *right = xasprintf("%s / %s", encoding_label(e->encoding),
                          line_ending_label(e->line_ending));
  int right_width = (int)strlen(right);
  // Keep one column between the two, and drop the right part if it does not
  // fit.
  bool show_right = right_width + 2 <= cols;
  int left_cols = show_right ? cols - right_width - 1 : cols;
  str_adds(out, bar);
  int used = 0;
  switch (e->mode) {
    case MODE_COMMAND:
      used = add_cmdline(e, out, left_cols);
      break;
    case MODE_INSERT:
      str_adds(out, "\x1b[1m");
      used = add_fitted_utf8(out, "-- INSERT --", left_cols);
      break;
    case MODE_VISUAL:
      str_adds(out, "\x1b[1m");
      used = add_fitted_utf8(out, "-- VISUAL --", left_cols);
      break;
    case MODE_CONFIRM: {
      const Confirm *c = e->confirm;
      if (c && c->found) {
        U16 text = {0};
        static const uint16_t head[] = {'r', 'e', 'p', 'l', 'a', 'c', 'e',
                                        ' ', 'w', 'i', 't', 'h', ' '};
        static const uint16_t tail[] = {'?', ' ', '(', 'Y', '/', 'n', ')'};
        u16_add(&text, head, sizeof head / sizeof head[0]);
        substitute_expand(c->sub, c->regex, c->text.data, c->caps, &text);
        u16_add(&text, tail, sizeof tail / sizeof tail[0]);
        U32 cps = {0};
        utf16_decode(&cps, text.data, text.len);
        used = add_fitted(out, cps.data, (int)cps.len, left_cols);
        u32_free(&cps);
        u16_free(&text);
      }
      break;
    }
    case MODE_NORMAL:
      if (e->message_is_error) str_adds(out, "\x1b[97;41m");
      if (e->message) used = add_fitted_utf8(out, e->message, left_cols);
      break;
  }
  str_adds(out, bar);
  str_spaces(out, left_cols - used);
  if (show_right) {
    str_addc(out, ' ');
    str_adds(out, right);
  }
  str_adds(out, "\x1b[0m");
  free(right);
}

static const uint32_t *editor_buffer_line(const void *ctx, int row, int *len) {
  const Editor *e = ctx;
  const Line *l = e->lines.v[row];
  *len = l->len;
  return l->cp;
}

static HighlightBuffer highlight_buffer(const Editor *e) {
  return (HighlightBuffer){
      .count = e->lines.n,
      .ctx = e,
      .line = editor_buffer_line,
  };
}

/// Parses the buffer again if it changed since the last time.
static void update_highlighter(Editor *e) {
  if (e->highlighted == e->version) return;
  highlighter_update(e->highlighter, highlight_buffer(e));
  e->highlighted = e->version;
}

void editor_render(Editor *e, Str *out, int rows, int cols) {
  int text_rows = e->text_rows = imax(1, rows - 1);
  if (cols < 1) cols = 1;
  if (e->center_on_render) {
    e->center_on_render = false;
    if (e->row < e->top || e->row >= e->top + text_rows) {
      e->top = imax(0, e->row - text_rows / 2);
    }
  }
  if (e->row < e->top) e->top = e->row;
  if (e->row >= e->top + text_rows) e->top = e->row - text_rows + 1;

  const Line *l = cur_line(e);
  int cur_disp = disp_col(l->cp, l->len, e->col);
  int cur_width = e->col < l->len ? imax(1, cell_width(l->cp[e->col])) : 1;
  if (cur_disp < e->left) e->left = cur_disp;
  if (cur_disp + cur_width > e->left + cols) {
    e->left = cur_disp + cur_width - cols;
  }

  Pos sel[2];
  if (e->mode == MODE_VISUAL) selection(e, &sel[0], &sel[1]);
  int first = e->top;
  int last = imin(e->top + text_rows, e->lines.n);

  const char ***styles = NULL;
  if (e->highlighter && last > first) {
    update_highlighter(e);
    int n = last - first;
    styles = xmalloc((size_t)n * sizeof *styles);
    for (int i = 0; i < n; i++) {
      int len = e->lines.v[first + i]->len;
      styles[i] = xmalloc((size_t)imax(len, 1) * sizeof **styles);
    }
    highlighter_styles(e->highlighter, highlight_buffer(e), first, last,
                       styles);
  }

  // Send everything if the terminal's size changed.
  int screen_rows = text_rows + 1;
  if (e->screen_rows != screen_rows || e->screen_cols != cols) {
    for (int i = 0; i < e->screen_rows; i++) str_free(&e->screen[i]);
    e->screen = xrealloc(e->screen, (size_t)screen_rows * sizeof *e->screen);
    memset(e->screen, 0, (size_t)screen_rows * sizeof *e->screen);
    e->screen_rows = screen_rows;
    e->screen_cols = cols;
    str_clear(&e->screen_cursor);
  }

  bool hidden = false;
  Str row = {0};
  U32 matches = {0};
  for (int i = 0; i < screen_rows; i++) {
    str_clear(&row);
    // Each row sets its own attributes, as the one above it may not be sent.
    str_adds(&row, "\x1b[0m");
    if (i == text_rows) {
      render_status(e, &row, cols);
    } else if (e->top + i < e->lines.n) {
      int r = e->top + i;
      search_matches(e, e->lines.v[r], &matches);
      render_line(e, &row, r, cols, e->mode == MODE_VISUAL ? sel : NULL,
                  styles ? styles[i] : NULL, &matches);
      str_adds(&row, "\x1b[K");
    } else {
      str_adds(&row, "\x1b[94m~\x1b[0m\x1b[K");
    }
    // A terminal of one row only has room for the status line.
    if (i < text_rows && i >= rows - 1) continue;
    Str *shown = &e->screen[i];
    if (shown->len == row.len && shown->data &&
        memcmp(shown->data, row.data, row.len) == 0) {
      continue;
    }
    if (!hidden) {
      str_adds(out, "\x1b[?25l");
      hidden = true;
    }
    str_addf(out, "\x1b[%d;1H", imin(i + 1, rows));
    str_add(out, row.data, row.len);
    str_clear(shown);
    str_add(shown, row.data, row.len);
  }
  str_free(&row);
  u32_free(&matches);
  if (styles) {
    for (int i = 0; i < last - first; i++) free(styles[i]);
    free(styles);
  }

  // On the command line, the status line shows the cursor as a reversed
  // character, and the terminal's cursor stays hidden so that it does not
  // reverse it back.
  Str cursor = {0};
  if (e->mode != MODE_COMMAND) {
    str_addf(&cursor, "\x1b[%d;%dH\x1b[?25h", e->row - e->top + 1,
             cur_disp - e->left + 1);
  } else {
    str_adds(&cursor, "\x1b[?25l");
  }
  // Sending rows moved and hid the cursor.
  if (hidden || e->screen_cursor.len != cursor.len ||
      memcmp(e->screen_cursor.data, cursor.data, cursor.len) != 0) {
    if (!(hidden && e->mode == MODE_COMMAND)) {
      str_add(out, cursor.data, cursor.len);
    }
    str_clear(&e->screen_cursor);
    str_add(&e->screen_cursor, cursor.data, cursor.len);
  }
  str_free(&cursor);
}

void editor_redraw(Editor *e) {
  for (int i = 0; i < e->screen_rows; i++) str_free(&e->screen[i]);
  e->screen_rows = 0;
}
