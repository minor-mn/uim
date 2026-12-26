// Splits raw terminal input into keys.
#ifndef UIM_KEYS_H
#define UIM_KEYS_H

#include "util.h"

typedef enum {
  KEY_CHAR,  // a printable character or a tab, in `cp`
  KEY_ESC,
  KEY_CR,
  KEY_BS,
  KEY_CTRL_R,
  KEY_UP,
  KEY_DOWN,
  KEY_RIGHT,
  KEY_LEFT,
  KEY_PAGE_UP,
  KEY_PAGE_DOWN,
  /// A reply from the shared register (OSC 7520, kept by fm-ee2e). `text` is
  /// `line;Base64`, `char;Base64` or `empty`.
  KEY_REGISTER,
  /// Bracketed-paste text, in `text`.
  KEY_PASTE,
} KeyType;

typedef struct {
  KeyType type;
  uint32_t cp;
  uint32_t *text;  // owned
  size_t text_len;
} Key;

typedef struct {
  Key *data;
  size_t len, cap;
} Keys;

void keys_free(Keys *keys);

/// An OSC, CSI or paste cut off at the end of the input is kept until the
/// next input completes it, and so are the bytes of a cut off character.
typedef struct {
  Str bytes;
  U32 pending;
} KeyParser;

/// Adds the keys in `data` (bytes read from the terminal) to `keys`. Returns
/// false if `data` was only a part of a character, which is nothing to show
/// yet.
bool key_parser_feed(KeyParser *parser, const char *data, size_t len,
                     Keys *keys);

/// Whether `parser` holds an unfinished Esc sequence that should become
/// KEY_ESC if nothing completes it before the Esc timeout.
bool key_parser_pending_esc(const KeyParser *parser);

/// Treats the unfinished Esc at the start of `parser` as KEY_ESC and parses
/// anything buffered after it.
void key_parser_flush_esc(KeyParser *parser, Keys *keys);

#endif
