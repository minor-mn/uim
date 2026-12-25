// Files in ~/.local/state/uim, shared by every uim of this user: the
// command-line history, the cursor positions and the register.
#ifndef UIM_STATE_H
#define UIM_STATE_H

#include "util.h"

/// `~/.local/state/uim/<name>`, to be freed; NULL without `$HOME`.
char *state_path(const char *name);

/// Lines of text (UTF-8).
typedef struct {
  char **data;
  size_t len, cap;
} StrList;

void strlist_free(StrList *list);

/// Command-line history: one entry per line, each starting with its prompt
/// (`/` or `:`), oldest first.
#define HISTORY_LIMIT 100

/// The entries, oldest first; empty if the file cannot be read.
void history_read(StrList *out);

/// Adds `entry` as the newest one, removing an older copy of it and the
/// oldest entries beyond HISTORY_LIMIT. The file is read again first, so
/// entries other uims added meanwhile are kept, and replaced by a rename, so
/// it is never left half written. History is not essential, so failures are
/// ignored.
void history_add(const char *entry);

/// Cursor positions of files when uim last left them: one file per line as
/// `row<TAB>col<TAB>path` (0-based row and column in code points, absolute
/// path), oldest first.
#define POSITIONS_LIMIT 100

/// Where `file` was left; false if it is not known.
bool positions_get(const char *file, int *row, int *col);

/// Records where `file` was left, as the newest entry, removing its older
/// entry and the oldest ones beyond POSITIONS_LIMIT. Failures are ignored.
void positions_set(const char *file, int row, int col);

/// The latest yank of any uim of this user, in ~/.local/state/uim/register,
/// for terminals that keep no shared register (OSC 7520). ciphr-sshc shares
/// the same file with the uims on servers. It holds what OSC 7520 does:
/// `line;Base64` or `char;Base64`.
///
/// The contents (to be freed), or NULL if the file cannot be read.
char *register_file_read(size_t *len);

/// Replaces the contents by a rename, so no other uim reads half of them.
/// Only the user can read the file. Returns whether it worked.
bool register_file_write(const char *contents, size_t len);

#endif
