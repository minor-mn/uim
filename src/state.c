#include "state.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

char *state_path(const char *name) {
  const char *home = getenv("HOME");
  if (!home) return NULL;
  return xasprintf("%s/.local/state/uim/%s", home, name);
}

static void strlist_push(StrList *list, char *s) {
  if (list->len == list->cap) {
    list->cap = list->cap ? list->cap * 2 : 16;
    list->data = xrealloc(list->data, list->cap * sizeof *list->data);
  }
  list->data[list->len++] = s;
}

void strlist_free(StrList *list) {
  for (size_t i = 0; i < list->len; i++) free(list->data[i]);
  free(list->data);
  list->data = NULL;
  list->len = list->cap = 0;
}

/// The lines of the file (ended by LF, CRLF or CR), or false if it cannot
/// be read as UTF-8.
static bool read_lines(const char *path, StrList *out) {
  size_t len;
  char *text = read_file(path, &len);
  if (!text) return false;
  if (!utf8_valid((const uint8_t *)text, len)) {
    free(text);
    return false;
  }
  size_t start = 0;
  for (size_t i = 0; i < len; i++) {
    if (text[i] != '\n' && text[i] != '\r') continue;
    strlist_push(out, xstrndup(text + start, i - start));
    if (text[i] == '\r' && i + 1 < len && text[i + 1] == '\n') i++;
    start = i + 1;
  }
  if (start < len) strlist_push(out, xstrndup(text + start, len - start));
  free(text);
  return true;
}

/// Replaces `path` by a file with `contents`, by a rename.
static void replace_file(const char *path, const Str *contents) {
  if (!make_parent_dirs(path)) return;
  char *tmp = xasprintf("%s.%ld.tmp", path, (long)getpid());
  if (!write_file(tmp, contents->data ? contents->data : "", contents->len,
                  true) ||
      rename(tmp, path) != 0) {
    unlink(tmp);
  }
  free(tmp);
}

void history_read(StrList *out) {
  char *path = state_path("history");
  if (!path) return;
  StrList lines = {0};
  if (read_lines(path, &lines)) {
    for (size_t i = 0; i < lines.len; i++) {
      if (lines.data[i][0]) {
        strlist_push(out, lines.data[i]);
        lines.data[i] = NULL;
      }
    }
  }
  strlist_free(&lines);
  free(path);
}

void history_add(const char *entry) {
  char *path = state_path("history");
  if (!path) return;
  StrList entries = {0};
  history_read(&entries);
  size_t n = 0;
  for (size_t i = 0; i < entries.len; i++) {
    if (strcmp(entries.data[i], entry) == 0) {
      free(entries.data[i]);
    } else {
      entries.data[n++] = entries.data[i];
    }
  }
  entries.len = n;
  strlist_push(&entries, xstrdup(entry));
  Str contents = {0};
  size_t first = entries.len > HISTORY_LIMIT ? entries.len - HISTORY_LIMIT : 0;
  for (size_t i = first; i < entries.len; i++) {
    str_adds(&contents, entries.data[i]);
    str_addc(&contents, '\n');
  }
  replace_file(path, &contents);
  str_free(&contents);
  strlist_free(&entries);
  free(path);
}

typedef struct {
  int row, col;
  char *path;
} Position;

typedef struct {
  Position *data;
  size_t len, cap;
} PositionList;

static void position_push(PositionList *list, int row, int col, char *path) {
  if (list->len == list->cap) {
    list->cap = list->cap ? list->cap * 2 : 16;
    list->data = xrealloc(list->data, list->cap * sizeof *list->data);
  }
  list->data[list->len++] = (Position){row, col, path};
}

static void positions_free(PositionList *list) {
  for (size_t i = 0; i < list->len; i++) free(list->data[i].path);
  free(list->data);
}

/// A number of digits only, up to `end`; -1 for anything else.
static int parse_number(const char *s, const char *end) {
  if (s == end) return -1;
  long value = 0;
  for (; s < end; s++) {
    if (*s < '0' || *s > '9') return -1;
    value = value * 10 + (*s - '0');
    if (value > INT_MAX) return -1;
  }
  return (int)value;
}

/// The entries, oldest first; empty if the file cannot be read.
static void positions_read(const char *path, PositionList *out) {
  StrList lines = {0};
  if (read_lines(path, &lines)) {
    for (size_t i = 0; i < lines.len; i++) {
      const char *line = lines.data[i];
      const char *tab1 = strchr(line, '\t');
      const char *tab2 = tab1 ? strchr(tab1 + 1, '\t') : NULL;
      if (!tab2) continue;
      int row = parse_number(line, tab1);
      int col = parse_number(tab1 + 1, tab2);
      if (row < 0 || col < 0) continue;
      position_push(out, row, col, xstrdup(tab2 + 1));
    }
  }
  strlist_free(&lines);
}

/// `file` with symbolic links resolved, so every way of naming a file finds
/// the same entry; NULL if it does not exist or its name cannot be kept on
/// one line.
static char *position_key(const char *file) {
  if (strchr(file, '\n') || strchr(file, '\r')) return NULL;
  return realpath(file, NULL);
}

bool positions_get(const char *file, int *row, int *col) {
  char *path = state_path("positions");
  char *key = path ? position_key(file) : NULL;
  bool found = false;
  if (key) {
    PositionList entries = {0};
    positions_read(path, &entries);
    for (size_t i = entries.len; i-- > 0;) {
      if (strcmp(entries.data[i].path, key) != 0) continue;
      *row = entries.data[i].row;
      *col = entries.data[i].col;
      found = true;
      break;
    }
    positions_free(&entries);
  }
  free(key);
  free(path);
  return found;
}

void positions_set(const char *file, int row, int col) {
  char *path = state_path("positions");
  char *key = path ? position_key(file) : NULL;
  if (key) {
    PositionList entries = {0};
    positions_read(path, &entries);
    Str contents = {0};
    size_t kept = 0;
    for (size_t i = 0; i < entries.len; i++) {
      if (strcmp(entries.data[i].path, key) != 0) kept++;
    }
    // With the new entry, at most POSITIONS_LIMIT.
    size_t skip = kept + 1 > POSITIONS_LIMIT ? kept + 1 - POSITIONS_LIMIT : 0;
    for (size_t i = 0; i < entries.len; i++) {
      const Position *p = &entries.data[i];
      if (strcmp(p->path, key) == 0) continue;
      if (skip > 0) {
        skip--;
        continue;
      }
      str_addf(&contents, "%d\t%d\t%s\n", p->row, p->col, p->path);
    }
    str_addf(&contents, "%d\t%d\t%s\n", row, col, key);
    replace_file(path, &contents);
    str_free(&contents);
    positions_free(&entries);
  }
  free(key);
  free(path);
}

char *register_file_read(size_t *len) {
  char *path = state_path("register");
  if (!path) return NULL;
  char *contents = read_file(path, len);
  free(path);
  if (contents && !utf8_valid((const uint8_t *)contents, *len)) {
    free(contents);
    return NULL;
  }
  return contents;
}

bool register_file_write(const char *contents, size_t len) {
  char *path = state_path("register");
  if (!path) return false;
  bool ok = false;
  char *tmp = xasprintf("%s.%ld.tmp", path, (long)getpid());
  if (make_parent_dirs(path)) {
    int fd;
    do {
      fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    } while (fd < 0 && errno == EINTR);
    if (fd >= 0) {
      // Also if the file was left there with another mode.
      fchmod(fd, 0600);
      ok = true;
      size_t done = 0;
      while (done < len) {
        ssize_t n = write(fd, contents + done, len - done);
        if (n < 0) {
          if (errno == EINTR) continue;
          ok = false;
          break;
        }
        done += (size_t)n;
      }
      if (close(fd) != 0) ok = false;
      if (ok && rename(tmp, path) != 0) ok = false;
      if (!ok) unlink(tmp);
    }
  }
  free(tmp);
  free(path);
  return ok;
}
