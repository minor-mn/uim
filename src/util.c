#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __APPLE__
#include <copyfile.h>
#elif defined(__linux__)
#include <sys/xattr.h>
#endif

static void out_of_memory(void) {
  static const char message[] = "\r\nuim: out of memory\r\n";
  ssize_t ignored = write(2, message, sizeof message - 1);
  (void)ignored;
  abort();
}

void *xmalloc(size_t size) {
  void *p = malloc(size ? size : 1);
  if (!p) out_of_memory();
  return p;
}

void *xcalloc(size_t count, size_t size) {
  void *p = calloc(count ? count : 1, size ? size : 1);
  if (!p) out_of_memory();
  return p;
}

void *xrealloc(void *p, size_t size) {
  p = realloc(p, size ? size : 1);
  if (!p) out_of_memory();
  return p;
}

char *xstrndup(const char *s, size_t n) {
  char *p = xmalloc(n + 1);
  memcpy(p, s, n);
  p[n] = 0;
  return p;
}

char *xstrdup(const char *s) { return xstrndup(s, strlen(s)); }

char *xasprintf(const char *format, ...) {
  va_list args;
  va_start(args, format);
  int n = vsnprintf(NULL, 0, format, args);
  va_end(args);
  if (n < 0) n = 0;
  char *p = xmalloc((size_t)n + 1);
  va_start(args, format);
  vsnprintf(p, (size_t)n + 1, format, args);
  va_end(args);
  return p;
}

static void str_reserve(Str *s, size_t extra) {
  size_t need = s->len + extra + 1;
  if (need <= s->cap) return;
  size_t cap = s->cap ? s->cap * 2 : 64;
  while (cap < need) cap *= 2;
  s->data = xrealloc(s->data, cap);
  s->cap = cap;
}

void str_add(Str *s, const void *data, size_t len) {
  str_reserve(s, len);
  if (len) memcpy(s->data + s->len, data, len);
  s->len += len;
  s->data[s->len] = 0;
}

void str_adds(Str *s, const char *text) { str_add(s, text, strlen(text)); }

void str_addc(Str *s, char c) { str_add(s, &c, 1); }

void str_addf(Str *s, const char *format, ...) {
  va_list args;
  va_start(args, format);
  int n = vsnprintf(NULL, 0, format, args);
  va_end(args);
  if (n <= 0) return;
  str_reserve(s, (size_t)n);
  va_start(args, format);
  vsnprintf(s->data + s->len, (size_t)n + 1, format, args);
  va_end(args);
  s->len += (size_t)n;
}

void str_spaces(Str *s, int count) {
  if (count <= 0) return;
  str_reserve(s, (size_t)count);
  memset(s->data + s->len, ' ', (size_t)count);
  s->len += (size_t)count;
  s->data[s->len] = 0;
}

void str_add_cp(Str *s, uint32_t cp) {
  if (cp >= 0xd800 && cp < 0xe000) cp = 0xfffd;
  if (cp > 0x10ffff) cp = 0xfffd;
  char b[4];
  size_t n;
  if (cp < 0x80) {
    b[0] = (char)cp;
    n = 1;
  } else if (cp < 0x800) {
    b[0] = (char)(0xc0 | cp >> 6);
    b[1] = (char)(0x80 | (cp & 0x3f));
    n = 2;
  } else if (cp < 0x10000) {
    b[0] = (char)(0xe0 | cp >> 12);
    b[1] = (char)(0x80 | (cp >> 6 & 0x3f));
    b[2] = (char)(0x80 | (cp & 0x3f));
    n = 3;
  } else {
    b[0] = (char)(0xf0 | cp >> 18);
    b[1] = (char)(0x80 | (cp >> 12 & 0x3f));
    b[2] = (char)(0x80 | (cp >> 6 & 0x3f));
    b[3] = (char)(0x80 | (cp & 0x3f));
    n = 4;
  }
  str_add(s, b, n);
}

void str_clear(Str *s) {
  s->len = 0;
  if (s->data) s->data[0] = 0;
}

void str_free(Str *s) {
  free(s->data);
  s->data = NULL;
  s->len = s->cap = 0;
}

const char *str_cstr(Str *s) { return s->data ? s->data : ""; }

static void u32_reserve(U32 *v, size_t extra) {
  size_t need = v->len + extra;
  if (need <= v->cap) return;
  size_t cap = v->cap ? v->cap * 2 : 16;
  while (cap < need) cap *= 2;
  v->data = xrealloc(v->data, cap * sizeof *v->data);
  v->cap = cap;
}

void u32_push(U32 *v, uint32_t cp) {
  u32_reserve(v, 1);
  v->data[v->len++] = cp;
}

void u32_add(U32 *v, const uint32_t *data, size_t len) {
  if (!len) return;
  u32_reserve(v, len);
  memcpy(v->data + v->len, data, len * sizeof *data);
  v->len += len;
}

void u32_free(U32 *v) {
  free(v->data);
  v->data = NULL;
  v->len = v->cap = 0;
}

static void u16_reserve(U16 *v, size_t extra) {
  size_t need = v->len + extra;
  if (need <= v->cap) return;
  size_t cap = v->cap ? v->cap * 2 : 16;
  while (cap < need) cap *= 2;
  v->data = xrealloc(v->data, cap * sizeof *v->data);
  v->cap = cap;
}

void u16_push(U16 *v, uint16_t unit) {
  u16_reserve(v, 1);
  v->data[v->len++] = unit;
}

void u16_add(U16 *v, const uint16_t *data, size_t len) {
  if (!len) return;
  u16_reserve(v, len);
  memcpy(v->data + v->len, data, len * sizeof *data);
  v->len += len;
}

void u16_free(U16 *v) {
  free(v->data);
  v->data = NULL;
  v->len = v->cap = 0;
}

/// Decodes the character at the start of `p`. Returns its length, 0 if it is
/// cut off by the end of the data (what is there is a valid start), or the
/// negated length of the ill-formed part to replace by one U+FFFD.
static int utf8_next(const uint8_t *p, size_t len, uint32_t *cp) {
  uint8_t b = p[0];
  if (b < 0x80) {
    *cp = b;
    return 1;
  }
  int need;
  uint8_t lo = 0x80, hi = 0xbf;
  uint32_t c;
  if (b >= 0xc2 && b <= 0xdf) {
    need = 1;
    c = b & 0x1f;
  } else if (b >= 0xe0 && b <= 0xef) {
    need = 2;
    c = b & 0x0f;
    if (b == 0xe0) lo = 0xa0;
    if (b == 0xed) hi = 0x9f;
  } else if (b >= 0xf0 && b <= 0xf4) {
    need = 3;
    c = b & 0x07;
    if (b == 0xf0) lo = 0x90;
    if (b == 0xf4) hi = 0x8f;
  } else {
    return -1;
  }
  for (int i = 1; i <= need; i++) {
    if ((size_t)i >= len) return 0;
    uint8_t t = p[i];
    if (t < lo || t > hi) return -i;
    c = c << 6 | (t & 0x3f);
    lo = 0x80;
    hi = 0xbf;
  }
  *cp = c;
  return need + 1;
}

bool utf8_valid(const uint8_t *data, size_t len) {
  size_t i = 0;
  while (i < len) {
    uint32_t cp;
    int n = utf8_next(data + i, len - i, &cp);
    if (n <= 0) return false;
    i += (size_t)n;
  }
  return true;
}

size_t utf8_decode_stream(U32 *out, const uint8_t *data, size_t len) {
  size_t i = 0;
  while (i < len) {
    uint32_t cp;
    int n = utf8_next(data + i, len - i, &cp);
    if (n == 0) break;
    if (n < 0) {
      u32_push(out, 0xfffd);
      i += (size_t)-n;
    } else {
      u32_push(out, cp);
      i += (size_t)n;
    }
  }
  return i;
}

void utf8_decode(U32 *out, const uint8_t *data, size_t len) {
  size_t used = utf8_decode_stream(out, data, len);
  // A character cut off by the end of the data.
  if (used < len) u32_push(out, 0xfffd);
}

void utf8_encode(Str *out, const uint32_t *cps, size_t len) {
  for (size_t i = 0; i < len; i++) {
    uint32_t c = cps[i];
    if (is_hi_surrogate(c) && i + 1 < len && is_lo_surrogate(cps[i + 1])) {
      c = 0x10000 + ((c - 0xd800) << 10) + (cps[++i] - 0xdc00);
    }
    str_add_cp(out, c);
  }
}

size_t utf8_encoded_len(const uint32_t *cps, size_t len) {
  size_t n = 0;
  for (size_t i = 0; i < len; i++) {
    uint32_t c = cps[i];
    if (is_hi_surrogate(c) && i + 1 < len && is_lo_surrogate(cps[i + 1])) {
      i++;
      n += 4;
    } else if (c < 0x80) {
      n += 1;
    } else if (c < 0x800) {
      n += 2;
    } else if (c < 0x10000 || c > 0x10ffff) {
      n += 3;
    } else {
      n += 4;
    }
  }
  return n;
}

static void add_three_bytes(Str *out, uint32_t c) {
  char b[3] = {
      (char)(0xe0 | c >> 12),
      (char)(0x80 | (c >> 6 & 0x3f)),
      (char)(0x80 | (c & 0x3f)),
  };
  str_add(out, b, 3);
}

void cesu8_encode(Str *out, const uint32_t *cps, size_t len) {
  for (size_t i = 0; i < len; i++) {
    uint32_t c = cps[i];
    if (c > 0xffff && c <= 0x10ffff) {
      c -= 0x10000;
      add_three_bytes(out, 0xd800 + (c >> 10));
      add_three_bytes(out, 0xdc00 + (c & 0x3ff));
    } else if (c >= 0xd800 && c < 0xe000) {
      add_three_bytes(out, c);
    } else {
      str_add_cp(out, c);
    }
  }
}

void utf16_encode(U16 *out, const uint32_t *cps, size_t len) {
  for (size_t i = 0; i < len; i++) {
    uint32_t c = cps[i];
    if (c > 0x10ffff) c = 0xfffd;
    if (c > 0xffff) {
      c -= 0x10000;
      u16_push(out, (uint16_t)(0xd800 + (c >> 10)));
      u16_push(out, (uint16_t)(0xdc00 + (c & 0x3ff)));
    } else {
      u16_push(out, (uint16_t)c);
    }
  }
}

void utf16_decode(U32 *out, const uint16_t *units, size_t len) {
  for (size_t i = 0; i < len; i++) {
    uint32_t c = units[i];
    if (is_hi_surrogate(c) && i + 1 < len && is_lo_surrogate(units[i + 1])) {
      c = 0x10000 + ((c - 0xd800) << 10) + (units[++i] - 0xdc00u);
    }
    u32_push(out, c);
  }
}

bool is_space_cp(uint32_t c) {
  return (c >= 0x09 && c <= 0x0d) || c == 0x20 || c == 0x85 || c == 0xa0 ||
         c == 0x1680 || (c >= 0x2000 && c <= 0x200a) || c == 0x2028 ||
         c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000 ||
         c == 0xfeff;
}

char *read_file(const char *path, size_t *len) {
  int fd;
  do {
    fd = open(path, O_RDONLY);
  } while (fd < 0 && errno == EINTR);
  if (fd < 0) return NULL;
  Str s = {0};
  char chunk[65536];
  for (;;) {
    ssize_t n = read(fd, chunk, sizeof chunk);
    if (n < 0) {
      if (errno == EINTR) continue;
      int saved = errno;
      close(fd);
      str_free(&s);
      errno = saved;
      return NULL;
    }
    if (n == 0) break;
    str_add(&s, chunk, (size_t)n);
  }
  close(fd);
  if (!s.data) str_add(&s, "", 0);
  *len = s.len;
  return s.data;
}

/// Follows symlinks on the final path component so replacing or creating the
/// file updates the link's target instead of overwriting the symlink itself.
static char *resolve_symlink_target(const char *path) {
  char *cur = xstrdup(path);
  for (int depth = 0; depth < 40; depth++) {
    struct stat lst;
    if (lstat(cur, &lst) != 0) {
      if (errno == ENOENT) return cur;
      int saved = errno;
      free(cur);
      errno = saved;
      return NULL;
    }
    if (!S_ISLNK(lst.st_mode)) return cur;

    size_t cap = lst.st_size > 0 ? (size_t)lst.st_size + 1 : 256;
    char *link = NULL;
    for (;;) {
      link = xrealloc(link, cap);
      ssize_t n = readlink(cur, link, cap);
      if (n < 0) {
        int saved = errno;
        free(link);
        free(cur);
        errno = saved;
        return NULL;
      }
      if ((size_t)n < cap) {
        link[n] = 0;
        break;
      }
      cap *= 2;
    }

    if (link[0] == '/') {
      free(cur);
      cur = link;
    } else {
      const char *slash = strrchr(cur, '/');
      char *next;
      if (!slash) {
        next = link;
        link = NULL;
      } else if (slash == cur) {
        next = xasprintf("/%s", link);
      } else {
        next = xasprintf("%.*s/%s", (int)(slash - cur), cur, link);
      }
      free(link);
      free(cur);
      cur = next;
    }
  }
  free(cur);
  errno = ELOOP;
  return NULL;
}

static bool write_all_fd(int fd, const char *p, size_t left) {
  while (left > 0) {
    ssize_t n = write(fd, p, left);
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    p += n;
    left -= (size_t)n;
  }
  return true;
}

static bool pwrite_all_fd(int fd, const char *p, size_t left, off_t off) {
  while (left > 0) {
    ssize_t n = pwrite(fd, p, left, off);
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    p += n;
    off += n;
    left -= (size_t)n;
  }
  return true;
}

static bool sync_and_close(int fd, bool sync) {
  if (sync && fsync(fd) != 0) {
    int saved = errno;
    close(fd);
    errno = saved;
    return false;
  }
  return close(fd) == 0;
}

/// Copies ACLs and extended attributes from `src_path` onto `dst_path` /
/// `dst_fd`. False when metadata present on `src_path` could not be applied.
static bool copy_metadata_os(const char *src_path, const char *dst_path,
                             int dst_fd) {
#ifdef __APPLE__
  int src_fd;
  do {
    src_fd = open(src_path, O_RDONLY | O_SYMLINK);
  } while (src_fd < 0 && errno == EINTR);
  if (src_fd >= 0) {
    int r = fcopyfile(src_fd, dst_fd, NULL, COPYFILE_ACL | COPYFILE_XATTR);
    int saved = errno;
    close(src_fd);
    errno = saved;
    return r == 0;
  }
  return copyfile(src_path, dst_path, NULL,
                  COPYFILE_ACL | COPYFILE_XATTR | COPYFILE_NOFOLLOW) == 0;
#elif defined(__linux__)
  (void)dst_path;
  ssize_t list_len = listxattr(src_path, NULL, 0);
  if (list_len < 0) {
    return errno == ENOTSUP || errno == ENOSYS || errno == EOPNOTSUPP;
  }
  if (list_len == 0) return true;
  char *names = xmalloc((size_t)list_len);
  list_len = listxattr(src_path, names, (size_t)list_len);
  if (list_len < 0) {
    bool unsup = errno == ENOTSUP || errno == ENOSYS || errno == EOPNOTSUPP;
    free(names);
    return unsup;
  }
  bool ok = true;
  for (ssize_t off = 0; off < list_len;) {
    const char *name = names + off;
    off += (ssize_t)strlen(name) + 1;
    ssize_t val_len = getxattr(src_path, name, NULL, 0);
    if (val_len < 0) {
      if (errno == ENODATA) continue;
      ok = false;
      break;
    }
    void *val = xmalloc(val_len ? (size_t)val_len : 1);
    val_len = getxattr(src_path, name, val, (size_t)val_len);
    if (val_len < 0) {
      free(val);
      if (errno == ENODATA) continue;
      ok = false;
      break;
    }
    if (fsetxattr(dst_fd, name, val, (size_t)val_len, 0) != 0 &&
        strcmp(name, "security.selinux") != 0) {
      free(val);
      ok = false;
      break;
    }
    free(val);
  }
  free(names);
  return ok;
#else
  (void)src_path;
  (void)dst_path;
  (void)dst_fd;
  return true;
#endif
}

typedef enum { TEMP_OK, TEMP_FALLBACK, TEMP_ERROR } TempResult;

/// Writes to a sibling temporary file, preserves metadata of `st` (when
/// replacing an existing file), syncs, and renames over `target`. Returns
/// TEMP_FALLBACK when the directory or file metadata prevents a clean rename
/// replacement without losing ownership, permissions, ACLs or xattrs.
static TempResult write_via_temp(const char *target, const struct stat *st,
                                 const void *data, size_t len, bool sync,
                                 bool allow_meta_loss) {
  const char *slash = strrchr(target, '/');
  const char *base = slash ? slash + 1 : target;
  int dir_len = slash ? (int)(slash == target ? 1 : slash - target) : 0;
  mode_t create_mode = st ? 0600 : 0666;
  static unsigned counter;

  char *tmp = NULL;
  int fd = -1;
  for (unsigned attempt = 0; attempt < 128; attempt++) {
    unsigned seq = ++counter;
    free(tmp);
    if (slash) {
      tmp = xasprintf("%.*s%s.%s.%ld.%u.uim-tmp", dir_len, target,
                      slash == target ? "" : "/", base, (long)getpid(), seq);
    } else {
      tmp = xasprintf(".%s.%ld.%u.uim-tmp", base, (long)getpid(), seq);
    }
    do {
      fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, create_mode);
    } while (fd < 0 && errno == EINTR);
    if (fd >= 0) break;
    if (errno != EEXIST) break;
  }
  if (fd < 0) {
    int saved = errno;
    free(tmp);
    errno = saved;
    if (st && !allow_meta_loss && (saved == EACCES || saved == EPERM)) {
      return TEMP_FALLBACK;
    }
    return TEMP_ERROR;
  }

  if (!write_all_fd(fd, (const char *)data, len)) {
    int saved = errno;
    close(fd);
    unlink(tmp);
    free(tmp);
    errno = saved;
    return TEMP_ERROR;
  }

  if (st) {
    struct stat tmp_st;
    if (fstat(fd, &tmp_st) == 0 &&
        (tmp_st.st_uid != st->st_uid || tmp_st.st_gid != st->st_gid)) {
      if (fchown(fd, st->st_uid, st->st_gid) != 0 && !allow_meta_loss) {
        int saved = errno;
        close(fd);
        unlink(tmp);
        free(tmp);
        errno = saved;
        return TEMP_FALLBACK;
      }
    }
    if (fchmod(fd, st->st_mode & 07777) != 0 && !allow_meta_loss) {
      int saved = errno;
      close(fd);
      unlink(tmp);
      free(tmp);
      errno = saved;
      return TEMP_FALLBACK;
    }
    if (!copy_metadata_os(target, tmp, fd) && !allow_meta_loss) {
      int saved = errno;
      close(fd);
      unlink(tmp);
      free(tmp);
      errno = saved;
      return TEMP_FALLBACK;
    }
#ifdef __APPLE__
    if ((st->st_flags & UF_SETTABLE) != 0) {
      fchflags(fd, st->st_flags & UF_SETTABLE);
    }
#endif
  }

  if (!sync_and_close(fd, sync)) {
    int saved = errno;
    unlink(tmp);
    free(tmp);
    errno = saved;
    return TEMP_ERROR;
  }

  if (rename(tmp, target) != 0) {
    int saved = errno;
    unlink(tmp);
    free(tmp);
    errno = saved;
    if (st && !allow_meta_loss && (saved == EACCES || saved == EPERM)) {
      return TEMP_FALLBACK;
    }
    return TEMP_ERROR;
  }

  free(tmp);
  return TEMP_OK;
}

/// Overwrites an existing file in place without O_TRUNC, keeping its inode,
/// hard links, owner and attributes. Any growth beyond the old size is
/// written first so ENOSPC fails before touching existing bytes, and the
/// previous contents are restored on mid-write or fsync failure.
static bool write_inplace_safe(const char *target, const struct stat *st,
                               const void *data, size_t len, bool sync) {
  size_t orig_len = 0;
  char *orig = read_file(target, &orig_len);
  int fd;
  do {
    fd = open(target, O_WRONLY);
  } while (fd < 0 && errno == EINTR);
  if (fd < 0) {
    int saved = errno;
    free(orig);
    if (saved == EACCES || saved == EPERM) {
      // Forced write (:w!) on a read-only hard-linked file.
      if (write_via_temp(target, st, data, len, sync, true) == TEMP_OK) {
        return true;
      }
    }
    errno = saved;
    return false;
  }

  size_t old_size = orig ? orig_len : (size_t)st->st_size;
  const char *bytes = data;
  if (len > old_size) {
    if (!pwrite_all_fd(fd, bytes + old_size, len - old_size, (off_t)old_size)) {
      int saved = errno;
      int ignored = ftruncate(fd, (off_t)old_size);
      (void)ignored;
      close(fd);
      free(orig);
      errno = saved;
      return false;
    }
  }

  size_t head = len < old_size ? len : old_size;
  if ((head > 0 && !pwrite_all_fd(fd, bytes, head, 0)) ||
      (len < old_size && ftruncate(fd, (off_t)len) != 0) ||
      (sync && fsync(fd) != 0)) {
    int saved = errno;
    if (orig && pwrite_all_fd(fd, orig, orig_len, 0)) {
      int ignored = ftruncate(fd, (off_t)orig_len);
      (void)ignored;
      if (sync) fsync(fd);
    }
    close(fd);
    free(orig);
    errno = saved;
    return false;
  }

  free(orig);
  return close(fd) == 0;
}

bool write_file(const char *path, const void *data, size_t len, bool sync) {
  char *target = resolve_symlink_target(path);
  if (!target) return false;

  struct stat st;
  bool exists = stat(target, &st) == 0;
  if (!exists && errno != ENOENT) {
    int saved = errno;
    free(target);
    errno = saved;
    return false;
  }

  if (exists && !S_ISREG(st.st_mode)) {
    if (S_ISDIR(st.st_mode)) {
      free(target);
      errno = EISDIR;
      return false;
    }
    int fd;
    do {
      fd = open(target, O_WRONLY);
    } while (fd < 0 && errno == EINTR);
    free(target);
    if (fd < 0) return false;
    if (!write_all_fd(fd, (const char *)data, len)) {
      int saved = errno;
      close(fd);
      errno = saved;
      return false;
    }
    if (sync && fsync(fd) != 0 && errno != EINVAL) {
      int saved = errno;
      close(fd);
      errno = saved;
      return false;
    }
    return close(fd) == 0;
  }

  if (!exists || st.st_nlink == 1) {
    TempResult r =
        write_via_temp(target, exists ? &st : NULL, data, len, sync, false);
    if (r == TEMP_OK) {
      free(target);
      return true;
    }
    if (r == TEMP_ERROR || !exists) {
      int saved = errno;
      free(target);
      errno = saved;
      return false;
    }
  }

  bool ok = write_inplace_safe(target, &st, data, len, sync);
  int saved = errno;
  free(target);
  errno = saved;
  return ok;
}

bool make_parent_dirs(const char *path) {
  char *copy = xstrdup(path);
  char *slash = strrchr(copy, '/');
  if (!slash || slash == copy) {
    free(copy);
    return true;
  }
  *slash = 0;
  for (char *p = copy + 1;; p++) {
    if (*p != '/' && *p != 0) continue;
    char saved = *p;
    *p = 0;
    if (mkdir(copy, 0777) != 0 && errno != EEXIST) {
      free(copy);
      return false;
    }
    if (!saved) break;
    *p = saved;
  }
  free(copy);
  return true;
}
