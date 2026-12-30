#include "xlsxio_private.h"
#include "xlsxio_read_sharedstrings.h"
#include "xlsxio_read.h"
#include "xlsxio_version.h"
#include <stdlib.h>
#include <stdio.h>
#include <inttypes.h>
#include <string.h>
#include <expat.h>

//zuxlsx: Expat 2.9.0 added a 64-bit line number, and later releases mark the
//older function deprecated; zuxml may install either side of that
#if XML_MAJOR_VERSION > 2 || (XML_MAJOR_VERSION == 2 && XML_MINOR_VERSION >= 9)
#  define ZU_LINE_NUMBER(parser) XML_GetCurrentLineNumber64(parser)
#else
#  define ZU_LINE_NUMBER(parser) XML_GetCurrentLineNumber(parser)
#endif

#if !defined(XML_UNICODE_WCHAR_T) && !defined(XML_UNICODE)
#  define XML_Char_strtoimax strtoimax
#else
#  define XML_Char_strtoimax wcstoimax
#endif

#if defined(USE_ZUARCHIVE)
#  include <zuarchive.h>
//zuxlsx: the archive is zukomp's archive layer (libzukomp.a), and a member is read
//by pulling pieces from it, so the parser can be suspended between rows as
//with miniz's extraction iterator
typedef struct zu_zip_member {
  zuar_member* member;
  zuar_status status;   //the first failure, or ZUAR_OK
  int ended;            //every byte read and the CRC-32 compared
} zu_zip_member;
#  define ZIPFILETYPE zuar_archive
#  define ZIPFILEENTRYTYPE zu_zip_member
//zuxlsx: how an archive is opened and how a part name finds its member are
//zuxlsx's own (src/archive.c)
zuar_status zuxlsx_archive_open (zuar_archive** out, const char* path, const void* data, size_t len, zuar_format format);
int zuxlsx_archive_locate (const zuar_archive* a, const char* part, size_t* index);
#elif defined(USE_MINIZ)
#  include "miniz.h"
#  define ZIPFILETYPE mz_zip_archive
#  define ZIPFILEENTRYTYPE mz_zip_reader_extract_iter_state
#  ifdef _WIN32
#    define fdopen _fdopen
#  endif
#elif defined(USE_MINIZIP) || defined(USE_MINIZIP_NG)
#  ifdef USE_MINIZIP_NG
#    include <minizip-ng/unzip.h>
#  else
#    include <minizip/unzip.h>
#  endif
#  define ZIPFILETYPE unzFile
#  define ZIPFILEENTRYTYPE unzFile
#  if defined(_MSC_VER)
#    include <io.h>
#    define IOSIZETYPE int
#    define IOFN(fn) _##fn
#  else
#    include <unistd.h>
#    define IOSIZETYPE ssize_t
#    define IOFN(fn) fn
#  endif

#  if defined(MZ_COMPRESS_METHOD_DEFLATE) // support minizip2 which defines MZ_COMPRESS_METHOD_DEFLATE instead of Z_DEFLATED
#    ifndef ZCALLBACK
#      define ZCALLBACK
#    endif
#    define voidpf void*
#    define uLong  unsigned long
#  endif

#else
#  if (defined(STATIC) || defined(BUILD_XLSXIO_STATIC) || defined(BUILD_XLSXIO_STATIC_DLL) || (defined(BUILD_XLSXIO) && !defined(BUILD_XLSXIO_DLL) && !defined(BUILD_XLSXIO_SHARED))) && !defined(ZIP_STATIC)
#    define ZIP_STATIC
#  endif
#  include <zip.h>
#  define ZIPFILETYPE zip_t
#  define ZIPFILEENTRYTYPE zip_file_t
#  ifndef USE_LIBZIP
#    define USE_LIBZIP
#  endif
#endif

#if defined(_MSC_VER)
#  undef DLL_EXPORT_XLSXIO
#  define DLL_EXPORT_XLSXIO
#endif

#define PARSE_BUFFER_SIZE 256
//#define PARSE_BUFFER_SIZE 4

static const XLSXIOCHAR* xlsx_content_type = X("application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml");
static const XLSXIOCHAR* xlsm_content_type = X("application/vnd.ms-excel.sheet.macroEnabled.main+xml");
static const XLSXIOCHAR* xltx_content_type = X("application/vnd.openxmlformats-officedocument.spreadsheetml.template.main+xml");
static const XLSXIOCHAR* xltm_content_type = X("application/vnd.ms-excel.template.macroEnabled.main+xml");

#if !defined(XML_UNICODE_WCHAR_T) && !defined(XML_UNICODE)

#if defined(USE_ZUARCHIVE)
/* zuxlsx: a member by part name, located by zuxlsx_archive_locate() as
   patch 0005 located it (backslashes as slashes, ASCII case folded, the
   first match in the central directory winning), then opened for pulling.
   NULL when there is no such part or zuarchive refuses the member (an
   encrypted or unsupported one, a local header that does not match), which
   the callers read as "not in the archive", as they did miniz's. */
static zu_zip_member* zu_member_open (zuar_archive* archive, const char* filename)
{
  zu_zip_member* result;
  size_t index;
  if (!filename || !zuxlsx_archive_locate(archive, filename, &index))
    return NULL;
  if ((result = (zu_zip_member*)calloc(1, sizeof(zu_zip_member))) == NULL)
    return NULL;
  if (zuar_archive_member_open(archive, index, &result->member) != ZUAR_OK) {
    free(result);
    return NULL;
  }
  return result;
}

/* zuxlsx: as mz_zip_reader_extract_iter_read(): up to n bytes, fewer only at
   the end or on a failure, which zu_member_free() then reports. zuarchive
   compares the CRC-32 on the call that finds no more bytes, so that call is
   made here as soon as a short piece shows the end. */
static size_t zu_member_read (zu_zip_member* z, void* buf, size_t n)
{
  size_t got = 0;
  zuar_status st;
  if (!z || z->ended || z->status != ZUAR_OK || n == 0)
    return 0;
  st = zuar_member_read(z->member, (unsigned char*)buf, n, &got);
  if (st != ZUAR_OK) {
    z->status = st;
    return 0;
  }
  if (got < n) {
    if (got > 0) {
      unsigned char one[1];
      size_t more = 0;
      st = zuar_member_read(z->member, one, 1, &more);
      if (st == ZUAR_OK && more > 0)
        st = ZUAR_E_MALFORMED;
      z->status = st;
    }
    z->ended = 1;
  }
  return got;
}

/* zuxlsx: as mz_zip_reader_extract_iter_free(): frees the member, and says
   whether it was read to its end and passed every check (1), or not (0: read
   only in part, damaged, or its CRC-32 does not match). */
static int zu_member_free (zu_zip_member* z)
{
  int ok;
  if (!z)
    return 0;
  ok = z->ended && z->status == ZUAR_OK;
  zuar_member_close(&z->member);
  free(z);
  return ok;
}

#elif defined(USE_MINIZ)
/* zuxlsx: locate an archive member by part name, tolerating the spellings
   real producers actually use.

   OPC part names are forward-slash separated, and OOXML consumers compare
   them without regard to case. Some writers store neither: POI's regression
   file 49609.xlsx names its members "[content_types].xml", "xl\\styles.xml"
   and "_rels\\.rels", and Excel reads it.

   The central directory is scanned in order and the FIRST match wins. That
   is deliberate and is not merely miniz's behaviour restated: an archive may
   name the same part twice, and which copy a reader picks is a security
   property, since a workbook that presents one part to a validator and
   another to the reader is a known ZIP attack. mz_zip_reader_locate_file_v2
   is not used for this reason -- it resolves duplicates differently
   depending on whether the case-sensitive flag is set, so borrowing it made
   the answer depend on a flag rather than on position.

   Scanning costs a pass over the central directory per lookup, of which a
   read performs fewer than ten. */
static int zu_locate_member (mz_zip_archive* archive, const char* filename, mz_uint32* index)
{
  mz_uint count;
  mz_uint i;
  size_t len;

  if (!filename)
    return 0;
  len = strlen(filename);
  count = mz_zip_reader_get_num_files(archive);
  for (i = 0; i < count; i++) {
    char stored[MZ_ZIP_MAX_ARCHIVE_FILENAME_SIZE];
    size_t j;
    mz_uint got = mz_zip_reader_get_filename(archive, i, stored, sizeof(stored));
    if (got == 0 || got > sizeof(stored))
      continue;
    if (strlen(stored) != len)
      continue;
    for (j = 0; j < len; j++) {
      char a = stored[j];
      char b = filename[j];
      if (a == '\\') a = '/';
      if (b == '\\') b = '/';
      if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
      if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
      if (a != b)
        break;
    }
    if (j == len) {
      *index = i;
      return 1;
    }
  }
  return 0;
}

#endif

//UTF-8 version
#define XML_Char_dupchar strdup

static ZIPFILEENTRYTYPE* XML_Char_openzip (ZIPFILETYPE* archive, const XML_Char* filename, int flags)
{
  if (!filename || !*filename)
    return NULL;
#if defined(USE_ZUARCHIVE)
  (void)flags;
  return zu_member_open(archive, filename);
#elif defined(USE_MINIZ)
  mz_uint32 file_index;
  (void)flags;
  if (!zu_locate_member(archive, filename, &file_index))
    return NULL;
  return mz_zip_reader_extract_iter_new(archive, file_index, 0);
#elif defined(USE_MINIZIP)
  if (unzLocateFile(archive, filename, 0) != UNZ_OK)
    return NULL;
  if (unzOpenCurrentFile(archive) != UNZ_OK)
    return NULL;
  return archive;
#else
  return zip_fopen(archive, filename, flags);
#endif
}

#else

//UTF-16 version
static XML_Char* XML_Char_dupchar(const char* s)
{
  size_t len;
  XML_Char* result;
  if (!s || (len = mbstowcs(NULL, s, 0)) < 0)
    return NULL;
  if ((result = XML_Char_malloc(len + 1)) != NULL) {
    if ((mbstowcs(result, s, len + 1) != len)) {
      free(result);
      return NULL;
    }
  }
  return result;
}

static char* chardupXML_Char(const XML_Char* s)
{
  size_t len;
  char* result;
  if (!s || (len = wcstombs(NULL, s, 0)) == -1)
    return NULL;
  if ((result = (char*)malloc(len + 1)) != NULL) {
    if ((wcstombs(result, s, len + 1) != len)) {
      free(result);
      return NULL;
    }
  }
  return result;
}

static ZIPFILEENTRYTYPE* XML_Char_openzip (ZIPFILETYPE* archive, const XML_Char* filename, int flags)
{
  ZIPFILEENTRYTYPE* result;
  char* s;
  if (!filename || !*filename)
    return NULL;
  if ((s = chardupXML_Char(filename)) == NULL)
    return NULL;
#if defined(USE_ZUARCHIVE)
  (void)flags;
  result = zu_member_open(archive, s);
#elif defined(USE_MINIZ)
  mz_uint32 file_index;
  (void)flags;
  if (!zu_locate_member(archive, s, &file_index))
    result = NULL;
  else
    result = mz_zip_reader_extract_iter_new(archive, file_index, 0);
#elif defined(USE_MINIZIP)
  if (unzLocateFile(archive, s, 0) != UNZ_OK)
    result = NULL;
  else if (unzOpenCurrentFile(archive) != UNZ_OK)
    result = NULL;
  else
    result = archive;
#else
  result = zip_fopen(archive, s, flags);
#endif
  free(s);
  return result;
}

#endif


DLL_EXPORT_XLSXIO void xlsxioread_get_version (int* pmajor, int* pminor, int* pmicro)
{
  if (pmajor)
    *pmajor = XLSXIO_VERSION_MAJOR;
  if (pminor)
    *pminor = XLSXIO_VERSION_MINOR;
  if (pmicro)
    *pmicro = XLSXIO_VERSION_MICRO;
}

DLL_EXPORT_XLSXIO const XLSXIOCHAR* xlsxioread_get_version_string ()
{
  return (const XLSXIOCHAR*)XLSXIO_VERSION_STRING;
}

////////////////////////////////////////////////////////////////////////

//process XML file contents
//zuxlsx: no part of a workbook carries a DOCTYPE, and one is how an
//internal subset declares entities: under zuxml's XML_GE 0 they are not
//expanded, so &e; arrives as literal text in a cell rather than as an
//error. Every parser created here therefore refuses one (#47).
//
//A DOCTYPE handler is handed xlsxio's callback data, not the parser, and
//those structs differ, so the parser that is parsing is kept on a small
//stack, pushed and popped around every parse call. Parses nest -- a part is
//parsed from inside a handler of [Content_Types].xml -- but never deeply,
//and R calls into this from one thread.
#define ZU_PARSE_DEPTH 16
static XML_Parser zu_parse_stack[ZU_PARSE_DEPTH];
static int zu_parse_refused[ZU_PARSE_DEPTH];
static int zu_parse_top = 0;

static void zu_parse_push (XML_Parser parser)
{
  if (zu_parse_top < ZU_PARSE_DEPTH) {
    zu_parse_stack[zu_parse_top] = parser;
    zu_parse_refused[zu_parse_top] = 0;
  }
  zu_parse_top++;
}

//whether the parse being popped refused a DOCTYPE
static int zu_parse_pop (void)
{
  zu_parse_top--;
  return (zu_parse_top >= 0 && zu_parse_top < ZU_PARSE_DEPTH ? zu_parse_refused[zu_parse_top] : 0);
}

static int zu_parse_was_refused (void)
{
  int top = zu_parse_top - 1;
  return (top >= 0 && top < ZU_PARSE_DEPTH ? zu_parse_refused[top] : 0);
}

static void XMLCALL zu_refuse_doctype (void* userdata, const XML_Char* name, const XML_Char* sysid, const XML_Char* pubid, int has_internal_subset)
{
  int top = zu_parse_top - 1;
  (void)userdata; (void)name; (void)sysid; (void)pubid; (void)has_internal_subset;
  if (top >= 0 && top < ZU_PARSE_DEPTH) {
    zu_parse_refused[top] = 1;
    XML_StopParser(zu_parse_stack[top], XML_FALSE);
  }
}

//zuxlsx: as expat_process_zip_file(), but says how the part ended: 0 read
//in full, -1 not in the archive, 1 not well-formed XML (its line in *line),
//2 a ZIP size or CRC-32 mismatch. Upstream's own return of that answer is
//commented out below, and changing it would change every caller.
static int expat_process_zip_file_checked (ZIPFILETYPE* zip, const XML_Char* filename, XML_StartElementHandler start_handler, XML_EndElementHandler end_handler, XML_CharacterDataHandler data_handler, void* callbackdata, XML_Parser* xmlparser, unsigned long* line);

int expat_process_zip_file (ZIPFILETYPE* zip, const XML_Char* filename, XML_StartElementHandler start_handler, XML_EndElementHandler end_handler, XML_CharacterDataHandler data_handler, void* callbackdata, XML_Parser* xmlparser)
{
  return (expat_process_zip_file_checked(zip, filename, start_handler, end_handler, data_handler, callbackdata, xmlparser, NULL) == -1 ? -1 : 0);
}

static int expat_process_zip_file_checked (ZIPFILETYPE* zip, const XML_Char* filename, XML_StartElementHandler start_handler, XML_EndElementHandler end_handler, XML_CharacterDataHandler data_handler, void* callbackdata, XML_Parser* xmlparser, unsigned long* line)
{
  int checked = 0;
  ZIPFILEENTRYTYPE* zipfile;
  XML_Parser parser;
  void* buf;
#if defined(USE_ZUARCHIVE)
  size_t buflen;
#elif defined(USE_MINIZ)
  size_t buflen;
#elif defined(USE_MINIZIP)
  int buflen;
#else
  zip_int64_t buflen;
#endif
  int done;
  enum XML_Status status = XML_STATUS_ERROR;
  if ((zipfile = XML_Char_openzip(zip, filename, 0)) == NULL) {
    return -1;
  }
  parser = XML_ParserCreate(NULL);
  XML_SetUserData(parser, callbackdata);
  XML_SetElementHandler(parser, start_handler, end_handler);
  XML_SetCharacterDataHandler(parser, data_handler);
  XML_SetStartDoctypeDeclHandler(parser, zu_refuse_doctype);
  if (xmlparser)
    *xmlparser = parser;
  zu_parse_push(parser);
  buf = XML_GetBuffer(parser, PARSE_BUFFER_SIZE);
#if defined(USE_ZUARCHIVE)
    while (buf) {
      buflen = zu_member_read(zipfile, buf, PARSE_BUFFER_SIZE);
#elif defined(USE_MINIZ)
    while (buf) {
      buflen = mz_zip_reader_extract_iter_read(zipfile, buf, PARSE_BUFFER_SIZE);
#elif defined(USE_MINIZIP)
    while (buf && (buflen = unzReadCurrentFile(zip, buf, PARSE_BUFFER_SIZE)) >= 0) {
#else
    while (buf && (buflen = zip_fread(zipfile, buf, PARSE_BUFFER_SIZE)) >= 0) {
#endif
      done = buflen < PARSE_BUFFER_SIZE;
      if ((status = XML_ParseBuffer(parser, (int)buflen, (done ? 1 : 0))) == XML_STATUS_ERROR) {
        if (XML_GetErrorCode(parser) != XML_ERROR_ABORTED || zu_parse_was_refused()) {
          checked = 1;
          if (line)
            *line = (unsigned long)ZU_LINE_NUMBER(parser);
        }
        break;
      }
      if (xmlparser && status == XML_STATUS_SUSPENDED) {
        zu_parse_pop();
        return 0;
      }
      if (done)
        break;
      buf = XML_GetBuffer(parser, PARSE_BUFFER_SIZE);
    }
  zu_parse_pop();
  XML_ParserFree(parser);
#if defined(USE_ZUARCHIVE)
  if (!zu_member_free(zipfile) && checked == 0)
    checked = 2;
#elif defined(USE_MINIZ)
  if (!mz_zip_reader_extract_iter_free(zipfile) && checked == 0)
    checked = 2;
#elif defined(USE_MINIZIP)
  unzCloseCurrentFile(zip);
#else
  zip_fclose(zipfile);
#endif
  //return (status == XML_STATUS_ERROR != XML_ERROR_FINISHED ? 1 : 0);
  return checked;
}

XML_Parser expat_process_zip_file_suspendable (ZIPFILEENTRYTYPE* zipfile, XML_StartElementHandler start_handler, XML_EndElementHandler end_handler, XML_CharacterDataHandler data_handler, void* callbackdata)
{
  XML_Parser result;
  if ((result = XML_ParserCreate(NULL)) != NULL) {
    XML_SetUserData(result, callbackdata);
    XML_SetElementHandler(result, start_handler, end_handler);
    XML_SetCharacterDataHandler(result, data_handler);
    XML_SetStartDoctypeDeclHandler(result, zu_refuse_doctype);
  }
  return result;
}

//zuxlsx: whether the last expat_process_zip_file_resume() refused a DOCTYPE
static int zu_resume_refused = 0;

static enum XML_Status expat_process_zip_file_resume_inner (ZIPFILEENTRYTYPE* zipfile, XML_Parser xmlparser);

enum XML_Status expat_process_zip_file_resume (ZIPFILEENTRYTYPE* zipfile, XML_Parser xmlparser)
{
  enum XML_Status status;
  zu_parse_push(xmlparser);
  status = expat_process_zip_file_resume_inner(zipfile, xmlparser);
  zu_resume_refused = zu_parse_pop();
  return status;
}

static enum XML_Status expat_process_zip_file_resume_inner (ZIPFILEENTRYTYPE* zipfile, XML_Parser xmlparser)
{
  enum XML_Status status;
  status = XML_ResumeParser(xmlparser);
  if (status == XML_STATUS_SUSPENDED)
    return status;
  if (status == XML_STATUS_ERROR && XML_GetErrorCode(xmlparser) != XML_ERROR_NOT_SUSPENDED)
    return status;
  void* buf;
#if defined(USE_ZUARCHIVE)
  size_t buflen;
#elif defined(USE_MINIZ)
  size_t buflen;
#elif defined(USE_MINIZIP)
  int buflen;
#else
  zip_int64_t buflen;
#endif
  int done;
  buf = XML_GetBuffer(xmlparser, PARSE_BUFFER_SIZE);
#if defined(USE_ZUARCHIVE)
  while (buf) {
    buflen = zu_member_read(zipfile, buf, PARSE_BUFFER_SIZE);
#elif defined(USE_MINIZ)
  while (buf) {
    buflen = mz_zip_reader_extract_iter_read(zipfile, buf, PARSE_BUFFER_SIZE);
#elif defined(USE_MINIZIP)
  while (buf && (buflen = unzReadCurrentFile(zipfile, buf, PARSE_BUFFER_SIZE)) >= 0) {
#else
  while (buf && (buflen = zip_fread(zipfile, buf, PARSE_BUFFER_SIZE)) >= 0) {
#endif
    done = buflen < PARSE_BUFFER_SIZE;
    if ((status = XML_ParseBuffer(xmlparser, (int)buflen, (done ? 1 : 0))) == XML_STATUS_ERROR)
      return status;
    if (status == XML_STATUS_SUSPENDED)
      return status;
    if (done)
      break;
    buf = XML_GetBuffer(xmlparser, PARSE_BUFFER_SIZE);
  }
  //XML_ParserFree(xmlparser);
  return status;
}

//compare XML name ignoring case and ignoring namespace (returns 0 on match)
#ifdef ASSUME_NO_NAMESPACE
#define XML_Char_icmp_ins XML_Char_icmp
#else
int XML_Char_icmp_ins (const XML_Char* value, const XML_Char* name)
{
  size_t valuelen;
  size_t namelen;
  if (!value)
    return (!name ? 0 : -1);
  if (!name)
    return -1;
  valuelen = XML_Char_len(value);
  namelen = XML_Char_len(name);
  if (valuelen == namelen)
    return XML_Char_icmp(value, name);
  if (valuelen > namelen) {
    if (value[valuelen - namelen - 1] != ':')
      return 1;
    return XML_Char_icmp(value + (valuelen - namelen), name);
  }
  return -1;
}
#endif

//get expat attribute by name, returns NULL if not found
const XML_Char* get_expat_attr_by_name (const XML_Char** atts, const XML_Char* name)
{
  const XML_Char** p = atts;
  if (p) {
    while (*p) {
      //if (XML_Char_icmp(*p++, name) == 0)
      if (XML_Char_icmp_ins(*p++, name) == 0)
        return *p;
      p++;
    }
  }
  return NULL;
}

//generate .rels filename, returns NULL on error, caller must free result
XML_Char* get_relationship_filename (const XML_Char* filename)
{
  XML_Char* result;
  size_t filenamelen = XML_Char_len(filename);
  if ((result = XML_Char_malloc(filenamelen + 12)) != NULL) {
    size_t i = filenamelen;
    while (i > 0) {
      if (filename[i - 1] == '/')
        break;
      i--;
    }
    XML_Char_poscpy(result, 0, filename, i);
    XML_Char_poscpy(result, i, X("_rels/"), 6);
    XML_Char_poscpy(result, i + 6, filename + i, filenamelen - i);
    XML_Char_poscpy(result, filenamelen + 6, X(".rels"), 6);
  }
  return result;
}

//join basepath and filename (caller must free result)
XML_Char* join_basepath_filename (const XML_Char* basepath, const XML_Char* filename)
{
  XML_Char* result = NULL;
  if (filename && *filename) {
    if (filename[0] == '/' && filename[1]) {
      //file is absolute: remove leading slash
      result = XML_Char_dup(filename + 1);
    } else {
      //file is relative: prepend base path
      size_t basepathlen = (basepath ? XML_Char_len(basepath) : 0);
      size_t filenamelen = XML_Char_len(filename);
      if ((result = XML_Char_malloc(basepathlen + filenamelen + 1)) != NULL) {
        if (basepathlen > 0)
          XML_Char_poscpy(result, 0, basepath, basepathlen);
        XML_Char_poscpy(result, basepathlen, filename, filenamelen);
        result[basepathlen + filenamelen] = 0;
      }
    }
  }
  return result;
}

//zuxlsx: Excel's grid ends at XFD1048576. The two parsers below saturate one
//past it, so a reference beyond the grid is recognisable and a long one
//cannot wrap size_t.
#define XLSXIO_MAX_ROWS 1048576
#define XLSXIO_MAX_COLS 16384

//determine column number based on cell coordinate (e.g. "A1"), returns 1-based column number or 0 on error
size_t get_col_nr (const XML_Char* A1col)
{
  const XML_Char* p = A1col;
  size_t result = 0;
  if (p) {
    while (*p) {
      if (result > XLSXIO_MAX_COLS)
        result = XLSXIO_MAX_COLS + 1;
      if (*p >= 'A' && *p <= 'Z')
        result = result * 26 + (*p - 'A') + 1;
      else if (*p >= 'a' && *p <= 'z')
        result = result * 26 + (*p - 'a') + 1;
      else if (*p >= '0' && *p <= '9' && p != A1col)
        return result;
      else
        break;
      p++;
    }
  }
  return 0;
}

//determine row number based on cell coordinate (e.g. "A1"), returns 1-based row number or 0 on error
size_t get_row_nr (const XML_Char* A1col)
{
  const XML_Char* p = A1col;
  size_t result = 0;
  if (p) {
    while (*p) {
      if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z'))
        ;
      else if (*p >= '0' && *p <= '9' && p != A1col) {
        if (result > XLSXIO_MAX_ROWS)
          result = XLSXIO_MAX_ROWS + 1;
        result = result * 10 + (*p - '0');
      }
      else
        return 0;
      p++;
    }
  }
  return result;
}

////////////////////////////////////////////////////////////////////////

struct xlsxio_read_struct {
  ZIPFILETYPE* zip;
  FILE* zip_file;
  void* zip_data;
  int zip_freedata;
};

DLL_EXPORT_XLSXIO xlsxioreader xlsxioread_open (const char* filename)
{
  xlsxioreader result;
  if ((result = (xlsxioreader)calloc(1, sizeof(struct xlsxio_read_struct))) != NULL) {
#if defined(USE_ZUARCHIVE)
    if (zuxlsx_archive_open(&result->zip, filename, NULL, 0, ZUAR_FORMAT_ZIP) != ZUAR_OK) {
      free(result);
      return NULL;
    }
#elif defined(USE_MINIZ)
    if ((result->zip = (ZIPFILETYPE*)calloc(1, sizeof(ZIPFILETYPE))) == NULL || !mz_zip_reader_init_file(result->zip, filename, 0)) {
      free(result->zip);
      free(result);
      return NULL;
    }
#elif defined(USE_MINIZIP)
    if ((result->zip = unzOpen(filename)) == NULL) {
      free(result);
      return NULL;
    }
#else
    if ((result->zip = zip_open(filename, ZIP_RDONLY, NULL)) == NULL) {
      free(result);
      return NULL;
    }
#endif
  }
  return result;
}

#ifdef USE_MINIZIP
struct minizip_io_filehandle_data {
  int filehandle;
};

voidpf ZCALLBACK minizip_io_filehandle_open_file_fn (voidpf opaque, const char* filename, int mode)
{
  if (!opaque || ((struct minizip_io_filehandle_data*)opaque)->filehandle < 0)
    return NULL;
  return &((struct minizip_io_filehandle_data*)opaque)->filehandle;
}

uLong ZCALLBACK minizip_io_filehandle_read_file_fn (voidpf opaque, voidpf stream, void* buf, uLong size)
{
  IOSIZETYPE len;
  if (!opaque || !stream || !buf || size == 0)
    return 0;
  if ((len = IOFN(read)(*(int*)stream, buf, size)) < 0)
    return 0;
  return len;
}

/*
uLong ZCALLBACK minizip_io_filehandle_write_file_fn (voidpf opaque, voidpf stream, const void* buf, uLong size)
{
  return 0;
}
*/

int ZCALLBACK minizip_io_filehandle_close_file_fn (voidpf opaque, voidpf stream)
{
  if (stream)
    close(*(int*)stream);
  free(opaque);
  return 0;
}

int ZCALLBACK minizip_io_filehandle_testerror_file_fn (voidpf opaque, voidpf stream)
{
  return 0;
}

long ZCALLBACK minizip_io_filehandle_tell_file_fn (voidpf opaque, voidpf stream)
{
  return IOFN(lseek)(*(int*)stream, 0, SEEK_CUR);
}

long ZCALLBACK minizip_io_filehandle_seek_file_fn (voidpf opaque, voidpf stream, uLong offset, int origin)
{
  int whence;
  if (!opaque || !stream)
    return -1;
  switch (origin) {
    case ZLIB_FILEFUNC_SEEK_CUR :
      whence = SEEK_CUR;
      break;
    case ZLIB_FILEFUNC_SEEK_END :
      whence = SEEK_END;
      break;
    case ZLIB_FILEFUNC_SEEK_SET :
      whence = SEEK_SET;
      break;
    default :
      return -1;
  }
  return (IOFN(lseek)(*(int*)stream, offset, whence) >= 0 ? 0 : -1);
}
#endif

DLL_EXPORT_XLSXIO xlsxioreader xlsxioread_open_filehandle (int filehandle)
{
  xlsxioreader result;
  if ((result = (xlsxioreader)calloc(1, sizeof(struct xlsxio_read_struct))) != NULL) {
#if defined(USE_ZUARCHIVE)
    //zuxlsx: zuarchive opens a path or bytes, not a descriptor
    (void)filehandle;
    free(result);
    return NULL;
#elif defined(USE_MINIZ)
    if ((result->zip_file = fdopen(filehandle, "rb")) == NULL || (result->zip = (ZIPFILETYPE*)calloc(1, sizeof(ZIPFILETYPE))) == NULL || !mz_zip_reader_init_cfile(result->zip, result->zip_file, 0, 0)) {
      if (result->zip_file)
        fclose(result->zip_file);
      free(result->zip);
      free(result);
      return NULL;
    }
#elif defined(USE_MINIZIP)
    zlib_filefunc_def minizip_io_filehandle_functions;
    if ((minizip_io_filehandle_functions.opaque = malloc(sizeof(struct minizip_io_filehandle_data))) == NULL) {
      free(result);
      return NULL;
    }
    minizip_io_filehandle_functions.zopen_file = minizip_io_filehandle_open_file_fn;
    minizip_io_filehandle_functions.zread_file = minizip_io_filehandle_read_file_fn;
    minizip_io_filehandle_functions.zwrite_file = /*minizip_io_filehandle_write_file_fn*/NULL;
    minizip_io_filehandle_functions.ztell_file = minizip_io_filehandle_tell_file_fn;
    minizip_io_filehandle_functions.zseek_file = minizip_io_filehandle_seek_file_fn;
    minizip_io_filehandle_functions.zclose_file = minizip_io_filehandle_close_file_fn;
    minizip_io_filehandle_functions.zerror_file = minizip_io_filehandle_testerror_file_fn;
    ((struct minizip_io_filehandle_data*)minizip_io_filehandle_functions.opaque)->filehandle = filehandle;
    if ((result->zip = unzOpen2(NULL, &minizip_io_filehandle_functions)) == NULL) {
      free(result);
      return NULL;
    }
#else
    if ((result->zip = zip_fdopen(filehandle, ZIP_RDONLY, NULL)) == NULL) {
      free(result);
      return NULL;
    }
#endif
  }
  return result;
}

#ifdef USE_MINIZIP
struct minizip_io_memory_data {
  void* data;
  uint64_t datalen;
  int freedata;
};

struct minizip_io_memory_handle {
  uint64_t pos;
};

voidpf ZCALLBACK minizip_io_memory_open_file_fn (voidpf opaque, const char* filename, int mode)
{
  struct minizip_io_memory_handle* result;
  if (!opaque || !((struct minizip_io_memory_data*)opaque)->data)
    return NULL;
  if ((result = (struct minizip_io_memory_handle*)malloc(sizeof(struct minizip_io_memory_handle))) != NULL) {
    result->pos = 0;
  }
  return result;
}

uLong ZCALLBACK minizip_io_memory_read_file_fn (voidpf opaque, voidpf stream, void* buf, uLong size)
{
  uLong len;
  if (!opaque || !stream || !buf || size == 0)
    return 0;
  if (((struct minizip_io_memory_handle*)stream)->pos + size <= ((struct minizip_io_memory_data*)opaque)->datalen)
    len = size;
  else
    len = ((struct minizip_io_memory_data*)opaque)->datalen - ((struct minizip_io_memory_handle*)stream)->pos;
  memcpy(buf, (char *)(((struct minizip_io_memory_data*)opaque)->data) + ((struct minizip_io_memory_handle*)stream)->pos, len);
  ((struct minizip_io_memory_handle*)stream)->pos += len;
  return len;
}

/*
uLong ZCALLBACK minizip_io_memory_write_file_fn (voidpf opaque, voidpf stream, const void* buf, uLong size)
{
  return 0;
}
*/

int ZCALLBACK minizip_io_memory_close_file_fn (voidpf opaque, voidpf stream)
{
  free(stream);
  if (opaque && ((struct minizip_io_memory_data*)opaque)->freedata)
    free(((struct minizip_io_memory_data*)opaque)->data);
  free(opaque);
  return 0;
}

int ZCALLBACK minizip_io_memory_testerror_file_fn (voidpf opaque, voidpf stream)
{
  return 0;
}

long ZCALLBACK minizip_io_memory_tell_file_fn (voidpf opaque, voidpf stream)
{
  if (!opaque || !stream)
    return 0;
  return ((struct minizip_io_memory_handle*)stream)->pos;
}

long ZCALLBACK minizip_io_memory_seek_file_fn (voidpf opaque, voidpf stream, uLong offset, int origin)
{
  switch (origin) {
    case ZLIB_FILEFUNC_SEEK_CUR :
      /*if (offset < 0) {
        if (((struct minizip_io_memory_handle*)stream)->pos < -offset)
          ((struct minizip_io_memory_handle*)stream)->pos = 0;
        else
          ((struct minizip_io_memory_handle*)stream)->pos += offset;
      } else*/ {
        if (((struct minizip_io_memory_handle*)stream)->pos + offset > ((struct minizip_io_memory_data*)opaque)->datalen)
          ((struct minizip_io_memory_handle*)stream)->pos = ((struct minizip_io_memory_data*)opaque)->datalen;
        else
          ((struct minizip_io_memory_handle*)stream)->pos += offset;
      }
      break;
    case ZLIB_FILEFUNC_SEEK_END :
      /*if (offset < 0) {
        if (((struct minizip_io_memory_data*)opaque)->datalen < -offset)
          ((struct minizip_io_memory_handle*)stream)->pos = 0;
        else
          ((struct minizip_io_memory_handle*)stream)->pos = ((struct minizip_io_memory_data*)opaque)->datalen + offset;
      } else*/ {
        ((struct minizip_io_memory_handle*)stream)->pos = ((struct minizip_io_memory_data*)opaque)->datalen;
      }
      break;
    case ZLIB_FILEFUNC_SEEK_SET :
      /*if (offset < 0) {
        ((struct minizip_io_memory_handle*)stream)->pos = 0;
      } else*/ {
        if (offset > ((struct minizip_io_memory_data*)opaque)->datalen)
          ((struct minizip_io_memory_handle*)stream)->pos = ((struct minizip_io_memory_data*)opaque)->datalen;
        else
          ((struct minizip_io_memory_handle*)stream)->pos = offset;
      }
      ((struct minizip_io_memory_handle*)stream)->pos = offset;
      break;
    default :
      return -1;
  }
  return 0;
}
#endif

DLL_EXPORT_XLSXIO xlsxioreader xlsxioread_open_memory (void* data, uint64_t datalen, int freedata)
{
  xlsxioreader result;
#if defined(USE_ZUARCHIVE)
  if ((result = (xlsxioreader)calloc(1, sizeof(struct xlsxio_read_struct))) != NULL) {
    result->zip_data = data;
    result->zip_freedata = freedata;
    if (zuxlsx_archive_open(&result->zip, NULL, data, (size_t)datalen, ZUAR_FORMAT_ZIP) != ZUAR_OK) {
      if (freedata)
        free(data);
      free(result);
      return NULL;
    }
  }
#elif defined(USE_MINIZ)
  if ((result = (xlsxioreader)calloc(1, sizeof(struct xlsxio_read_struct))) != NULL) {
    result->zip_data = data;
    result->zip_freedata = freedata;
    if ((result->zip = (ZIPFILETYPE*)calloc(1, sizeof(ZIPFILETYPE))) == NULL || !mz_zip_reader_init_mem(result->zip, data, datalen, 0)) {
      if (freedata)
        free(data);
      free(result->zip);
      free(result);
      return NULL;
    }
  }
#elif defined(USE_MINIZIP)
  if ((result = (xlsxioreader)malloc(sizeof(struct xlsxio_read_struct))) != NULL) {
    zlib_filefunc_def minizip_io_memory_functions;
    if ((minizip_io_memory_functions.opaque = malloc(sizeof(struct minizip_io_memory_data))) == NULL) {
      free(result);
      return NULL;
    }
    minizip_io_memory_functions.zopen_file = minizip_io_memory_open_file_fn;
    minizip_io_memory_functions.zread_file = minizip_io_memory_read_file_fn;
    minizip_io_memory_functions.zwrite_file = /*minizip_io_memory_write_file_fn*/NULL;
    minizip_io_memory_functions.ztell_file = minizip_io_memory_tell_file_fn;
    minizip_io_memory_functions.zseek_file = minizip_io_memory_seek_file_fn;
    minizip_io_memory_functions.zclose_file = minizip_io_memory_close_file_fn;
    minizip_io_memory_functions.zerror_file = minizip_io_memory_testerror_file_fn;
    ((struct minizip_io_memory_data*)minizip_io_memory_functions.opaque)->data = data;
    ((struct minizip_io_memory_data*)minizip_io_memory_functions.opaque)->datalen = datalen;
    ((struct minizip_io_memory_data*)minizip_io_memory_functions.opaque)->freedata = freedata;
    if ((result->zip = unzOpen2(NULL, &minizip_io_memory_functions)) == NULL) {
      free(result);
      return NULL;
    }
  }
#else
  zip_source_t* zipsrc;
  if ((zipsrc = zip_source_buffer_create(data, datalen, freedata, NULL)) == NULL) {
    return NULL;
  }
  if ((result = (xlsxioreader)malloc(sizeof(struct xlsxio_read_struct))) != NULL) {
    if ((result->zip = zip_open_from_source(zipsrc, ZIP_RDONLY, NULL)) == NULL) {
      zip_source_free(zipsrc);
      free(result);
      return NULL;
    }
  }
#endif
  return result;
}

DLL_EXPORT_XLSXIO void xlsxioread_close (xlsxioreader handle)
{
  if (handle) {
    //note: no need to call zip_source_free() after successful use in zip_open_from_source()
#if defined(USE_ZUARCHIVE)
    zuar_archive_close(&handle->zip);
    if (handle->zip_freedata)
      free(handle->zip_data);
#elif defined(USE_MINIZ)
    mz_zip_reader_end(handle->zip);
    free(handle->zip);
    if (handle->zip_file)
      fclose(handle->zip_file);
    if (handle->zip_freedata)
      free(handle->zip_data);
#elif defined(USE_MINIZIP)
    unzClose(handle->zip);
#else
    zip_close(handle->zip);
#endif
    free(handle);
  }
}

////////////////////////////////////////////////////////////////////////

//callback function definition for use with iterate_files_by_contenttype
typedef void (*contenttype_file_callback_fn)(ZIPFILETYPE* zip, const XML_Char* filename, const XML_Char* contenttype, void* callbackdata);

struct iterate_files_by_contenttype_callback_data {
  ZIPFILETYPE* zip;
  const XML_Char* contenttype;
  contenttype_file_callback_fn filecallbackfn;
  void* filecallbackdata;
};

//expat callback function for element start used by iterate_files_by_contenttype
void iterate_files_by_contenttype_expat_callback_element_start (void* callbackdata, const XML_Char* name, const XML_Char** atts)
{
  struct iterate_files_by_contenttype_callback_data* data = (struct iterate_files_by_contenttype_callback_data*)callbackdata;
  if (XML_Char_icmp_ins(name, X("Override")) == 0) {
    //explicitly specified file
    const XML_Char* contenttype;
    const XML_Char* partname;
    if ((contenttype = get_expat_attr_by_name(atts, X("ContentType"))) != NULL && XML_Char_icmp(contenttype, data->contenttype) == 0) {
      if ((partname = get_expat_attr_by_name(atts, X("PartName"))) != NULL) {
        if (partname[0] == '/')
          partname++;
        data->filecallbackfn(data->zip, partname, contenttype, data->filecallbackdata);
      }
    }
  } else if (XML_Char_icmp_ins(name, X("Default")) == 0) {
    //by extension
    const XML_Char* contenttype;
    const XML_Char* extension;
    if ((contenttype = get_expat_attr_by_name(atts, X("ContentType"))) != NULL && XML_Char_icmp(contenttype, data->contenttype) == 0) {
      if ((extension = get_expat_attr_by_name(atts, X("Extension"))) != NULL) {
        XML_Char* filename;
        size_t filenamelen;
        size_t extensionlen = XML_Char_len(extension);
#if defined(USE_ZUARCHIVE)
        size_t i;
        size_t zipnumfiles = 0;
        zuar_archive_count(data->zip, &zipnumfiles);
        for (i = 0; i < zipnumfiles; i++) {
          zuar_archive_entry entry;
          entry.struct_size = (uint32_t)sizeof(entry);
          if (zuar_archive_entry_at(data->zip, i, &entry) != ZUAR_OK)
            continue;
          filename = XML_Char_dupchar(entry.name);
#elif defined(USE_MINIZ)
        mz_uint i;
        mz_uint zipnumfiles = mz_zip_reader_get_num_files(data->zip);
        for (i = 0; i < zipnumfiles; i++) {
          mz_zip_archive_file_stat filestat;
          if (!mz_zip_reader_file_stat(data->zip, i, &filestat))
            continue;
          filename = XML_Char_dupchar(filestat.m_filename);
#elif defined(USE_MINIZIP)
#define UNZIP_FILENAME_BUFFER_STEP 32
        char* buf;
        size_t buflen;
        int status;
unz_global_info zipglobalinfo;
unzGetGlobalInfo(data->zip, &zipglobalinfo);
        buf = (char*)malloc(buflen = UNZIP_FILENAME_BUFFER_STEP);
        status = unzGoToFirstFile(data->zip);
        while (status == UNZ_OK) {
          buf[buflen - 1] = 0;
          while ((status = unzGetCurrentFileInfo(data->zip, NULL, buf, buflen, NULL, 0, NULL, 0)) == UNZ_OK && buf[buflen - 1] != 0) {
            buflen += UNZIP_FILENAME_BUFFER_STEP;
            if ((buf = (char*)realloc(buf, buflen)) == NULL) {
              //memory allocation error
              return;
            }
            buf[buflen - 1] = 0;
          }
          if (status != UNZ_OK)
            break;
          filename = XML_Char_dupchar(buf);
          status = unzGoToNextFile(data->zip);
#else
        zip_int64_t i;
        zip_int64_t zipnumfiles = zip_get_num_entries(data->zip, 0);
        for (i = 0; i < zipnumfiles; i++) {
          filename = XML_Char_dupchar(zip_get_name(data->zip, i, ZIP_FL_ENC_GUESS));
#endif
          filenamelen = XML_Char_len(filename);
          if (filenamelen > extensionlen && filename[filenamelen - extensionlen - 1] == '.' && XML_Char_icmp(filename + filenamelen - extensionlen, extension) == 0) {
            data->filecallbackfn(data->zip, filename, contenttype, data->filecallbackdata);
          }
          free(filename);
        }
#ifdef USE_MINIZIP
        free(buf);
#endif
      }
    }
  }
}

//list file names by content type
int iterate_files_by_contenttype (ZIPFILETYPE* zip, const XML_Char* contenttype, contenttype_file_callback_fn filecallbackfn, void* filecallbackdata, XML_Parser* xmlparser)
{
  struct iterate_files_by_contenttype_callback_data callbackdata = {
    .zip = zip,
    .contenttype = contenttype,
    .filecallbackfn = filecallbackfn,
    .filecallbackdata = filecallbackdata
  };
  return expat_process_zip_file(zip, X("[Content_Types].xml"), iterate_files_by_contenttype_expat_callback_element_start, NULL, NULL, &callbackdata, xmlparser);
}

////////////////////////////////////////////////////////////////////////

//callback structure used by main_sheet_list_expat_callback_element_start
struct main_sheet_list_callback_data {
  XML_Parser xmlparser;
  xlsxioread_list_sheets_callback_fn callback;
  void* callbackdata;
};

//callback used by xlsxioread_list_sheets
void main_sheet_list_expat_callback_element_start (void* callbackdata, const XML_Char* name, const XML_Char** atts)
{
  struct main_sheet_list_callback_data* data = (struct main_sheet_list_callback_data*)callbackdata;
  if (data && data->callback) {
    if (XML_Char_icmp_ins(name, X("sheet")) == 0) {
      const XML_Char* sheetname;
      //const XML_Char* relid = get_expat_attr_by_name(atts, X("r:id"));
      if ((sheetname = get_expat_attr_by_name(atts, X("name"))) != NULL) {
        if (data->callback) {
          if ((*data->callback)(sheetname, data->callbackdata) != 0) {
            XML_StopParser(data->xmlparser, XML_FALSE);
            return;
          }
/*
        } else {
          //for non-calback method suspend here
          XML_StopParser(data->xmlparser, XML_TRUE);
*/
        }
      }
    }
  }
}

//process contents each sheet listed in main sheet
void xlsxioread_list_sheets_callback (ZIPFILETYPE* zip, const XML_Char* filename, const XML_Char* contenttype, void* callbackdata)
{
  //get sheet information from file
  expat_process_zip_file(zip, filename, main_sheet_list_expat_callback_element_start, NULL, NULL, callbackdata, &((struct main_sheet_list_callback_data*)callbackdata)->xmlparser);
}

//list all worksheets
DLL_EXPORT_XLSXIO void xlsxioread_list_sheets (xlsxioreader handle, xlsxioread_list_sheets_callback_fn callback, void* callbackdata)
{
  if (!handle || !callback)
    return;
  //process contents of main sheet
  struct main_sheet_list_callback_data sheetcallbackdata = {
    .xmlparser = NULL,
    .callback = callback,
    .callbackdata = callbackdata
  };
  iterate_files_by_contenttype(handle->zip, xlsx_content_type, xlsxioread_list_sheets_callback, &sheetcallbackdata, &sheetcallbackdata.xmlparser);
  iterate_files_by_contenttype(handle->zip, xlsm_content_type, xlsxioread_list_sheets_callback, &sheetcallbackdata, &sheetcallbackdata.xmlparser);
  iterate_files_by_contenttype(handle->zip, xltx_content_type, xlsxioread_list_sheets_callback, &sheetcallbackdata, &sheetcallbackdata.xmlparser);
  iterate_files_by_contenttype(handle->zip, xltm_content_type, xlsxioread_list_sheets_callback, &sheetcallbackdata, &sheetcallbackdata.xmlparser);
}

////////////////////////////////////////////////////////////////////////

/* zuxlsx: does a relationship Type name the given OOXML relationship?

   ECMA-376 defines two namespace families. Transitional, which Excel writes
   by default, roots relationship types at
   http://schemas.openxmlformats.org/officeDocument/2006/relationships/ .
   Strict -- the ISO/IEC 29500 variant Excel writes for "Strict Open XML
   Spreadsheet" -- roots them at
   http://purl.oclc.org/ooxml/officeDocument/relationships/ .

   xlsxio compared against the transitional spelling only, so in a strict
   workbook no worksheet, shared string table or styles part was ever located.
   That failed silently rather than loudly: listing sheets still worked,
   because it reads workbook.xml directly, and the worksheet then read as
   empty with no error of any kind.

   The base is matched case-insensitively and then the remainder compared, so
   only these two families match: testing the last path component alone would
   accept a "worksheet" relationship from any vocabulary at all. */
static int reltype_is (const XML_Char* reltype, const XML_Char* name)
{
  static const char* const BASES[] = {
    "http://schemas.openxmlformats.org/officeDocument/2006/relationships/",
    "http://purl.oclc.org/ooxml/officeDocument/relationships/"
  };
  size_t i;

  if (!reltype || !name)
    return 0;
  for (i = 0; i < sizeof(BASES) / sizeof(BASES[0]); i++) {
    const char* base = BASES[i];
    size_t j = 0;
    while (base[j] != '\0') {
      char a = (char)reltype[j];
      char b = base[j];
      if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
      if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
      if (a != b)
        break;
      j++;
    }
    if (base[j] == '\0' && XML_Char_icmp(reltype + j, name) == 0)
      return 1;
  }
  return 0;
}

//callback data structure used by main_sheet_get_sheetfile_callback
struct main_sheet_get_rels_callback_data {
  XML_Parser xmlparser;
  const XML_Char* sheetname;
  XML_Char* basepath;
  XML_Char* sheetrelid;
  XML_Char* sheetfile;
  XML_Char* sharedstringsfile;
  XML_Char* stylesfile;
  int date1904;                         //zuxlsx: workbookPr/@date1904
};

//determine relationship id for specific sheet name
void main_sheet_get_relid_expat_callback_element_start (void* callbackdata, const XML_Char* name, const XML_Char** atts)
{
  struct main_sheet_get_rels_callback_data* data = (struct main_sheet_get_rels_callback_data*)callbackdata;
  //zuxlsx: the date epoch. workbookPr precedes sheets in workbook.xml, so
  //this is seen before the parser is stopped at the matching <sheet>.
  if (XML_Char_icmp_ins(name, X("workbookPr")) == 0) {
    const XML_Char* d = get_expat_attr_by_name(atts, X("date1904"));
    if (d && (*d == '1' || XML_Char_icmp_ins(d, X("true")) == 0))
      data->date1904 = 1;
  }
  if (XML_Char_icmp_ins(name, X("sheet")) == 0) {
    const XML_Char* sheetname;
    if ((sheetname = get_expat_attr_by_name(atts, X("name"))) != NULL && (!data->sheetname || XML_Char_icmp(sheetname, data->sheetname) == 0)) {
      const XML_Char* relid = get_expat_attr_by_name(atts, X("id"));
      if (relid && *relid) {
        data->sheetrelid = XML_Char_dup(relid);
        XML_StopParser(data->xmlparser, XML_FALSE);
        return;
      }
    }
  }
}

//determine file names for specific relationship id
void main_sheet_get_sheetfile_expat_callback_element_start (void* callbackdata, const XML_Char* name, const XML_Char** atts)
{
  struct main_sheet_get_rels_callback_data* data = (struct main_sheet_get_rels_callback_data*)callbackdata;
  if (data->sheetrelid) {
    if (XML_Char_icmp_ins(name, X("Relationship")) == 0) {
      const XML_Char* reltype;
      if ((reltype = get_expat_attr_by_name(atts, X("Type"))) != NULL) {
        if (reltype_is(reltype, X("worksheet"))) {
          const XML_Char* relid = get_expat_attr_by_name(atts, X("Id"));
          /* zuxlsx: relid is NULL when the element carries no Id at all.
             XML_Char_icmp is strcasecmp, which does not accept it: a
             <Relationship> with a worksheet Type and no Id segfaulted the
             process. The adjacent Target lookup below guards the same way. */
          if (relid && XML_Char_icmp(relid, data->sheetrelid) == 0) {
            const XML_Char* filename = get_expat_attr_by_name(atts, X("Target"));
            if (filename && *filename) {
              data->sheetfile = join_basepath_filename(data->basepath, filename);
            }
          }
        } else if (reltype_is(reltype, X("sharedStrings"))) {
          const XML_Char* filename = get_expat_attr_by_name(atts, X("Target"));
          if (filename && *filename) {
            data->sharedstringsfile = join_basepath_filename(data->basepath, filename);
          }
        } else if (reltype_is(reltype, X("styles"))) {
          const XML_Char* filename = get_expat_attr_by_name(atts, X("Target"));
          if (filename && *filename) {
            data->stylesfile = join_basepath_filename(data->basepath, filename);
          }
        }
      }
    }
  }
}

//determine the file name for a specified sheet name
void main_sheet_get_sheetfile_callback (ZIPFILETYPE* zip, const XML_Char* filename, const XML_Char* contenttype, void* callbackdata)
{
  struct main_sheet_get_rels_callback_data* data = (struct main_sheet_get_rels_callback_data*)callbackdata;
  if (!data->sheetrelid) {
    expat_process_zip_file(zip, filename, main_sheet_get_relid_expat_callback_element_start, NULL, NULL, callbackdata, &data->xmlparser);
  }
  if (data->sheetrelid) {
    XML_Char* relfilename;
    //determine base name (including trailing slash)
    size_t i = XML_Char_len(filename);
    while (i > 0) {
      if (filename[i - 1] == '/')
        break;
      i--;
    }
    if (data->basepath)
      free(data->basepath);
    if ((data->basepath = XML_Char_malloc(i + 1)) != NULL) {
      XML_Char_poscpy(data->basepath, 0, filename, i);
      data->basepath[i] = 0;
    }
    //find sheet filename in relationship contents
    if ((relfilename = get_relationship_filename(filename)) != NULL) {
      expat_process_zip_file(zip, relfilename, main_sheet_get_sheetfile_expat_callback_element_start, NULL, NULL, callbackdata, &data->xmlparser);
      free(relfilename);
    } else {
      free(data->sheetrelid);
      data->sheetrelid = NULL;
      if (data->basepath) {
        free(data->basepath);
        data->basepath = NULL;
      }
    }
  }
}

////////////////////////////////////////////////////////////////////////

typedef enum {
  none,
  value_string,
  inline_string,
  shared_string,
  boolean_string,
  error_string,
  formula_string,
  date_string
} cell_string_type_enum;

////////////////////////////////////////////////////////////////////////

/* zuxlsx: xl/styles.xml, reduced to the one question a reader must ask of it.
   OOXML stores a date as an ordinary number; the number format attached to
   the cell is the only thing that says it is a date. Upstream locates the
   styles part and then frees the name without opening it, so that
   information was simply absent.

   Two tables are needed. cellXfs maps a cell's s= index to a numFmtId, and
   numFmts declares the format codes for ids at or above 164; below that the
   ids are built in and carry no code. */
struct numfmt_table {
  int* xf;                 //numFmtId per cellXfs entry, in document order
  size_t xf_count;
  size_t xf_size;
  int* custom_id;          //ids declared in <numFmts>
  int* custom_isdate;
  size_t custom_count;
  size_t custom_size;
  int in_cellxfs;          //<xf> appears in cellStyleXfs too; only cellXfs counts
  int oom;
};

/* Does a format code describe a date or a time?
   Literal text in quotes, backslash escapes and bracketed sections such as
   [Red] must not be scanned: "day" is text, [h] is elapsed hours. */
static int numfmt_code_is_date (const XML_Char* code)
{
  const XML_Char* p = code;
  if (!p)
    return 0;
  while (*p) {
    if (*p == '"') {
      for (p++; *p && *p != '"'; p++) ;
      if (*p) p++;
    } else if (*p == '\\') {
      p++;
      if (*p) p++;
    } else if (*p == '[') {
      const XML_Char* q = p + 1;
      int elapsed = 0;
      //zuxlsx: elapsed time is [h], [mm], [ss] and so on: one letter,
      //repeated, and nothing else. Locale tags such as [$$-en-US] and
      //colours such as [Magenta] contain those letters too.
      XML_Char first = (XML_Char)((*q >= 'A' && *q <= 'Z') ? *q - 'A' + 'a' : *q);
      if (first == 'h' || first == 'm' || first == 's') {
        elapsed = 1;
        for (; *q && *q != ']'; q++)
          if (((*q >= 'A' && *q <= 'Z') ? *q - 'A' + 'a' : *q) != first)
            elapsed = 0;
      } else {
        for (; *q && *q != ']'; q++) ;
      }
      if (elapsed)
        return 1;
      p = (*q ? q + 1 : q);
    } else {
      switch (*p) {
        case 'y': case 'Y': case 'd': case 'D':
        case 'h': case 'H': case 's': case 'S':
          return 1;
        case 'm': case 'M':
          //month or minute; either way the cell is a date or a time
          return 1;
        default:
          break;
      }
      p++;
    }
  }
  return 0;
}

/* Built-in ids with date or time semantics, per ECMA-376 part 1, 18.8.30.
   zuxlsx: 27-36 and 50-58 are the East Asian date formats and 71-81 the Thai
   ones; Excel writes them without declaring them in <numFmts>. */
static int numfmt_builtin_is_date (int id)
{
  return (id >= 14 && id <= 22) || (id >= 27 && id <= 36) ||
         (id >= 45 && id <= 47) || (id >= 50 && id <= 58) ||
         (id >= 71 && id <= 81);
}

static struct numfmt_table* numfmt_table_create (void)
{
  struct numfmt_table* t = (struct numfmt_table*)malloc(sizeof(struct numfmt_table));
  if (!t)
    return NULL;
  t->xf = NULL; t->xf_count = 0; t->xf_size = 0;
  t->custom_id = NULL; t->custom_isdate = NULL;
  t->custom_count = 0; t->custom_size = 0;
  t->in_cellxfs = 0; t->oom = 0;
  return t;
}

static void numfmt_table_destroy (struct numfmt_table* t)
{
  if (!t)
    return;
  free(t->xf);
  free(t->custom_id);
  free(t->custom_isdate);
  free(t);
}

/* Is the cell carrying style index `style` formatted as a date? */
int numfmt_table_style_is_date (const struct numfmt_table* t, long style)
{
  int id;
  size_t i;
  if (!t || style < 0 || (size_t)style >= t->xf_count)
    return 0;
  id = t->xf[style];
  for (i = 0; i < t->custom_count; i++)
    if (t->custom_id[i] == id)
      return t->custom_isdate[i];
  return numfmt_builtin_is_date(id);
}

static void numfmt_expat_callback_element_start (void* callbackdata, const XML_Char* name, const XML_Char** atts)
{
  struct numfmt_table* t = (struct numfmt_table*)callbackdata;
  if (XML_Char_icmp_ins(name, X("cellXfs")) == 0) {
    t->in_cellxfs = 1;
  } else if (t->in_cellxfs && XML_Char_icmp_ins(name, X("xf")) == 0) {
    const XML_Char* a = get_expat_attr_by_name(atts, X("numFmtId"));
    XML_Char* endp = NULL;
    if (t->xf_count == t->xf_size) {
      size_t size = (t->xf_size < 16 ? 16 : t->xf_size * 2);
      int* grown;
      if (size > SIZE_MAX / sizeof(int)) { t->oom = 1; return; }
      if ((grown = (int*)realloc(t->xf, size * sizeof(int))) == NULL) { t->oom = 1; return; }
      t->xf = grown;
      t->xf_size = size;
    }
    t->xf[t->xf_count++] = (a ? (int)XML_Char_strtol(a, &endp, 10) : 0);
  } else if (XML_Char_icmp_ins(name, X("numFmt")) == 0) {
    const XML_Char* a = get_expat_attr_by_name(atts, X("numFmtId"));
    const XML_Char* c = get_expat_attr_by_name(atts, X("formatCode"));
    XML_Char* endp = NULL;
    if (t->custom_count == t->custom_size) {
      size_t size = (t->custom_size < 8 ? 8 : t->custom_size * 2);
      int* gi;
      int* gd;
      if (size > SIZE_MAX / sizeof(int)) { t->oom = 1; return; }
      if ((gi = (int*)realloc(t->custom_id, size * sizeof(int))) == NULL) { t->oom = 1; return; }
      t->custom_id = gi;
      if ((gd = (int*)realloc(t->custom_isdate, size * sizeof(int))) == NULL) { t->oom = 1; return; }
      t->custom_isdate = gd;
      t->custom_size = size;
    }
    t->custom_id[t->custom_count] = (a ? (int)XML_Char_strtol(a, &endp, 10) : 0);
    t->custom_isdate[t->custom_count] = numfmt_code_is_date(c);
    t->custom_count++;
  }
}

static void numfmt_expat_callback_element_end (void* callbackdata, const XML_Char* name)
{
  struct numfmt_table* t = (struct numfmt_table*)callbackdata;
  if (XML_Char_icmp_ins(name, X("cellXfs")) == 0)
    t->in_cellxfs = 0;
}


#define XLSXIOREAD_NO_CALLBACK          0x80

struct data_sheet_callback_data {
  XML_Parser xmlparser;
  struct sharedstringlist* sharedstrings;
  struct numfmt_table* numfmts;         //zuxlsx: destroyed by _cleanup(), as sharedstrings is
  size_t rownr;
  size_t colnr;
  size_t cols;
  size_t colsnotnull;
  XML_Char* celldata;
  size_t celldatalen;
  cell_string_type_enum cell_string_type;
  long cell_style;                      //s= attribute, index into cellXfs
  cell_string_type_enum last_cell_type; //zuxlsx: type of the cell being delivered
  long last_cell_style;                 //zuxlsx: its style index
  int zuxlsx_error;                     //zuxlsx: first XLSXIOREAD_SHEET_ERROR_* seen
  unsigned long zuxlsx_error_line;      //zuxlsx: the XML line it was seen on
  unsigned int flags;
  XML_Char* skiptag;                    //tag to skip
  size_t skiptagcount;                  //nesting level for current tag to skip
  XML_StartElementHandler skip_start;   //start handler to set after skipping
  XML_EndElementHandler skip_end;       //end handler to set after skipping
  XML_CharacterDataHandler skip_data;   //data handler to set after skipping
  xlsxioread_process_row_callback_fn sheet_row_callback;
  xlsxioread_process_cell_callback_fn sheet_cell_callback;
  void* callbackdata;
};

void data_sheet_callback_data_initialize (struct data_sheet_callback_data* data, struct sharedstringlist* sharedstrings, struct numfmt_table* numfmts, unsigned int flags, xlsxioread_process_cell_callback_fn cell_callback, xlsxioread_process_row_callback_fn row_callback, void* callbackdata)
{
  data->xmlparser = NULL;
  data->sharedstrings = sharedstrings;
  data->numfmts = numfmts;
  data->rownr = 0;
  data->colnr = 0;
  data->cols = 0;
  data->colsnotnull = 0;
  data->celldata = NULL;
  data->celldatalen = 0;
  data->cell_string_type = none;
  data->cell_style = 0;
  data->last_cell_type = none;
  data->last_cell_style = 0;
  data->zuxlsx_error = 0;
  data->zuxlsx_error_line = 0;
  data->flags = flags;
  data->skiptag = NULL;
  data->skiptagcount = 0;
  data->skip_start = NULL;
  data->skip_end = NULL;
  data->skip_data = NULL;
  data->sheet_cell_callback = cell_callback;
  data->sheet_row_callback = row_callback;
  data->callbackdata = callbackdata;
}

void data_sheet_callback_data_cleanup (struct data_sheet_callback_data* data)
{
  sharedstringlist_destroy(data->sharedstrings);
  numfmt_table_destroy(data->numfmts);
  free(data->celldata);
  free(data->skiptag);
}

//zuxlsx: keeps the first reason the worksheet could not be read in full
static void sheet_error (struct data_sheet_callback_data* data, int code)
{
  if (data->zuxlsx_error == 0) {
    data->zuxlsx_error = code;
    data->zuxlsx_error_line = (unsigned long)ZU_LINE_NUMBER(data->xmlparser);
  }
}

void data_sheet_expat_callback_skip_tag_start (void* callbackdata, const XML_Char* name, const XML_Char** atts)
{
  struct data_sheet_callback_data* data = (struct data_sheet_callback_data*)callbackdata;
  if (name && XML_Char_icmp_ins(name, data->skiptag) == 0) {
    //increment nesting level
    data->skiptagcount++;
  }
}

void data_sheet_expat_callback_skip_tag_end (void* callbackdata, const XML_Char* name)
{
  struct data_sheet_callback_data* data = (struct data_sheet_callback_data*)callbackdata;
  if (!name || XML_Char_icmp_ins(name, data->skiptag) == 0) {
    if (--data->skiptagcount == 0) {
      //restore handlers when done skipping
      XML_SetElementHandler(data->xmlparser, data->skip_start, data->skip_end);
      XML_SetCharacterDataHandler(data->xmlparser, data->skip_data);
      free(data->skiptag);
      data->skiptag = NULL;
    }
  }
}

void data_sheet_expat_callback_find_worksheet_start (void* callbackdata, const XML_Char* name, const XML_Char** atts);
void data_sheet_expat_callback_find_worksheet_end (void* callbackdata, const XML_Char* name);
void data_sheet_expat_callback_find_sheetdata_start (void* callbackdata, const XML_Char* name, const XML_Char** atts);
void data_sheet_expat_callback_find_sheetdata_end (void* callbackdata, const XML_Char* name);
void data_sheet_expat_callback_find_row_start (void* callbackdata, const XML_Char* name, const XML_Char** atts);
void data_sheet_expat_callback_find_row_end (void* callbackdata, const XML_Char* name);
void data_sheet_expat_callback_find_cell_start (void* callbackdata, const XML_Char* name, const XML_Char** atts);
void data_sheet_expat_callback_find_cell_end (void* callbackdata, const XML_Char* name);
void data_sheet_expat_callback_find_value_start (void* callbackdata, const XML_Char* name, const XML_Char** atts);
void data_sheet_expat_callback_find_value_end (void* callbackdata, const XML_Char* name);
void data_sheet_expat_callback_value_data (void* callbackdata, const XML_Char* buf, int buflen);

void data_sheet_expat_callback_find_worksheet_start (void* callbackdata, const XML_Char* name, const XML_Char** atts)
{
  struct data_sheet_callback_data* data = (struct data_sheet_callback_data*)callbackdata;
  if (XML_Char_icmp_ins(name, X("worksheet")) == 0) {
    XML_SetElementHandler(data->xmlparser, data_sheet_expat_callback_find_sheetdata_start, NULL);
  }
}

void data_sheet_expat_callback_find_worksheet_end (void* callbackdata, const XML_Char* name)
{
  struct data_sheet_callback_data* data = (struct data_sheet_callback_data*)callbackdata;
  if (XML_Char_icmp_ins(name, X("worksheet")) == 0) {
    XML_SetElementHandler(data->xmlparser, data_sheet_expat_callback_find_worksheet_start, NULL);
  }
}

void data_sheet_expat_callback_find_sheetdata_start (void* callbackdata, const XML_Char* name, const XML_Char** atts)
{
  struct data_sheet_callback_data* data = (struct data_sheet_callback_data*)callbackdata;
  if (XML_Char_icmp_ins(name, X("sheetData")) == 0) {
    XML_SetElementHandler(data->xmlparser, data_sheet_expat_callback_find_row_start, data_sheet_expat_callback_find_sheetdata_end);
  }
}

void data_sheet_expat_callback_find_sheetdata_end (void* callbackdata, const XML_Char* name)
{
  struct data_sheet_callback_data* data = (struct data_sheet_callback_data*)callbackdata;
  if (XML_Char_icmp_ins(name, X("sheetData")) == 0) {
    XML_SetElementHandler(data->xmlparser, data_sheet_expat_callback_find_sheetdata_start, data_sheet_expat_callback_find_worksheet_end);
  } else {
    data_sheet_expat_callback_find_worksheet_end(callbackdata, name);
  }
}

void data_sheet_expat_callback_find_row_start (void* callbackdata, const XML_Char* name, const XML_Char** atts)
{
  struct data_sheet_callback_data* data = (struct data_sheet_callback_data*)callbackdata;
  if (XML_Char_icmp_ins(name, X("row")) == 0) {
    const XML_Char* hidden = get_expat_attr_by_name(atts, X("hidden"));
    if (!(hidden && XML_Char_tol(hidden) != 0 && (data->flags & XLSXIOREAD_SKIP_HIDDEN_ROWS))) {
      int skippedemptyrow = (data->rownr != 0 && data->colsnotnull == 0 && (data->flags & XLSXIOREAD_SKIP_EMPTY_ROWS));
      data->rownr++;
      data->colnr = 0;
      data->colsnotnull = 0;
      XML_SetElementHandler(data->xmlparser, data_sheet_expat_callback_find_cell_start, data_sheet_expat_callback_find_row_end);
      //for non-calback method suspend here on new row
      if (data->flags & XLSXIOREAD_NO_CALLBACK) {
        if (!skippedemptyrow) {
          XML_StopParser(data->xmlparser, XML_TRUE);
        }
      }
    } else {
      //skip hidden row
      XML_SetElementHandler(data->xmlparser, NULL, data_sheet_expat_callback_find_row_end);
    }
  }
}

void data_sheet_expat_callback_find_row_end (void* callbackdata, const XML_Char* name)
{
  struct data_sheet_callback_data* data = (struct data_sheet_callback_data*)callbackdata;
  if (XML_Char_icmp_ins(name, X("row")) == 0) {
    //determine number of columns based on first row
    if ((data->flags & XLSXIOREAD_SKIP_EXTRA_CELLS) && data->rownr == 1 && data->cols == 0)
      data->cols = data->colnr;
    //add empty columns if needed
    if (!(data->flags & XLSXIOREAD_NO_CALLBACK) && data->sheet_cell_callback && !(data->flags & XLSXIOREAD_SKIP_EMPTY_CELLS)) {
      while (data->colnr < data->cols) {
        if ((*data->sheet_cell_callback)(data->rownr, data->colnr + 1, NULL, data->callbackdata)) {
          XML_StopParser(data->xmlparser, XML_FALSE);
          return;
        }
        data->colnr++;
      }
    }
    free(data->celldata);
    data->celldata = NULL;
    XML_SetElementHandler(data->xmlparser, data_sheet_expat_callback_find_row_start, data_sheet_expat_callback_find_sheetdata_end);
    //process end of row
    if (!(data->flags & XLSXIOREAD_NO_CALLBACK)) {
      if (data->sheet_row_callback && !(data->colsnotnull == 0 && (data->flags & XLSXIOREAD_SKIP_EMPTY_ROWS))) {
        if ((*data->sheet_row_callback)(data->rownr, data->colnr, data->callbackdata)) {
          XML_StopParser(data->xmlparser, XML_FALSE);
          return;
        }
      }
    } else {
      //for non-calback method suspend here on end of row
      if (!(data->colsnotnull == 0 && (data->flags & XLSXIOREAD_SKIP_EMPTY_ROWS)))
        XML_StopParser(data->xmlparser, XML_TRUE);
    }
  } else {
    data_sheet_expat_callback_find_sheetdata_end(callbackdata, name);
  }
}

void data_sheet_expat_callback_find_cell_start (void* callbackdata, const XML_Char* name, const XML_Char** atts)
{
  struct data_sheet_callback_data* data = (struct data_sheet_callback_data*)callbackdata;
  if (XML_Char_icmp_ins(name, X("c")) == 0) {
    const XML_Char* t = get_expat_attr_by_name(atts, X("r"));
    size_t cellcolnr = get_col_nr(t);
    //zuxlsx: refuse a reference past XFD1048576 before padding up to it
    if (cellcolnr > XLSXIO_MAX_COLS || get_row_nr(t) > XLSXIO_MAX_ROWS) {
      sheet_error(data, XLSXIOREAD_SHEET_ERROR_RANGE);
      XML_StopParser(data->xmlparser, XML_FALSE);
      return;
    }
    //insert empty rows if needed
    if (data->colnr == 0) {
      size_t cellrownr = get_row_nr(t);
      if (cellrownr) {
        if (!(data->flags & XLSXIOREAD_SKIP_EMPTY_ROWS) && !(data->flags & XLSXIOREAD_NO_CALLBACK)) {
          while (data->rownr < cellrownr) {
            //insert empty columns
            if (!(data->flags & XLSXIOREAD_SKIP_EMPTY_CELLS) && data->sheet_cell_callback) {
              while (data->colnr < data->cols) {
                if ((*data->sheet_cell_callback)(data->rownr, data->colnr + 1, NULL, data->callbackdata)) {
                  XML_StopParser(data->xmlparser, XML_FALSE);
                  return;
                }
                data->colnr++;
              }
            }
            //finish empty row
            if (data->sheet_row_callback) {
              if ((*data->sheet_row_callback)(data->rownr, data->cols, data->callbackdata)) {
                XML_StopParser(data->xmlparser, XML_FALSE);
                return;
              }
            }
            data->rownr++;
            data->colnr = 0;
          }
        } else {
          data->rownr = cellrownr;
        }
      }
    }
    //insert empty columns if needed
    if (cellcolnr) {
      cellcolnr--;
      if ((data->flags & XLSXIOREAD_SKIP_EMPTY_CELLS) || data->colnr == 0 || (data->flags & XLSXIOREAD_NO_CALLBACK)) {
        data->colnr = cellcolnr;
      } else {
        size_t cellmax = cellcolnr;
        if ((data->flags & XLSXIOREAD_SKIP_EXTRA_CELLS) && data->cols > 0 && cellmax > data->cols)
          cellmax = data->cols;
        while (data->colnr < cellmax) {
          if (data->colnr > 0 && data->sheet_cell_callback) {
            if ((*data->sheet_cell_callback)(data->rownr, data->colnr + 1, NULL, data->callbackdata)) {
              XML_StopParser(data->xmlparser, XML_FALSE);
              return;
            }
          }
          data->colnr++;
        }
      }
    }
    //determine value type
    //zuxlsx: read the whole t= vocabulary rather than only testing for
    //"s". Everything else used to fall through to value_string, which left
    //a boolean or an error indistinguishable from a number downstream.
    if ((t = get_expat_attr_by_name(atts, X("t"))) == NULL)
      data->cell_string_type = value_string;
    else if (XML_Char_icmp(t, X("s")) == 0)
      data->cell_string_type = shared_string;
    else if (XML_Char_icmp(t, X("b")) == 0)
      data->cell_string_type = boolean_string;
    else if (XML_Char_icmp(t, X("e")) == 0)
      data->cell_string_type = error_string;
    else if (XML_Char_icmp(t, X("str")) == 0)
      data->cell_string_type = formula_string;
    else if (XML_Char_icmp(t, X("d")) == 0)
      data->cell_string_type = date_string;
    else if (XML_Char_icmp(t, X("inlineStr")) == 0)
      data->cell_string_type = inline_string;
    else
      data->cell_string_type = value_string;
    //zuxlsx: the style index selects the number format, which is the only
    //thing distinguishing a date from a plain number in OOXML.
    {
      const XML_Char* sattr = get_expat_attr_by_name(atts, X("s"));
      XML_Char* sendp = NULL;
      data->cell_style = (sattr ? XML_Char_strtol(sattr, &sendp, 10) : 0);
      if (data->cell_style < 0)
        data->cell_style = 0;
    }
    //prepare empty value data
    free(data->celldata);
    data->celldata = NULL;
    data->celldatalen = 0;
    XML_SetElementHandler(data->xmlparser, data_sheet_expat_callback_find_value_start, data_sheet_expat_callback_find_cell_end);
  }
}

void data_sheet_expat_callback_find_cell_end (void* callbackdata, const XML_Char* name)
{
  struct data_sheet_callback_data* data = (struct data_sheet_callback_data*)callbackdata;
  if (XML_Char_icmp_ins(name, X("c")) == 0) {
    //determine value
    if (data->celldata) {
      data->celldata[data->celldatalen] = 0;
      if (data->cell_string_type == shared_string) {
        //get shared string
        XML_Char* p = NULL;
        long num = XML_Char_strtol(data->celldata, &p, 10);
        const XML_Char* s = NULL;
        //zuxlsx: an index that is not a number, is negative or is past the
        //table is a malformed worksheet, not a blank cell. Whitespace around
        //it is allowed, as XML Schema allows it around an integer: some
        //writers emit <v>2 </v>, which used to read as the text "2 ".
        if (p)
          while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
            p++;
        //An entry may itself be NULL: that is an empty <si/>, a blank cell,
        //so it is the table's size that says whether the index resolves.
        if (!((!p || (p != data->celldata && *p == 0)) && num >= 0 &&
              (size_t)num < sharedstringlist_size(data->sharedstrings))) {
          sheet_error(data, XLSXIOREAD_SHEET_ERROR_SHAREDSTRING);
          XML_StopParser(data->xmlparser, XML_FALSE);
          return;
        }
        s = sharedstringlist_get(data->sharedstrings, (size_t)num);
        free(data->celldata);
        data->celldata = (s ? XML_Char_dup(s) : NULL);
      } else if (data->cell_string_type == none) {
        //unknown value type
        free(data->celldata);
        data->celldata = NULL;
      }
    }
    //zuxlsx: the reset below runs before the value is handed to the caller,
    //so the type and style have to be kept aside to stay reachable.
    data->last_cell_type = data->cell_string_type;
    data->last_cell_style = data->cell_style;
    //reset data
    data->colnr++;
    data->cell_string_type = none;
    data->cell_style = 0;
    data->celldatalen = 0;
    XML_SetElementHandler(data->xmlparser, data_sheet_expat_callback_find_cell_start, data_sheet_expat_callback_find_row_end);
    XML_SetCharacterDataHandler(data->xmlparser, NULL);
    //process data if needed
    if (data->celldata || !((data->flags & XLSXIOREAD_SKIP_EMPTY_CELLS) || ((data->flags & XLSXIOREAD_SKIP_EMPTY_ROWS) && data->colsnotnull == 0))) {
      if (!((data->flags & XLSXIOREAD_SKIP_EXTRA_CELLS) && data->cols > 0 && data->colnr > data->cols)) {
        //process data
        if (!(data->flags & XLSXIOREAD_NO_CALLBACK)) {
          if (data->sheet_cell_callback) {
            //insert empty columns if needed in case of empty row detection
            /////if ((data->flags & XLSXIOREAD_SKIP_EMPTY_ROWS) && !(data->flags & XLSXIOREAD_SKIP_EMPTY_CELLS) && data->colsnotnull == 0 && data->colnr > 1) {
            if (!(data->flags & XLSXIOREAD_SKIP_EMPTY_CELLS) && data->colsnotnull == 0 && data->colnr > 1) {
              size_t col;
              for (col = 1; col < data->colnr; col++) {
                if ((*data->sheet_cell_callback)(data->rownr, col, NULL, data->callbackdata)) {
                  XML_StopParser(data->xmlparser, XML_FALSE);
                  return;
                }
              }
            }
            //process current column data
            if ((*data->sheet_cell_callback)(data->rownr, data->colnr, data->celldata, data->callbackdata)) {
              XML_StopParser(data->xmlparser, XML_FALSE);
              return;
            }
            data->colsnotnull++;
          }
        } else {
          //for non-calback method suspend here with cell data (don't return NULL as that is used to indicate end of row)
          if (!data->celldata)
            data->celldata = XML_Char_dup(X(""));
          XML_StopParser(data->xmlparser, XML_TRUE);
          data->colsnotnull++;
        }
      }
    }
  } else {
    data_sheet_expat_callback_find_row_end(callbackdata, name);
  }
}

void data_sheet_expat_callback_find_value_start (void* callbackdata, const XML_Char* name, const XML_Char** atts)
{
  struct data_sheet_callback_data* data = (struct data_sheet_callback_data*)callbackdata;
  if (XML_Char_icmp_ins(name, X("v")) == 0 || XML_Char_icmp_ins(name, X("t")) == 0) {
    XML_SetElementHandler(data->xmlparser, NULL, data_sheet_expat_callback_find_value_end);
    XML_SetCharacterDataHandler(data->xmlparser, data_sheet_expat_callback_value_data);
  } else if (XML_Char_icmp_ins(name, X("is")) == 0) {
    data->cell_string_type = inline_string;
  } else if (XML_Char_icmp_ins(name, X("rPh")) == 0) {
    data->skiptag = XML_Char_dup(name);
    data->skiptagcount = 1;
    data->skip_start = data_sheet_expat_callback_find_value_start;
    data->skip_end = data_sheet_expat_callback_find_cell_end;
    data->skip_data = NULL;
    XML_SetElementHandler(data->xmlparser, data_sheet_expat_callback_skip_tag_start, data_sheet_expat_callback_skip_tag_end);
    XML_SetCharacterDataHandler(data->xmlparser, NULL);
  }
}

void data_sheet_expat_callback_find_value_end (void* callbackdata, const XML_Char* name)
{
  struct data_sheet_callback_data* data = (struct data_sheet_callback_data*)callbackdata;
  if (XML_Char_icmp_ins(name, X("v")) == 0 || XML_Char_icmp_ins(name, X("t")) == 0) {
    XML_SetElementHandler(data->xmlparser, data_sheet_expat_callback_find_value_start, data_sheet_expat_callback_find_cell_end);
    XML_SetCharacterDataHandler(data->xmlparser, NULL);
  } else if (XML_Char_icmp_ins(name, X("is")) == 0) {
    data->cell_string_type = none;
  } else {
    data_sheet_expat_callback_find_row_end(callbackdata, name);
  }
}

void data_sheet_expat_callback_value_data (void* callbackdata, const XML_Char* buf, int buflen)
{
  struct data_sheet_callback_data* data = (struct data_sheet_callback_data*)callbackdata;
  if (data->cell_string_type != none) {
    if ((data->celldata = XML_Char_realloc(data->celldata, data->celldatalen + buflen + 1)) == NULL) {
      //memory allocation error
      data->celldatalen = 0;
    } else {
      //add new data to value buffer
      XML_Char_poscpy(data->celldata, data->celldatalen, buf, buflen);
      data->celldatalen += buflen;
    }
  }
}

////////////////////////////////////////////////////////////////////////

struct xlsxio_read_sheet_struct {
  xlsxioreader handle;
  ZIPFILEENTRYTYPE* zipfile;
  struct data_sheet_callback_data processcallbackdata;
  size_t lastrownr;
  size_t paddingrow;
  size_t lastcolnr;
  size_t paddingcol;
  int date1904;                         //zuxlsx: copied from the workbook
  int part_error;                       //zuxlsx: 1 XML, 2 ZIP, in a part read first
  unsigned long part_error_line;
  char part_error_name[128];
};

//zuxlsx: resumes the worksheet parser and keeps its first genuine error,
//which Expat would lose: the next XML_ResumeParser() overwrites the code
static enum XML_Status sheet_resume (xlsxioreadersheet sheethandle)
{
  enum XML_Status status = expat_process_zip_file_resume(sheethandle->zipfile, sheethandle->processcallbackdata.xmlparser);
  if (status == XML_STATUS_ERROR) {
    enum XML_Error code = XML_GetErrorCode(sheethandle->processcallbackdata.xmlparser);
    if ((code != XML_ERROR_ABORTED && code != XML_ERROR_FINISHED && code != XML_ERROR_NOT_SUSPENDED) || zu_resume_refused)
      sheet_error(&sheethandle->processcallbackdata, XLSXIOREAD_SHEET_ERROR_XML);
  }
  return status;
}

/* zuxlsx: once xlsxioread_sheet_next_row() has returned 0, says whether the
   worksheet ended because it was read in full or because something was wrong
   with it. Under USE_MINIZ it also closes the archive member, which is where
   miniz checks the uncompressed size and the CRC-32. */
DLL_EXPORT_XLSXIO int xlsxioread_sheet_finish (xlsxioreadersheet sheethandle, unsigned long* line)
{
  int result;
  if (line)
    *line = 0;
  if (!sheethandle)
    return XLSXIOREAD_SHEET_ERROR_XML;
  //a damaged part read before the worksheet is the first thing wrong
  if (sheethandle->part_error) {
    if (line)
      *line = sheethandle->part_error_line;
    return (sheethandle->part_error == 1 ? XLSXIOREAD_SHEET_ERROR_PART_XML : XLSXIOREAD_SHEET_ERROR_PART_ZIP);
  }
  //No part was opened: a chartsheet or dialogsheet, which the workbook lists
  //among its sheets but which has no worksheet part, or a relationship that
  //leads nowhere. Both read as no rows, as they always have.
  if (!sheethandle->zipfile)
    return XLSXIOREAD_SHEET_ERROR_NONE;
  result = sheethandle->processcallbackdata.zuxlsx_error;
  if (line)
    *line = sheethandle->processcallbackdata.zuxlsx_error_line;
#if defined(USE_ZUARCHIVE)
  if (sheethandle->zipfile) {
    if (!zu_member_free(sheethandle->zipfile) && result == XLSXIOREAD_SHEET_ERROR_NONE)
      result = XLSXIOREAD_SHEET_ERROR_ZIP;
    sheethandle->zipfile = NULL;
  }
#elif defined(USE_MINIZ)
  if (sheethandle->zipfile) {
    if (!mz_zip_reader_extract_iter_free(sheethandle->zipfile) && result == XLSXIOREAD_SHEET_ERROR_NONE)
      result = XLSXIOREAD_SHEET_ERROR_ZIP;
    sheethandle->zipfile = NULL;
  }
#endif
  return result;
}

/* zuxlsx: the part that XLSXIOREAD_SHEET_ERROR_PART_* is about, as the
   workbook's relationships name it, or "" */
DLL_EXPORT_XLSXIO const char* xlsxioread_sheet_error_part (xlsxioreadersheet sheethandle)
{
  return (sheethandle ? sheethandle->part_error_name : "");
}

DLL_EXPORT_XLSXIO size_t xlsxioread_sheet_last_row_index (xlsxioreadersheet sheethandle)
{
  return sheethandle->lastrownr;
}

DLL_EXPORT_XLSXIO size_t xlsxioread_sheet_last_column_index (xlsxioreadersheet sheethandle)
{
  return sheethandle->lastcolnr;
}

DLL_EXPORT_XLSXIO unsigned int xlsxioread_sheet_flags (xlsxioreadersheet sheethandle)
{
  return sheethandle->processcallbackdata.flags;
}

DLL_EXPORT_XLSXIO int xlsxioread_process (xlsxioreader handle, const XLSXIOCHAR* sheetname, unsigned int flags, xlsxioread_process_cell_callback_fn cell_callback, xlsxioread_process_row_callback_fn row_callback, void* callbackdata)
{
  int result = 0;
  //determine sheet file name
  struct main_sheet_get_rels_callback_data getrelscallbackdata = {
    .sheetname = sheetname,
    .basepath = NULL,
    .sheetrelid = NULL,
    .sheetfile = NULL,
    .sharedstringsfile = NULL,
    .stylesfile = NULL,
    .date1904 = 0
  };
  iterate_files_by_contenttype(handle->zip, xlsx_content_type, main_sheet_get_sheetfile_callback, &getrelscallbackdata, NULL);
  if (!getrelscallbackdata.sheetrelid)
    iterate_files_by_contenttype(handle->zip, xlsm_content_type, main_sheet_get_sheetfile_callback, &getrelscallbackdata, NULL);
  if (!getrelscallbackdata.sheetrelid)
    iterate_files_by_contenttype(handle->zip, xltx_content_type, main_sheet_get_sheetfile_callback, &getrelscallbackdata, NULL);
  if (!getrelscallbackdata.sheetrelid)
    iterate_files_by_contenttype(handle->zip, xltm_content_type, main_sheet_get_sheetfile_callback, &getrelscallbackdata, NULL);

  //zuxlsx: a shared-string table or styles part that is damaged used to load
  //as far as the damage, silently; the first such failure is kept here and
  //handed to the worksheet, whose read then reports it
  int part_error = 0;
  unsigned long part_error_line = 0;
  const XML_Char* part_error_name = NULL;

  //process shared strings
  struct sharedstringlist* sharedstrings = NULL;
  if (getrelscallbackdata.sharedstringsfile && getrelscallbackdata.sharedstringsfile[0]) {
    int rc;
    sharedstrings = sharedstringlist_create();
    struct shared_strings_callback_data sharedstringsdata;
    shared_strings_callback_data_initialize(&sharedstringsdata, sharedstrings);
    rc = expat_process_zip_file_checked(handle->zip, getrelscallbackdata.sharedstringsfile, shared_strings_callback_find_sharedstringtable_start, NULL, NULL, &sharedstringsdata, &sharedstringsdata.xmlparser, &part_error_line);
    if (rc > 0) {
      part_error = rc;
      part_error_name = getrelscallbackdata.sharedstringsfile;
    }
    if (rc != 0) {
      //no shared strings found
      sharedstringlist_destroy(sharedstrings);
      sharedstrings = NULL;
    }
    shared_strings_callback_data_cleanup(&sharedstringsdata);
  }

  //zuxlsx: process number formats. Upstream located xl/styles.xml and then
  //freed the name without opening it, so a date was indistinguishable from
  //the number it is stored as.
  struct numfmt_table* numfmts = NULL;
  if (getrelscallbackdata.stylesfile && getrelscallbackdata.stylesfile[0]) {
    if ((numfmts = numfmt_table_create()) != NULL) {
      //NULL for the parser out-param: expat_process_zip_file() frees the
      //parser itself unless it returns early on XML_STATUS_SUSPENDED, which
      //only the worksheet walk asks for. Taking it back here double-frees it.
      unsigned long line = 0;
      int rc = expat_process_zip_file_checked(handle->zip, getrelscallbackdata.stylesfile, numfmt_expat_callback_element_start, numfmt_expat_callback_element_end, NULL, numfmts, NULL, &line);
      if (rc > 0 && part_error == 0) {
        part_error = rc;
        part_error_line = line;
        part_error_name = getrelscallbackdata.stylesfile;
      }
      if (rc != 0 || numfmts->oom) {
        //styles are optional; a workbook without them simply has no dates
        numfmt_table_destroy(numfmts);
        numfmts = NULL;
      }
    }
  }

  //process sheet
  if (!(flags & XLSXIOREAD_NO_CALLBACK)) {
    //use callback mechanism
    struct data_sheet_callback_data processcallbackdata;
    data_sheet_callback_data_initialize(&processcallbackdata, sharedstrings, numfmts, flags, cell_callback, row_callback, callbackdata);
    expat_process_zip_file(handle->zip, getrelscallbackdata.sheetfile, data_sheet_expat_callback_find_worksheet_start, NULL, NULL, &processcallbackdata, &processcallbackdata.xmlparser);
    data_sheet_callback_data_cleanup(&processcallbackdata);
  } else {
    //use simplified interface by suspending the XML parser when data is found
    xlsxioreadersheet sheethandle = (xlsxioreadersheet)callbackdata;
    sheethandle->date1904 = getrelscallbackdata.date1904;
    if (part_error) {
      size_t n = strlen(part_error_name);
      if (n >= sizeof(sheethandle->part_error_name))
        n = sizeof(sheethandle->part_error_name) - 1;
      memcpy(sheethandle->part_error_name, part_error_name, n);
      sheethandle->part_error_name[n] = 0;
      sheethandle->part_error = part_error;
      sheethandle->part_error_line = part_error_line;
    }
    data_sheet_callback_data_initialize(&sheethandle->processcallbackdata, sharedstrings, numfmts, flags, NULL, NULL, sheethandle);
    if ((sheethandle->zipfile = XML_Char_openzip(sheethandle->handle->zip, getrelscallbackdata.sheetfile, 0)) == NULL) {
      result = 1;
    }
    if ((sheethandle->processcallbackdata.xmlparser = expat_process_zip_file_suspendable(sheethandle->zipfile, data_sheet_expat_callback_find_worksheet_start, NULL, NULL, &sheethandle->processcallbackdata)) == NULL) {
      result = 2;
    }
  }

  //clean up
  free(getrelscallbackdata.basepath);
  free(getrelscallbackdata.sheetrelid);
  free(getrelscallbackdata.sheetfile);
  free(getrelscallbackdata.sharedstringsfile);
  free(getrelscallbackdata.stylesfile);
  return result;
}

////////////////////////////////////////////////////////////////////////

struct xlsxio_read_sheetlist_struct {
  xlsxioreader handle;
  ZIPFILEENTRYTYPE* zipfile;
  struct main_sheet_list_callback_data sheetcallbackdata;
  XML_Parser xmlparser;
  XML_Char* nextsheetname;
};

int xlsxioread_list_sheets_resumable_callback (const XLSXIOCHAR* name, void* callbackdata)
{
  //struct main_sheet_list_callback_data* data = (struct main_sheet_list_callback_data*)callbackdata;
  xlsxioreadersheetlist data = (xlsxioreadersheetlist)callbackdata;
  data->nextsheetname = XML_Char_dup(name);
  XML_StopParser(data->xmlparser, XML_TRUE);
  return 0;
}

void xlsxioread_find_main_sheet_file_callback (ZIPFILETYPE* zip, const XML_Char* filename, const XML_Char* contenttype, void* callbackdata)
{
  XML_Char** data = (XML_Char**)callbackdata;
  *data = XML_Char_dup(filename);
}

DLL_EXPORT_XLSXIO xlsxioreadersheetlist xlsxioread_sheetlist_open (xlsxioreader handle)
{
  //determine main sheet name
  XML_Char* mainsheetfile = NULL;
  iterate_files_by_contenttype(handle->zip, xlsx_content_type, xlsxioread_find_main_sheet_file_callback, &mainsheetfile, NULL);
  if (!mainsheetfile)
    iterate_files_by_contenttype(handle->zip, xlsm_content_type, xlsxioread_find_main_sheet_file_callback, &mainsheetfile, NULL);
  if (!mainsheetfile)
    iterate_files_by_contenttype(handle->zip, xltx_content_type, xlsxioread_find_main_sheet_file_callback, &mainsheetfile, NULL);
  if (!mainsheetfile)
    iterate_files_by_contenttype(handle->zip, xltm_content_type, xlsxioread_find_main_sheet_file_callback, &mainsheetfile, NULL);
  if (!mainsheetfile)
    return NULL;
  //process contents of main sheet
  xlsxioreadersheetlist result;
  if ((result = (xlsxioreadersheetlist)malloc(sizeof(struct xlsxio_read_sheetlist_struct))) == NULL)
    return NULL;
  result->handle = handle;
  result->sheetcallbackdata.xmlparser = NULL;
  result->sheetcallbackdata.callback = xlsxioread_list_sheets_resumable_callback;
  result->sheetcallbackdata.callbackdata = result;
  result->xmlparser = NULL;
  result->nextsheetname = NULL;
  if ((result->zipfile = XML_Char_openzip(handle->zip, mainsheetfile, 0)) != NULL) {
    result->xmlparser = expat_process_zip_file_suspendable(result->zipfile, main_sheet_list_expat_callback_element_start, NULL, NULL, &result->sheetcallbackdata);
  }
  //clean up
  free(mainsheetfile);
  return result;
}

DLL_EXPORT_XLSXIO void xlsxioread_sheetlist_close (xlsxioreadersheetlist sheetlisthandle)
{
  if (!sheetlisthandle)
    return;
  if (sheetlisthandle->xmlparser)
    XML_ParserFree(sheetlisthandle->xmlparser);
  if (sheetlisthandle->zipfile)
#if defined(USE_ZUARCHIVE)
    zu_member_free(sheetlisthandle->zipfile);
#elif defined(USE_MINIZ)
    mz_zip_reader_extract_iter_free(sheetlisthandle->zipfile);
#elif defined(USE_MINIZIP)
    unzCloseCurrentFile(sheetlisthandle->zipfile);
#else
    zip_fclose(sheetlisthandle->zipfile);
#endif
  free(sheetlisthandle->nextsheetname);
  free(sheetlisthandle);

}

DLL_EXPORT_XLSXIO const XLSXIOCHAR* xlsxioread_sheetlist_next (xlsxioreadersheetlist sheetlisthandle)
{
  if (!sheetlisthandle->zipfile || !sheetlisthandle->xmlparser)
    return NULL;
  free(sheetlisthandle->nextsheetname);
  sheetlisthandle->nextsheetname = NULL;
  enum XML_Status status;
  if ((status = expat_process_zip_file_resume(sheetlisthandle->zipfile, sheetlisthandle->xmlparser)) != XML_STATUS_SUSPENDED) {
    return NULL;
  }
  return sheetlisthandle->nextsheetname;
}

////////////////////////////////////////////////////////////////////////

DLL_EXPORT_XLSXIO xlsxioreadersheet xlsxioread_sheet_open (xlsxioreader handle, const XLSXIOCHAR* sheetname, unsigned int flags)
{
  xlsxioreadersheet result;
  if ((result = (xlsxioreadersheet)malloc(sizeof(struct xlsxio_read_sheet_struct))) == NULL)
    return NULL;
  result->handle = handle;
  result->zipfile = NULL;
  result->lastrownr = 0;
  result->paddingrow = 0;
  result->lastcolnr = 0;
  result->paddingcol = 0;
  result->date1904 = 0;
  result->part_error = 0;
  result->part_error_line = 0;
  result->part_error_name[0] = 0;
  xlsxioread_process(handle, sheetname, flags | XLSXIOREAD_NO_CALLBACK, NULL, NULL, result);  /* Note: currently broken when not using XLSXIOREAD_NO_CALLBACK flag */
  return result;
}

/* zuxlsx: the OOXML type and date-ness of the cell most recently returned by
   xlsxioread_sheet_next_cell(). Both describe that cell only, and are reset
   when the next one is read. */
DLL_EXPORT_XLSXIO int xlsxioread_sheet_last_cell_type (xlsxioreadersheet sheethandle)
{
  if (!sheethandle)
    return XLSXIOREAD_CELLTYPE_NONE;
  switch (sheethandle->processcallbackdata.last_cell_type) {
    case value_string:   return XLSXIOREAD_CELLTYPE_NUMBER;
    case inline_string:  return XLSXIOREAD_CELLTYPE_STRING;
    case shared_string:  return XLSXIOREAD_CELLTYPE_STRING;
    case boolean_string: return XLSXIOREAD_CELLTYPE_BOOLEAN;
    case error_string:   return XLSXIOREAD_CELLTYPE_ERROR;
    case formula_string: return XLSXIOREAD_CELLTYPE_STRING;
    case date_string:    return XLSXIOREAD_CELLTYPE_DATE;
    default:             return XLSXIOREAD_CELLTYPE_NONE;
  }
}

DLL_EXPORT_XLSXIO int xlsxioread_sheet_last_cell_is_date (xlsxioreadersheet sheethandle)
{
  if (!sheethandle)
    return 0;
  if (sheethandle->processcallbackdata.last_cell_type == date_string)
    return 1;
  //an ISO date carries t="d"; everything else is a number plus a format
  if (sheethandle->processcallbackdata.last_cell_type != value_string)
    return 0;
  return numfmt_table_style_is_date(sheethandle->processcallbackdata.numfmts,
                                    sheethandle->processcallbackdata.last_cell_style);
}


/* zuxlsx: the workbook's date epoch. Nonzero means the 1904 system, in which
   a date serial counts from 1904-01-01 rather than 1899-12-30. */
DLL_EXPORT_XLSXIO int xlsxioread_sheet_date1904 (xlsxioreadersheet sheethandle)
{
  return (sheethandle ? sheethandle->date1904 : 0);
}

DLL_EXPORT_XLSXIO void xlsxioread_sheet_close (xlsxioreadersheet sheethandle)
{
  if (!sheethandle)
    return;
  if (sheethandle->processcallbackdata.xmlparser)
    XML_ParserFree(sheethandle->processcallbackdata.xmlparser);
  data_sheet_callback_data_cleanup(&sheethandle->processcallbackdata);
  if (sheethandle->zipfile)
#if defined(USE_ZUARCHIVE)
    zu_member_free(sheethandle->zipfile);
#elif defined(USE_MINIZ)
    mz_zip_reader_extract_iter_free(sheethandle->zipfile);
#elif defined(USE_MINIZIP)
    unzCloseCurrentFile(sheethandle->zipfile);
#else
    zip_fclose(sheethandle->zipfile);
#endif
  free(sheethandle);
}

DLL_EXPORT_XLSXIO int xlsxioread_sheet_next_row (xlsxioreadersheet sheethandle)
{
  enum XML_Status status;
  if (!sheethandle) {
    return 0;
  }
  sheethandle->lastcolnr = 0;
  //when padding rows don't retrieve new data
  if (sheethandle->paddingrow) {
    if (sheethandle->paddingrow < sheethandle->processcallbackdata.rownr) {
      return 3;
    } else {
      sheethandle->paddingrow = 0;
      return 2;
    }
  }
  sheethandle->paddingcol = 0;
  //go to beginning of next row
  while ((status = sheet_resume(sheethandle)) == XML_STATUS_SUSPENDED && sheethandle->processcallbackdata.colnr != 0) {
  }
  return (status == XML_STATUS_SUSPENDED ? 1 : 0);
}

DLL_EXPORT_XLSXIO XLSXIOCHAR* xlsxioread_sheet_next_cell (xlsxioreadersheet sheethandle)
{
  XML_Char* result;
  if (!sheethandle)
    return NULL;
  //if (!(sheethandle->processcallbackdata.flags & XLSXIOREAD_SKIP_EMPTY_CELLS) && sheethandle->paddingcol) {
  if ((!(sheethandle->processcallbackdata.flags & XLSXIOREAD_SKIP_EMPTY_CELLS) && sheethandle->paddingcol) || (!(sheethandle->processcallbackdata.flags & XLSXIOREAD_SKIP_EMPTY_ROWS) && sheethandle->paddingrow)) {
    if ((/*sheethandle->processcallbackdata.cols > 0 &&*/ sheethandle->paddingcol > sheethandle->processcallbackdata.cols) || (sheethandle->processcallbackdata.flags & XLSXIOREAD_SKIP_EMPTY_CELLS)) {
      //last empty column added, finish row
      sheethandle->paddingcol = 0;
      //when padding rows prepare for the next one
      if (sheethandle->paddingrow) {
        sheethandle->lastrownr++;
        sheethandle->paddingrow++;
        if (sheethandle->paddingrow + 1 < sheethandle->processcallbackdata.rownr) {
          sheethandle->paddingcol = 1;
        }
      }
      return NULL;
    } else if ((sheethandle->processcallbackdata.flags & XLSXIOREAD_SKIP_EXTRA_CELLS) && sheethandle->processcallbackdata.cols > 0 && sheethandle->lastcolnr >= sheethandle->processcallbackdata.cols) {
      //end of line when out of bounds
      return NULL;
    } else {
      //add another empty column
      sheethandle->paddingcol++;
      sheethandle->lastcolnr++;
      return XML_Char_dup(X(""));
    }
  } else if ((sheethandle->processcallbackdata.flags & XLSXIOREAD_SKIP_EXTRA_CELLS) && sheethandle->processcallbackdata.cols > 0 && sheethandle->lastcolnr >= sheethandle->processcallbackdata.cols) {
    //end of line when out of bounds
    return NULL;
  }
  //get value
  if (!sheethandle->processcallbackdata.celldata)
    if (sheet_resume(sheethandle) != XML_STATUS_SUSPENDED) {
      //zuxlsx: a parse that stops inside a cell leaves its text gathered so
      //far here; it was set to NULL without being freed
      free(sheethandle->processcallbackdata.celldata);
      sheethandle->processcallbackdata.celldata = NULL;
    }
  //insert empty rows if needed
  if (!(sheethandle->processcallbackdata.flags & XLSXIOREAD_SKIP_EMPTY_ROWS) && sheethandle->lastrownr + 1 < sheethandle->processcallbackdata.rownr) {
    sheethandle->paddingrow = sheethandle->lastrownr + 1;
    sheethandle->paddingcol = sheethandle->processcallbackdata.colnr*0 + 1;
    return xlsxioread_sheet_next_cell(sheethandle);
  }
  //insert empty column before if needed
  if (!(sheethandle->processcallbackdata.flags & XLSXIOREAD_SKIP_EMPTY_CELLS)) {
    if (sheethandle->lastcolnr + 1 < sheethandle->processcallbackdata.colnr) {
      if (0) {
      //if ((sheethandle->processcallbackdata.flags & XLSXIOREAD_SKIP_EXTRA_CELLS) && sheethandle->processcallbackdata.cols > 0 && sheethandle->lastcolnr >= sheethandle->processcallbackdata.cols) {
        //end of line when out of bounds
        return NULL;
      } else {
        sheethandle->lastcolnr++;
        return XML_Char_dup(X(""));
      }
    }
  }
  result = sheethandle->processcallbackdata.celldata;
  sheethandle->processcallbackdata.celldata = NULL;
  //end of row
  if (!result) {
    sheethandle->lastrownr = sheethandle->processcallbackdata.rownr;
    //insert empty column at end of row if needed
    if (!(sheethandle->processcallbackdata.flags & XLSXIOREAD_SKIP_EMPTY_CELLS) && sheethandle->processcallbackdata.colnr < sheethandle->processcallbackdata.cols) {
      sheethandle->paddingcol = sheethandle->lastcolnr + 1;
      return xlsxioread_sheet_next_cell(sheethandle);
    }
  }
  sheethandle->lastcolnr = sheethandle->processcallbackdata.colnr;
  return result;
}

DLL_EXPORT_XLSXIO int xlsxioread_sheet_next_cell_string (xlsxioreadersheet sheethandle, XLSXIOCHAR** pvalue)
{
  XML_Char* result;
  if (!sheethandle)
    return -1;
  if ((result = xlsxioread_sheet_next_cell(sheethandle)) == NULL)
    return 0;
  if (pvalue)
    *pvalue = result;
  return 1;
}

DLL_EXPORT_XLSXIO int xlsxioread_sheet_next_cell_int (xlsxioreadersheet sheethandle, int64_t* pvalue)
{
  XML_Char* result;
  if ((result = xlsxioread_sheet_next_cell(sheethandle)) == NULL)
    return 0;
  //zuxlsx: not sscanf(), whose 64-bit format on Windows is not ISO C; like
  //%i, base 0 also reads hexadecimal and octal, and no number gives 0
  if (pvalue)
    *pvalue = (int64_t)XML_Char_strtoimax(result, NULL, 0);
  free(result);
  return 1;
}

DLL_EXPORT_XLSXIO int xlsxioread_sheet_next_cell_float (xlsxioreadersheet sheethandle, double* pvalue)
{
  XML_Char* result;
  if ((result = xlsxioread_sheet_next_cell(sheethandle)) == NULL)
    return 0;
  if (pvalue)
    *pvalue = XML_Char_tod(result);
  free(result);
  return 1;
}

DLL_EXPORT_XLSXIO int xlsxioread_sheet_next_cell_datetime (xlsxioreadersheet sheethandle, time_t* pvalue)
{
  XML_Char* result;
  if ((result = xlsxioread_sheet_next_cell(sheethandle)) == NULL)
    return 0;
  if (pvalue) {
    double value = XML_Char_tod(result);
    if (value != 0) {
      value = (value - 25569) * 86400;  //conversion from Excel to Unix timestamp
    }
    *pvalue = (time_t)value;
  }
  free(result);
  return 1;
}

DLL_EXPORT_XLSXIO void xlsxioread_free (XLSXIOCHAR* data)
{
  free(data);
}
