/* ZIP and Compound File access, through zuarchive's C interface
 * (<zuarchive.h>, zukomp's archive layer since zuarchive merged into it,
 * linked from libzukomp.a with no Imports). Design
 * section 5 and 21c.
 *
 * zuarchive reads the containers: the ZIP central directory and members
 * (stored, DEFLATE, pulled a piece at a time, CRC-32 checked), and the
 * Compound File's sectors, chains and directory, every input treated as
 * hostile. What stays here is what is zuxlsx's to decide:
 *
 *   - which limits an archive is opened with (none of zuxlsx's own yet:
 *     #26, #41), and how a path is opened;
 *   - how a part name is matched to a ZIP member: as OOXML consumers
 *     compare part names, backslashes as slashes and ASCII case folded,
 *     the first match in central directory order winning (patch 0005);
 *   - how a Compound File stream is found: directly under the root
 *     storage, its name compared as [MS-CFB] 2.6.4 compares names (ASCII
 *     case folded), two such streams being malformed rather than a guess.
 *     zuarchive's own cfb_stream() matches names byte for byte, so the
 *     stored name is found here first and then read by it.
 *
 * Plain C, no R, so the fuzzers in tools/fuzz can drive it.
 */
#ifndef ZUXLSX_ARCHIVE_H
#define ZUXLSX_ARCHIVE_H

#include <stddef.h>
#include <stdint.h>

#include <zuarchive.h>

/* Opens the archive at path (UTF-8, as R hands it over; zuarchive opens it
 * with fopen(), which on Windows takes UTF-8 from R 4.2) when data is NULL,
 * or in data[0..len) otherwise, as format, with no limits beyond the
 * format's own. The vendored xlsxio calls this too (patch 0011). */
zuar_status zuxlsx_archive_open(zuar_archive **out, const char *path,
                                const void *data, size_t len,
                                zuar_format format);

/* The first ZIP member whose name is part's, compared as OPC part names
 * are: 1 with *index set, or 0. */
int zuxlsx_archive_locate(const zuar_archive *a, const char *part,
                          size_t *index);

/* ---- Compound Files ---------------------------------------------------- */

typedef enum {
  CFB_OK = 0,
  CFB_NOT_CFB,     /* no CFB signature: not a container at all */
  CFB_MALFORMED,   /* a container, but inconsistent where it matters */
  CFB_NOT_FOUND,   /* no stream of that name at the root */
  CFB_MEMORY
} cfb_status;

typedef struct {
  zuar_archive *a;
} cfb;

/* Opens the container in buf[0..len), which must outlive it; zuarchive
 * checks the header, the sector tables and the whole directory here. On any
 * status but CFB_OK there is nothing to close. */
cfb_status cfb_open(cfb *c, const uint8_t *buf, size_t len);

void cfb_close(cfb *c);

/* Whether a stream of that name is directly under the root storage: CFB_OK
 * if so, CFB_NOT_FOUND if not, CFB_MALFORMED if two are. */
cfb_status cfb_has_stream(const cfb *c, const char *name);

/* A stream directly under the root storage, by ASCII name, compared
 * case-insensitively. On CFB_OK, *out is malloc'd -- free it with
 * cfb_free() -- and holds exactly *out_len bytes, the entry's declared
 * size; zuarchive checks the stream's whole chain before a byte is copied.
 * A zero-length stream is CFB_OK with *out_len 0 and a non-NULL *out. */
cfb_status cfb_stream(const cfb *c, const char *name,
                      uint8_t **out, size_t *out_len);

/* Frees what cfb_stream() returned. NULL is a no-op. */
void cfb_free(void *p);

#endif
