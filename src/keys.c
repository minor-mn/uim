#include "keys.h"

#include <stdlib.h>
#include <string.h>

static void push(Keys *keys, KeyType type, uint32_t cp, const uint32_t *text,
                 size_t len) {
  if (keys->len == keys->cap) {
    keys->cap = keys->cap ? keys->cap * 2 : 16;
    keys->data = xrealloc(keys->data, keys->cap * sizeof *keys->data);
  }
  Key *key = &keys->data[keys->len++];
  key->type = type;
  key->cp = cp;
  key->text = NULL;
  key->text_len = len;
  if (text) {
    key->text = xmalloc((len ? len : 1) * sizeof *text);
    memcpy(key->text, text, len * sizeof *text);
  }
}

void keys_free(Keys *keys) {
  for (size_t i = 0; i < keys->len; i++) free(keys->data[i].text);
  free(keys->data);
  keys->data = NULL;
  keys->len = keys->cap = 0;
}

static const uint32_t paste_end[] = {0x1b, 0x5b, 0x32, 0x30, 0x31, 0x7e};  // ESC [201~
#define PASTE_END_LEN (sizeof paste_end / sizeof paste_end[0])

static long index_of_paste_end(const uint32_t *r, size_t len, size_t from) {
  for (size_t i = from; i + PASTE_END_LEN <= len; i++) {
    if (memcmp(r + i, paste_end, sizeof paste_end) == 0) return (long)i;
  }
  return -1;
}

static bool params_are(const uint32_t *r, size_t start, size_t end, char c) {
  return end == start + 1 && r[start] == (uint32_t)c;
}

static void parse_pending(KeyParser *parser, Keys *keys, bool flush_first_esc) {
  U32 *input = &parser->pending;
  const uint32_t *r = input->data;
  size_t len = input->len;
  size_t i = 0;
  if (flush_first_esc && len > 0 && r[0] == 0x1b) {
    push(keys, KEY_ESC, 0, NULL, 0);
    i = 1;
  }
  while (i < len) {
    uint32_t c = r[i];
    if (c == 0x1b && i + 1 == len && parser->bytes.len == 0) {
      // Wait briefly in case the rest of an escape sequence arrives next.
      break;
    }
    if (c == 0x1b && i + 1 < len && r[i + 1] == 0x5d) {
      // OSC (ESC ]), ended by BEL or ST (ESC \).
      long end = -1;
      size_t next = 0;
      for (size_t j = i + 2; j < len; j++) {
        if (r[j] == 0x07) {
          end = (long)j;
          next = j + 1;
        } else if (r[j] == 0x1b && j + 1 < len) {
          // ST, or another sequence cutting the OSC short.
          end = (long)j;
          next = r[j + 1] == 0x5c ? j + 2 : j;
        } else {
          continue;
        }
        break;
      }
      if (end < 0) break;
      size_t body = i + 2;
      size_t body_len = (size_t)end - body;
      static const uint32_t prefix[] = {'7', '5', '2', '0', ';'};
      if (body_len >= 5 && memcmp(r + body, prefix, sizeof prefix) == 0) {
        push(keys, KEY_REGISTER, 0, r + body + 5, body_len - 5);
      }
      i = next;
      continue;
    }
    if (c == 0x1b && i + 1 < len && (r[i + 1] == 0x5b || r[i + 1] == 0x4f)) {
      // CSI (ESC [) or SS3 (ESC O) sequence: skip parameter/intermediate
      // bytes (0x20-0x3f) to its final byte (0x40-0x7e).
      size_t j = i + 2;
      while (j < len && r[j] >= 0x20 && r[j] <= 0x3f) j++;
      if (j < len && r[j] >= 0x40 && r[j] <= 0x7e) {
        if (r[i + 1] == 0x5b && r[j] == 0x7e && j == i + 5 &&
            r[i + 2] == '2' && r[i + 3] == '0' && r[i + 4] == '0') {
          long end = index_of_paste_end(r, len, j + 1);
          if (end < 0) break;
          push(keys, KEY_PASTE, 0, r + j + 1, (size_t)end - (j + 1));
          i = (size_t)end + PASTE_END_LEN;
          continue;
        }
        switch (r[j]) {
          case 0x41: push(keys, KEY_UP, 0, NULL, 0); break;
          case 0x42: push(keys, KEY_DOWN, 0, NULL, 0); break;
          case 0x43: push(keys, KEY_RIGHT, 0, NULL, 0); break;
          case 0x44: push(keys, KEY_LEFT, 0, NULL, 0); break;
          case 0x7e:
            if (r[i + 1] == 0x5b && params_are(r, i + 2, j, '5')) {
              push(keys, KEY_PAGE_UP, 0, NULL, 0);
            } else if (r[i + 1] == 0x5b && params_are(r, i + 2, j, '6')) {
              push(keys, KEY_PAGE_DOWN, 0, NULL, 0);
            }
            break;
        }
        i = j + 1;
        continue;
      }
      if (j == len) break;
    }
    if (c == 0x1b) {
      push(keys, KEY_ESC, 0, NULL, 0);
    } else if (c == 0x0d || c == 0x0a) {
      push(keys, KEY_CR, 0, NULL, 0);
    } else if (c == 0x7f || c == 0x08) {
      push(keys, KEY_BS, 0, NULL, 0);
    } else if (c == 0x12) {
      push(keys, KEY_CTRL_R, 0, NULL, 0);
    } else if (c >= 0x20 || c == 0x09) {
      push(keys, KEY_CHAR, c, NULL, 0);
    }
    i++;
  }
  // Keep what was cut off.
  if (i > 0 && i < len) {
    memmove(input->data, input->data + i, (len - i) * sizeof *input->data);
  }
  input->len = len - i;
}

bool key_parser_feed(KeyParser *parser, const char *data, size_t data_len,
                     Keys *keys) {
  // Decode what is complete, after the bytes kept from the last input.
  str_add(&parser->bytes, data, data_len);
  U32 *input = &parser->pending;
  size_t pending = input->len;
  size_t used = utf8_decode_stream(input, (const uint8_t *)parser->bytes.data,
                                   parser->bytes.len);
  bool decoded = input->len > pending;
  memmove(parser->bytes.data, parser->bytes.data + used,
          parser->bytes.len - used);
  parser->bytes.len -= used;

  parse_pending(parser, keys, false);
  return decoded;
}

bool key_parser_pending_esc(const KeyParser *parser) {
  const U32 *p = &parser->pending;
  if (p->len == 0 || p->data[0] != 0x1b) return false;
  if (p->len == 1) return parser->bytes.len == 0;
  // OSC 7520 replies and bracketed pastes wait for their own terminators.
  if (p->data[1] == 0x5d) return false;
  static const uint32_t paste_start[] = {0x1b, 0x5b, '2', '0', '0', 0x7e};
  if (p->len >= 6 && memcmp(p->data, paste_start, sizeof paste_start) == 0) {
    return false;
  }
  return true;
}

void key_parser_flush_esc(KeyParser *parser, Keys *keys) {
  parse_pending(parser, keys, true);
}
