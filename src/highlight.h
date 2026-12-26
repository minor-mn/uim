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

/// Gives the code points of any row in the buffer (`0 <= row < count`).
typedef struct {
  int count;
  const void *ctx;
  const uint32_t *(*line)(const void *ctx, int row, int *len);
} HighlightBuffer;

/// A highlighter for the language of `path` (which may be NULL), or NULL if
/// there is none for it.
Highlighter *highlighter_for_path(const char *path, const Colors *colors);
void highlighter_free(Highlighter *h);

/// Tells the syntax tree about an edit before the next highlighter_update.
void highlighter_edit(Highlighter *h, const TSInputEdit *edit);

/// Parses the buffer, reusing the previous tree for the parts that did not
/// change.
void highlighter_update(Highlighter *h, HighlightBuffer buf);

/// Sets the SGR style of every code point of the rows `first` to `last`
/// (exclusive), or NULL for none. `buf` must hold what was last passed to
/// highlighter_update; `styles[i]` has room for the code points of row
/// `first + i`.
void highlighter_styles(Highlighter *h, HighlightBuffer buf, int first,
                        int last, const char ***styles);

#endif
