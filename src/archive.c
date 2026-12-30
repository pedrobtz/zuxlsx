/* See archive.h. */
#include "archive.h"

#include <string.h>

/* No limit of zuxlsx's own (#26, #41): zuarchive's ranges' upper ends, so
 * only the formats' own rules refuse a workbook, as when miniz read them. */
static void no_limits(zuar_archive_limits *lim) {
  lim->struct_size = (uint32_t) sizeof *lim;
  lim->max_entries = 2147483647.0;
  lim->max_member = 9007199254740992.0;
  lim->max_total = 9007199254740992.0;
  lim->max_ratio = 2147483647.0;
  lim->max_name = 2147483647.0;
}

zuar_status zuxlsx_archive_open(zuar_archive **out, const char *path,
                                const void *data, size_t len,
                                zuar_format format) {
  zuar_archive_limits lim;
  no_limits(&lim);
  if (data != NULL) {
    return zuar_archive_open_mem(out, (const unsigned char *) data, len,
                                 format, &lim);
  }
  return zuar_archive_open_path(out, path, format, &lim);
}

static unsigned char fold(unsigned char c) {
  if (c == '\\') return '/';
  if (c >= 'A' && c <= 'Z') return (unsigned char) (c - 'A' + 'a');
  return c;
}

int zuxlsx_archive_locate(const zuar_archive *a, const char *part,
                          size_t *index) {
  size_t n = 0, i, len;

  if (a == NULL || part == NULL || zuar_archive_count(a, &n) != ZUAR_OK) {
    return 0;
  }
  len = strlen(part);
  for (i = 0; i < n; i++) {
    zuar_archive_entry e;
    size_t j;
    e.struct_size = (uint32_t) sizeof e;
    if (zuar_archive_entry_at(a, i, &e) != ZUAR_OK || e.name_len != len) {
      continue;
    }
    for (j = 0; j < len; j++) {
      if (fold((unsigned char) e.name[j]) != fold((unsigned char) part[j])) {
        break;
      }
    }
    if (j == len) {
      *index = i;
      return 1;
    }
  }
  return 0;
}

/* ---- Compound Files ---------------------------------------------------- */

static const unsigned char CFB_MAGIC[8] = {
  0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1
};

cfb_status cfb_open(cfb *c, const uint8_t *buf, size_t len) {
  zuar_status st;

  c->a = NULL;
  /* Shorter than the 512-byte header ([MS-CFB] 2.2) is not a container,
     whatever its first bytes say, as cfb.c had it. */
  if (buf == NULL || len < 512 ||
      memcmp(buf, CFB_MAGIC, sizeof CFB_MAGIC) != 0) {
    return CFB_NOT_CFB;
  }
  st = zuxlsx_archive_open(&c->a, NULL, buf, len, ZUAR_FORMAT_CFB);
  if (st == ZUAR_OK) return CFB_OK;
  return st == ZUAR_E_NOMEM ? CFB_MEMORY : CFB_MALFORMED;
}

void cfb_close(cfb *c) {
  zuar_archive_close(&c->a);
}

static unsigned char upper(unsigned char c) {
  return c >= 'a' && c <= 'z' ? (unsigned char) (c - 'a' + 'A') : c;
}

/* The one stream directly under the root whose name is name, ASCII case
 * folded ([MS-CFB] 2.6.4): its path's offset below the root in *below. */
static cfb_status find_at_root(const cfb *c, const char *name,
                               zuar_archive_entry *found, size_t *below) {
  size_t n = 0, i, want = strlen(name), hits = 0;

  if (c->a == NULL || zuar_archive_count(c->a, &n) != ZUAR_OK) {
    return CFB_MALFORMED;
  }
  for (i = 0; i < n; i++) {
    zuar_archive_entry e;
    const char *slash;
    size_t root, j;
    e.struct_size = (uint32_t) sizeof e;
    if (zuar_archive_entry_at(c->a, i, &e) != ZUAR_OK) return CFB_MALFORMED;
    /* "Root Entry/name": one slash, so directly under the root. */
    slash = memchr(e.name, '/', e.name_len);
    if (slash == NULL) return CFB_MALFORMED;
    root = (size_t) (slash - e.name) + 1;
    if (e.type != ZUAR_TYPE_FILE || e.name_len - root != want ||
        memchr(e.name + root, '/', e.name_len - root) != NULL) {
      continue;
    }
    for (j = 0; j < want; j++) {
      if (upper((unsigned char) e.name[root + j]) !=
          upper((unsigned char) name[j])) {
        break;
      }
    }
    if (j == want) {
      if (hits++ > 0) return CFB_MALFORMED;
      *found = e;
      *below = root;
    }
  }
  return hits == 1 ? CFB_OK : CFB_NOT_FOUND;
}

cfb_status cfb_has_stream(const cfb *c, const char *name) {
  zuar_archive_entry e;
  size_t below;
  return find_at_root(c, name, &e, &below);
}

cfb_status cfb_stream(const cfb *c, const char *name,
                      uint8_t **out, size_t *out_len) {
  zuar_archive_entry e;
  size_t below = 0;
  cfb_status st;
  zuar_status zs;
  unsigned char *bytes = NULL;
  size_t len = 0;

  *out = NULL;
  *out_len = 0;
  st = find_at_root(c, name, &e, &below);
  if (st != CFB_OK) return st;
  /* The stored name, now that it is known, byte for byte. */
  zs = zuar_archive_cfb_stream(c->a, e.name + below, e.name_len - below,
                               &bytes, &len);
  if (zs != ZUAR_OK) {
    return zs == ZUAR_E_NOMEM ? CFB_MEMORY : CFB_MALFORMED;
  }
  *out = bytes;
  *out_len = len;
  return CFB_OK;
}

void cfb_free(void *p) {
  zuar_archive_free_bytes(p);
}
