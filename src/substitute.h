// A parsed `:s/pattern/replacement/flags` command, like vim's but with
// JavaScript regular expressions and `$1` in the replacement.
#ifndef UIM_SUBSTITUTE_H
#define UIM_SUBSTITUTE_H

#include "regex.h"
#include "util.h"

typedef struct {
  /// No range: the cursor line. `whole`: every line (`%`). Otherwise the
  /// first and optional last address (a line number, `.` or `$`).
  bool has_range;
  bool whole;
  char *first;
  char *last;  // NULL if there is none

  /// Empty to use the last search pattern, as in vim.
  uint32_t *pattern;
  size_t pattern_len;

  /// UTF-16, as JavaScript sees it.
  uint16_t *replacement;
  int replacement_len;

  /// `g`: replaces every match without asking. Without it, each match is
  /// asked about (`y` / Enter / `n`); this differs from vim, where that is
  /// the `c` flag and no `g` means only the first match of each line.
  bool global;

  /// `i`: ignore case.
  bool ignore_case;
} Substitute;

/// Parses a command (UTF-16). Returns 1 and sets `*out`, 0 if it is not a
/// substitute command, or -1 with a message in `*error` (to be freed) for
/// unknown flags.
int substitute_parse(const uint16_t *cmd, int len, Substitute **out,
                     char **error);
void substitute_free(Substitute *sub);

/// Adds the replacement for the match `caps` of `re` in `text`, expanding
/// `$1`-`$99`, `$&`, `$<name>` and `$$` as JavaScript does. Anything else is
/// kept as it is.
void substitute_expand(const Substitute *sub, const Regex *re,
                       const uint16_t *text, const int *caps, U16 *out);

#endif
