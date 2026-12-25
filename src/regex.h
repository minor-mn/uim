// JavaScript regular expressions (QuickJS's libregexp), matching UTF-16
// text as JavaScript does.
#ifndef UIM_REGEX_H
#define UIM_REGEX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct Regex Regex;

/// Compiles `pattern` (code points). With `unicode`, it is a pattern with
/// the `u` flag. NULL if it is invalid, with the reason in `error`.
Regex *regex_new(const uint32_t *pattern, size_t len, bool unicode,
                 bool ignore_case, char *error, size_t error_size);
Regex *regex_new_utf8(const char *pattern, bool unicode, bool ignore_case,
                      char *error, size_t error_size);
void regex_free(Regex *re);

/// The pattern as UTF-8.
const char *regex_pattern(const Regex *re);
const uint32_t *regex_pattern_cps(const Regex *re, size_t *len);
bool regex_ignores_case(const Regex *re);

/// Number of groups, not counting the whole match.
int regex_group_count(const Regex *re);

/// Finds the first match starting at or after `from` in `text`. `caps`
/// gets the start and end of the whole match and of each group
/// (2 * (regex_group_count + 1) offsets in UTF-16 units; -1 for a group
/// that did not take part).
bool regex_search(Regex *re, const uint16_t *text, int len, int from,
                  int *caps);

/// Where to look for the match after one from `start` to `end`: one
/// character further after an empty match, so it is not found again.
int regex_next_from(const Regex *re, const uint16_t *text, int len, int start,
                    int end);

/// The group named `name` (UTF-8) that took part in the match `caps`, else
/// the first one of that name; -1 if there is none.
int regex_named_group(const Regex *re, const char *name, const int *caps);

#endif
