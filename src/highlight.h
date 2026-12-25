// Syntax highlighting with tree-sitter.
#ifndef UIM_HIGHLIGHT_H
#define UIM_HIGHLIGHT_H

#include <stdint.h>

#include "colors.h"
#include "tree_sitter/api.h"

/// A language uim can highlight. The lists end with NULL.
typedef struct {
  const TSLanguage *(*load)(void);
  /// The highlight query (src/queries.g.c).
  const char *highlights;
  const char *const *extensions;
  const char *const *file_names;
  /// File names that start with one of these, such as `.env.` for
  /// `.env.local`.
  const char *const *file_name_prefixes;
  /// Absolute paths that end with one of these, such as `/.ssh/config`.
  const char *const *path_suffixes;
} Language;

/// The language of the file at `path`, or NULL if there is none for it.
const Language *language_for_path(const char *path);

typedef struct Highlighter Highlighter;

/// A highlighter for the language of `path` (which may be NULL), or NULL if
/// there is none for it.
Highlighter *highlighter_for_path(const char *path, const Colors *colors);
void highlighter_free(Highlighter *h);

/// Parses the text (the lines as UTF-8, each ended by a line feed), reusing
/// the previous tree for the part that did not change. The text is then
/// owned by the highlighter.
void highlighter_update(Highlighter *h, char *text, size_t len);

/// Sets the SGR style of every code point of the rows `first` to `last`
/// (exclusive), or NULL for none. `lines[i]` and `lens[i]` are the code
/// points of row `first + i`, which must be what was last passed to
/// highlighter_update; `styles[i]` has room for `lens[i]` styles.
void highlighter_styles(Highlighter *h, const uint32_t *const *lines,
                        const int *lens, int first, int last,
                        const char ***styles);

#endif
