// Character encodings and line endings uim reads and writes.
#ifndef UIM_ENCODING_H
#define UIM_ENCODING_H

#include "util.h"

typedef enum {
  ENC_UTF8,
  ENC_UTF8_BOM,
  ENC_UTF16LE,
  ENC_UTF16BE,
  ENC_UTF32LE,
  ENC_UTF32BE,
  ENC_CP932,
} TextEncoding;

typedef enum { EOL_LF, EOL_CRLF, EOL_CR } LineEnding;

const char *encoding_label(TextEncoding encoding);
const char *line_ending_label(LineEnding ending);
const char *line_ending_text(LineEnding ending);

/// Decodes a file: UTF-8, UTF-16 or UTF-32 with a BOM, else UTF-8 if valid,
/// else CP932 if valid, else UTF-8 with invalid bytes replaced. UTF-16 and
/// UTF-32 are only recognized by their BOM.
TextEncoding decode_text(U32 *out, const uint8_t *bytes, size_t len);

/// Encodes the text, or returns false if it has a character the encoding
/// cannot represent.
bool encode_text(Str *out, const uint32_t *text, size_t len,
                 TextEncoding encoding);

/// The line ending of the first line break in the text; LF if there is none.
LineEnding detect_line_ending(const uint32_t *text, size_t len);

#endif
