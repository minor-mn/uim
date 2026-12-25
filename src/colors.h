// SGR parameters for capture names: the defaults in config/color.json5,
// overridden key by key by ~/.config/uim/color.json5.
#ifndef UIM_COLORS_H
#define UIM_COLORS_H

#include <stdbool.h>
#include <stddef.h>

typedef struct Colors Colors;

Colors *colors_load(void);
void colors_free(Colors *colors);

/// Why the user's file was not used, if it was not; else NULL.
const char *colors_error(const Colors *colors);

/// Style of a capture, or NULL if it should not affect highlighting.
///
/// A name without a style (missing or null) uses the style of the name
/// without its last `.part`; a name not found at all gets "", the default
/// color. Names starting with `_` only exist for predicates to refer to.
const char *colors_style_for(const Colors *colors, const char *name);

/// SGR parameters for text matching the search: the current match (the one
/// the cursor is on) or another one. "" for none.
const char *colors_search_style(const Colors *colors, bool current);

/// SGR parameters for the character under the cursor. "" for none.
const char *colors_cursor_style(const Colors *colors);

/// One entry of a parsed file: a string, or NULL for null.
typedef struct {
  char *key;
  char *value;
} Json5Entry;

/// Parses an object of strings and nulls in the JSON5 of color.json5:
/// `//` and `/* */` comments, keys and strings in double or single quotes
/// (or keys that are identifiers), and a comma after the last entry.
/// Returns the entries (to be freed with json5_free), or NULL with a message
/// in `*error` (to be freed).
Json5Entry *json5_parse(const char *text, size_t len, size_t *count,
                        char **error);
void json5_free(Json5Entry *entries, size_t count);

#endif
