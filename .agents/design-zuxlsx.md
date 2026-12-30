# zuxlsx Design

## 1. Purpose

`zuxlsx` is a lightweight R package for reading `.xlsx` workbooks using a small C stack:

- **xlsxio** for XLSX / OOXML workbook and worksheet logic
- **zuxml** for XML parsing, backed by vendored **Expat**
- **zukomp** for ZIP and DEFLATE support, backed by vendored **miniz**

The package is intended to remain small, predictable, dependency-light, and suitable for streaming cell and row reads.

The key design constraint is:

> `zuxlsx` uses `zuxml` and `zukomp` through `LinkingTo` only.

There is no R-level `Imports:` dependency on either package and no use of `R_GetCCallable()` for the core parser/compression path.

---

## 2. High-level architecture

```text
                         zuxlsx
                           |
                    XLSX / OOXML layer
                         xlsxio
                           |
              +------------+------------+
              |                         |
              v                         v
            zuxml                    zukomp
          Expat-backed              miniz-backed
          XML parsing               ZIP / DEFLATE
```

The XLSX format is a ZIP container containing XML parts. This maps naturally onto the existing packages:

```text
.xlsx
  |
  v
zukomp / miniz
  |
  +-- xl/workbook.xml
  +-- xl/_rels/workbook.xml.rels
  +-- xl/sharedStrings.xml
  +-- xl/styles.xml
  +-- xl/worksheets/sheet*.xml
             |
             v
        zuxml / Expat
             |
             v
         xlsxio logic
             |
             v
        rows / cells
             |
             v
          R objects
```

---

## 3. Dependency model

`DESCRIPTION`:

```text
LinkingTo:
    zuxml,
    zukomp
```

No `Imports:` entry is required for the native dependency path.

`LinkingTo` provides access to installed headers from:

```text
zuxml/inst/include/
zukomp/inst/include/
```

The native implementations are then linked into `zuxlsx` at installation time using native libraries exposed by those packages.

This design deliberately avoids:

```text
Imports: zuxml, zukomp
R_GetCCallable()
dynamic lookup of zuxml.so / zukomp.so
```

The desired model is static/native build-time reuse.

---

## 4. Native library exposure

### zuxml

`zuxml` should expose:

```text
zuxml/
├── inst/
│   ├── include/
│   │   ├── expat.h
│   │   ├── expat_external.h
│   │   └── zuxml/
│   │       └── ...
│   └── lib/
│       └── libzuxml.a
```

`libzuxml.a` should contain the Expat implementation needed by downstream packages.

The public headers must make the Expat API usable directly by xlsxio, including functions such as:

```c
XML_ParserCreate();
XML_SetElementHandler();
XML_SetCharacterDataHandler();
XML_Parse();
XML_ParseBuffer();
XML_GetBuffer();
XML_ParserFree();
```

xlsxio needs the Expat API at compile time, but it does not need Expat source files in the `zuxlsx` source tree.

### zukomp

`zukomp` should similarly expose:

```text
zukomp/
├── inst/
│   ├── include/
│   │   ├── miniz.h
│   │   ├── miniz_common.h
│   │   ├── miniz_tdef.h
│   │   ├── miniz_tinfl.h
│   │   ├── miniz_zip.h
│   │   └── zukomp/
│   │       └── ...
│   └── lib/
│       └── libzukomp.a
```

`libzukomp.a` should contain the miniz implementation.

The ZIP reader API required by `zuxlsx` includes operations equivalent to:

```c
mz_zip_reader_init_file();
mz_zip_reader_end();
mz_zip_reader_locate_file();
mz_zip_reader_file_stat();
mz_zip_reader_extract_iter_new();
mz_zip_reader_extract_iter_read();
mz_zip_reader_extract_iter_free();
```

### Status, 2026-09-17

**Done: both merged on 2026-09-18, and `zuxlsx` builds against them.** What
follows is kept because it records why two v1 packages were widened. As
shipped at v1, neither package exposed any of the above:

- `zuxml/inst/include/` holds only `zuxml.h`; there is no `expat.h`, no
  `expat_external.h`, and no `inst/lib/libzuxml.a`. The installed header is
  deliberately standalone C99 and names no Expat type.
- `zukomp/inst/include/` holds only `zukomp.h` and `zukomp-r.h`, and
  `zukomp/src/Makevars` compiles miniz with `MINIZ_NO_ARCHIVE_APIS`,
  `MINIZ_NO_ARCHIVE_WRITING_APIS` and `MINIZ_NO_STDIO`. The ZIP reader listed
  above is compiled out entirely, and `zukomp`'s own `test-abi.R` asserts that
  no `mz_zip_*` symbol is exported.
- Both packages document the opposite integration contract from section 3:
  `Imports:` + `LinkingTo:`, resolving a versioned function table through
  `R_GetCCallable()` (`zuxml_api_get()`, `zukomp_api()`).

**Decision: widen the siblings to match this section, rather than changing
this section.** Both changes are merged:

- pedrobtz/zuxml#7 (merged 2026-09-18) -- ships `libzuxml.a` plus `expat.h`
  and `expat_external.h`.
- pedrobtz/zukomp#10 (merged 2026-09-18) -- ships `libzukomp.a` with miniz's
  ZIP reader, plus `miniz.h`. It compiles `miniz.c` a second time rather than
  widening the trim, so `zukomp.so` still exports no `mz_zip_*` symbol and its
  ABI test is untouched.

**Where they actually land, 2026-09-22.** Nothing is under `inst/lib/` in
either sibling's sources, whatever the tree above proposed. Each archive is
built by the sibling's `src/Makevars` and installed by its
`src/install.libs.R`, which also copies the upstream header out of the
vendored tree: zuxml installs to `<pkg>/lib/`, zukomp to `<pkg>/lib${R_ARCH}/`.
`R_ARCH` is empty everywhere except Windows, which is why the difference only
ever showed up there. `configure` asks for `lib/<r_arch>` first and falls back
to `lib/`, so it is right for either convention.

`zuxlsx` therefore has a `configure` + `src/Makevars.in` pair, and
`DESCRIPTION` pins neither package to a branch. `Remotes:` named all three
sibling repositories until they reached CRAN (zukomp, zucrypt and zuxml 0.1.0,
October 2026); it was dropped for the CRAN submission, and the siblings now
resolve from CRAN. The move to the archive layer (section 5's status notes)
brings back `Remotes: pedrobtz/zukomp`, because the layer is on zukomp's
`main` and not yet in a CRAN release.

zucrypt's archive is the third, `<pkg>/lib/libzucrypt.a` with `zucrypt.h`,
resolved the same way (section 21d).

Verified against the vendored reader in this repo: xlsxio compiles against
those installed headers, links both archives, and reads the fixtures in
`tests/testthat/sheets/` -- inline strings, UTF-8 sheet names and a workbook
with no `sharedStrings.xml` part.

What each package had to do:

| Package | Change |
| --- | --- |
| `zuxml` | Install `expat.h` and `expat_external.h`; ship `inst/lib/libzuxml.a` containing the Expat implementation. The whole Expat API in this section must be usable directly, including `XML_StopParser`/`XML_ResumeParser`, which xlsxio's row/cell and sheet-list iterators depend on. Confirmed present in the archive. |
| `zukomp` | Drop `MINIZ_NO_ARCHIVE_APIS` (reader at least) and `MINIZ_NO_STDIO`, since `mz_zip_reader_init_file()` needs file I/O; install `miniz.h`; ship `inst/lib/libzukomp.a`. `MINIZ_NO_TIME` also has to go, or `mz_zip_archive_file_stat.m_time` is miniz's `m_padding` instead. The `test-abi.R` assertion forbidding `mz_zip_*` needs no relaxing: the second build keeps it true. |

Note this widens two packages that are already at v1 and whose current design
treats those surfaces as deliberately hidden -- so it is a public-surface
change in both, not just a build tweak. zukomp#10 keeps that cost off the
shared object by compiling miniz twice: the ZIP code exists only inside the
static archive, which nothing in zukomp itself links. `MINIZ_NO_ZLIB_COMPATIBLE_NAMES` must
stay: without it `miniz.h` `#define`s `compress`, `crc32` and `adler32` over
every translation unit that also sees R's headers.

---

## 5. Why miniz instead of minizip

xlsxio normally supports ZIP access through libraries such as minizip or libzip.

`zukomp`, however, vendors **miniz**, not minizip.

This is not a functionality problem.

miniz provides both:

```text
DEFLATE / zlib-style compression
+
ZIP archive reading and writing
```

Therefore no additional ZIP library is required.

The only required work is adapting xlsxio's ZIP backend from the minizip API to the miniz ZIP API.

Conceptually:

```text
xlsxio minizip backend          zuxlsx miniz backend

unzOpen()                  ->   mz_zip_reader_init_file()
unzLocateFile()            ->   mz_zip_reader_locate_file()
unzOpenCurrentFile()       ->   create extraction iterator
unzReadCurrentFile()       ->   mz_zip_reader_extract_iter_read()
unzCloseCurrentFile()      ->   mz_zip_reader_extract_iter_free()
unzClose()                 ->   mz_zip_reader_end()
```

The adaptation should be isolated behind a small xlsxio-compatible ZIP abstraction rather than spread throughout the reader.

### Status, 2026-09-17: done, and vendored

This adaptation already exists and is committed. `tools/patches/xlsxio/0001-miniz-zip-backend.patch`
adds a `USE_MINIZ` backend beside xlsxio's existing `USE_MINIZIP` /
`USE_MINIZIP_NG` / libzip ones, exactly along the mapping above, and
`src/vendor/xlsxio/` is 0.2.36 with it applied. It came from the
`utopp/pkg-xlsx` prototype, where the same combination is known to read
workbooks end to end.

It is *not* isolated behind a separate abstraction as this section asks for:
it is `#if defined(USE_MINIZ)` arms inline in `xlsxio_read.c`, alongside the
other backends. That is what keeps the patch upstreamable and re-appliable to
a future xlsxio release, which is worth more here than the isolation.

There is a **second** patch, `0002-namespace-insensitive-relationship-id.patch`,
unrelated to ZIP: it looks a worksheet's relationship id up as `id` rather than
the literal `r:id`, so a workbook that binds the OOXML relationships namespace
to a different prefix still resolves. The two patches applied in order to
pristine 0.2.36 reproduce `src/vendor/xlsxio/` byte for byte, and
`tools/vendor/verify` checks that claim offline against the manifest, the
checksums and `inst/COPYRIGHTS`.

One detail worth knowing: `mz_zip_reader_extract_iter_read()` returns
`size_t`, so minizip's `buflen >= 0` loop condition is vacuous for it. The
patch moves the read into the loop body; a short read still ends the stream
through the existing `done` test.

### Status, 2026-12-03: through zuarchive, not miniz directly

ZIP is read through zuarchive's C interface, zuarchive's roadmap Stage 8.
That interface is now zukomp's: see the update below for how it links.
Patch `0011-zuarchive-zip-backend` adds a `USE_ZUARCHIVE` backend beside
0001's, and `src/Makevars.in` defines it instead of `USE_MINIZ`; 0001 stays
in the file, unused, so the patch series still replays.

xlsxio suspends Expat after each row and pulls more of the worksheet when
the caller asks for the next one, so it needs a member it can read a piece
at a time. zuarchive's push stream could not serve that; zuarchive added a
pull reader (`zuar_archive_member_open()`, `zuar_member_read()`,
`zuar_member_close()`) for it, the maintainer's choice of 2026-12-03. The
patch keeps miniz's iterator contract: a short read only at the end, and
`zu_member_free()` answering, as `mz_zip_reader_extract_iter_free()` did,
whether the member was read whole and its CRC-32 matched.

What stays in zuxlsx, in `src/archive.c`: which limits an archive is opened
with (zuarchive's largest, keeping this package's status quo of no archive
limits of its own, #26, #41), and OOXML's part name comparison (0005's rule:
backslashes as slashes, ASCII case folded, first match in central directory
order) over `zuar_archive_entry_at()`. zuarchive compares names exactly, as
a container should; OPC's case-insensitive part names are this package's
concern.

Two differences a test could notice. A member name not flagged UTF-8 is read
as CP437 by zuarchive, as APPNOTE says, where miniz handed back the raw
bytes; no fixture here has such a name, and xlsxio compares part names in
ASCII. Paths are not a difference: zuarchive's `open_path` takes UTF-8,
which is what this package passes (`Rf_translateCharUTF8()`), and on
Windows opens it with `_wfopen()`, as miniz did, so a workbook whose path
is outside the code page still opens under R 4.1 (zuarchive's design §5,
decided by the maintainer on 2026-12-03, after this note first recorded
the gap).

A third difference is in Compound Files. zuarchive checks the whole
container at open, every stream's declared size against the file included
([MS-CFB] 2.6.3: a stream's size is backed by its sector chain), where
`cfb.c` checked a stream only on reading it. A container zuarchive refuses
is therefore damaged before it is classified: `ole2_classify()` reports it
as `cfb_malformed` (`zuxlsx_integrity_error`), with or without a password,
not as encrypted nor as "some other OLE2 document" (which `cfb.c`'s open
failures, a bad header among them, used to be). The corpus file
`poi/crash-9bf3cd4b….xlsx`, a truncated encrypted package whose
`EncryptedPackage` stream declares 8872 bytes in an 8548-byte file, moved
from `zuxlsx_encrypted_error` to `zuxlsx_integrity_error` with this.

`mz_version()` is still called by `xlsx_info()`, from `libzukomp.a`.

### Update, 2026-12-30: the archive layer is zukomp's

zuarchive merged into zukomp (pedrobtz/zukomp#211); its repository is
archived and it is off r-universe. Its C interface came across unchanged:
`zuarchive.h`, the `zuar_*` functions, `zuarchive_static_api()` and
`ZUARCHIVE_ABI_VERSION` 1, now installed by zukomp beside `miniz.h`. The
objects are in `libzukomp.a` with the miniz and codecs they call, so there
is no second archive, and the registered table is under the name `zukomp`.
zuxlsx therefore has `LinkingTo: zucrypt, zukomp, zuxml`, `Remotes:
pedrobtz/zukomp`, and `configure` resolves three archives, linked as
`libzuxml.a`, `libzukomp.a`, `libzucrypt.a`. zukomp's
`tools/zuarchivelink` is the minimal consumer of the same shape. Patch
0011 and `USE_ZUARCHIVE` keep their names, since they name the interface,
not the package. Everything else in the notes above holds, with "zuarchive"
read as zukomp's archive layer.

---

## 6. xlsxio integration

Only the XLSX reader portion of xlsxio is required initially.

The package should vendor the relevant xlsxio reader code and modify its build configuration so that:

```text
XML implementation  -> zuxml / Expat
ZIP implementation  -> zukomp / miniz
```

No duplicate copy of Expat or miniz should be vendored inside `zuxlsx`.

Suggested source layout:

```text
zuxlsx/
├── DESCRIPTION
├── NAMESPACE
├── R/
│   ├── read-xlsx.R
│   ├── sheets.R
│   └── cells.R
│
├── src/
│   ├── Makevars
│   ├── Makevars.win
│   ├── init.c
│   ├── zu_xlsx.c
│   ├── zu_xlsx_columns.c
│   ├── zu_xlsx_types.c
│   │
│   ├── xlsxio/
│   │   ├── xlsxio_read.c
│   │   ├── xlsxio_read.h
│   │   └── ...
│   │
│   └── xlsxio_miniz.c
│
└── tests/
    └── testthat/
```

`xlsxio_miniz.c` should be the only compatibility layer required for replacing minizip.

### Status, 2026-09-22: never built as laid out

The layout above is the proposal, not the package. There is no
`xlsxio_miniz.c`: the miniz backend is patch 0001, inline in `xlsxio_read.c`
(section 5's status says why), and it is one of seven patches rather than the
only compatibility layer. The native layer is `src/init.c` and
`src/zuxlsx.c` -- every `.Call` entry point, the cell reader, the column
builders and the OLE2 and xlsb classifiers -- plus, since 2026-09-29,
`src/cfb.c`, `src/encinfo.c` and `src/agile.c` for decryption (sections 21d
to 21g), with xlsxio under `src/vendor/xlsxio/{include,lib}`. The R side is
`R/{cells,cfb,conditions,decrypt,range,read-cells,read,rows,sheets}.R`.

---

## 7. Build and linking flow

Compilation:

```text
zuxlsx source
   |
   +-- #include <expat.h>
   |       ^
   |       |
   |    LinkingTo: zuxml
   |
   +-- #include <miniz.h>
           ^
           |
        LinkingTo: zukomp
```

Linking:

```text
xlsxio objects
zuxlsx objects
      |
      +-- libzuxml.a
      |
      +-- libzukomp.a
      |
      v
   zuxlsx.so
```

The final `zuxlsx` shared object therefore contains the native code it needs:

```text
zuxlsx.so
├── zuxlsx R/C interface
├── xlsxio reader
├── Expat implementation
└── miniz implementation
```

There is no runtime dependency on locating or dynamically linking `zuxml.so` or `zukomp.so`.

---

## 8. Makevars strategy

The exact mechanism should remain simple and portable.

A build helper provided by each dependency is desirable.

For example:

```r
zuxml::pkgconfig("PKG_LIBS")
zukomp::pkgconfig("PKG_LIBS")
```

would normally imply an R-level dependency, so for a strict `LinkingTo`-only design it is preferable for the native library locations to be discoverable directly from the installed package structure.

Conceptually:

```make
ZUXML_PATH = <installed zuxml path>
ZUKOMP_PATH = <installed zukomp path>

PKG_LIBS += $(ZUXML_PATH)/lib/libzuxml.a
PKG_LIBS += $(ZUKOMP_PATH)/lib/libzukomp.a
```

The implementation should avoid embedding absolute dependency paths into the resulting runtime binary.

Static linking is preferred specifically because it removes runtime loader dependence on the installation locations of `zuxml` and `zukomp`.

### Status, 2026-09-22: superseded by `configure`

No `pkgconfig()` helper exists or is needed. `configure` and `configure.win`
resolve each archive with `system.file()` at install time and substitute the
paths into `src/Makevars.in`, single-quoted so a library path with a space
survives; see section 4's status for where the archives are. The paths are
used at link time only: a static archive adds no run-time search path or
library dependency to `zuxlsx.so`.

---

## 9. Reading pipeline

A worksheet read should operate as a streaming pipeline:

```text
open XLSX
   |
   v
miniz opens ZIP archive
   |
   v
locate worksheet XML
   |
   v
decompress chunk
   |
   v
Expat buffer
   |
   v
XML_ParseBuffer()
   |
   v
xlsxio callbacks
   |
   +-- row start
   +-- cell reference
   +-- cell type
   +-- value
   +-- row end
   |
   v
R column builders
```

This avoids fully materializing worksheet XML in memory.

A typical chunk size can be in the range:

```text
32 KiB - 128 KiB
```

and should be benchmarked rather than hard-coded prematurely.

---

## 10. Shared strings

The XLSX shared-string table is a significant design consideration.

A first implementation can follow xlsxio and load `xl/sharedStrings.xml` into memory.

This gives a simpler initial reader:

```text
sharedStrings.xml
       |
       v
vector / table of strings
       |
sheet cell type "s"
       |
       v
integer index -> string
```

This should be documented as the principal non-streaming component of the first version.

Later versions may investigate:

- lazy shared-string indexing
- compact offsets into a single backing buffer
- on-demand lookup
- temporary-file-backed indexes for extremely large workbooks

The initial implementation should favor simplicity and correctness.

### Status, 2026-09-22: as xlsxio does it, and not yet documented

The whole table is loaded into memory by xlsxio's own shared-string reader,
exactly as this section allows. What has not happened is the documentation it
asks for: no help page or README says so, and `DESCRIPTION`'s "a workbook does
not have to be held in memory in full" reads as though nothing were held. The
benchmark workbook in `tools/bench/` has a 160 MB `sharedStrings.xml`, so this
is not a theoretical footnote. Tracked with the other stale user docs in #48.

---

## 11. Styles and dates

Excel dates are stored as numeric values plus style information.

Therefore correct date/datetime interpretation requires reading:

```text
xl/styles.xml
```

The reader should separate:

```text
raw cell value
cell storage type
number format / style
interpreted R type
```

An initial implementation can support:

- character
- double
- integer-like numeric values represented as double
- logical
- date
- POSIXct / datetime
- blank / missing

Care must be taken with Excel's 1900 and 1904 date systems.

### Status, 2026-09-19: implemented, including both epoch traps

`xl/styles.xml` is parsed as of vendored patch 0003, and a cell's style index
resolves to "is this number a date or a time" through `cellXfs` and `numFmts`.
`xlsx_cells()` reports such a cell as type `date` and hands back the serial
number unchanged.

`xlsx_read()` converts, `xlsx_cells()` does not. The serial number is the
honest answer at cell level, because the epoch is a property of the workbook
rather than of the cell.

`workbookPr/@date1904` is read as of vendored patch 0004 and reaches R as an
attribute on the `xlsx_cells()` result. It matters more than its rarity
suggests: the readxl fixture `blanks.xlsx` carries `date1904="1"`, having been
authored on a Mac, so the existing corpus already contains the case. Read as a
1900 workbook, every date in it is four years and a day out.

The 1900 system has a second trap. Excel reproduces a Lotus 1-2-3 bug and
treats 1900 as a leap year, so serial 60 is a 29 February 1900 that never
existed. No single origin can therefore be right: from serial 61 the phantom
day has been counted and the origin is 1899-12-30, while below it the origin
is really 1899-12-31, which is what makes serial 1 come out as 1 January 1900
the way Excel shows it. Using 1899-12-30 throughout, as is common, puts every
date before March 1900 one day early. Serial 60 itself becomes `NA` rather
than being bent onto a neighbouring day.

A column whose serials are whole numbers becomes `Date`; one where any cell
carries a time of day becomes `POSIXct` in UTC, since coercing to `Date` would
drop the time silently.

### Status, 2026-10-28: three fixes from the whole-package review

- **`t="d"` cells** used to reach R as type `date` with no number, so a column
  of them read as all `NA`. `classify_cell()` now parses the ISO 8601 text
  (`YYYY-MM-DD`, an optional time, an optional `Z`) into the serial an Excel
  number would carry *in the workbook's own epoch*, the phantom leap day
  included, so R converts both kinds of date with the same code. Text that is
  not a date stays a `string` rather than being lost.
- **Bracketed sections** of a format code were elapsed time if they contained
  h, m or s anywhere, which made `[$$-en-US]` (US dollars) and `[Magenta]`
  dates. A bracket is now elapsed time only when it is one of h, m or s
  repeated (`[h]`, `[mm]`, `[ss]`). Patch 0008.
- **Built-in ids 27-36, 50-58 and 71-81**, the East Asian and Thai date
  formats Excel writes without a format code, are dates, as in readxl.
  Patch 0008.

And `shift_1900()` now makes any serial from 60 up to 61 `NA` -- a time on the
day that never existed -- rather than only 60 itself, which had collapsed 59.5
and 60.5 onto one instant.

---

## 12. Proposed R API

**Decided, 2026-10-29 (#46): every export carries the `xlsx_` prefix.** The
first names were `read_xlsx()`, `xlsx_read_cells()` and `zuxlsx_native()`.
`read_xlsx()` masked `readxl::read_xlsx()` and `openxlsx2::read_xlsx()`, which
behave differently on the same file, so a user switching packages could get a
different data frame without any sign of it. The exports are now
`xlsx_read()`, `xlsx_cells()`, `xlsx_rows()`, `xlsx_stream_cells()`,
`xlsx_sheets()` and `xlsx_info()` -- the last matching the family's
`komp_info()` and `crypt_info()`. `xlsx_cells()` shares its name with
`tidyxl::xlsx_cells()`, which does the same job. The names below and in the
older status notes are the ones used at the time; the native entry points
(`C_read_xlsx` and so on) are internal and keep theirs.

**Deferred, 2026-10-29: `col_types`, `na`, `skip`, `n_max` (#27).** Each is a
new argument whose default keeps today's behaviour, so adding one after
0.1.0 breaks no caller, and none of them has to be settled before CRAN
fixes the names. Until then `range` covers `skip` and `n_max`, and
`xlsx_cells()` is the way to read a column as other than its inferred type.
Milestone v0.2.0.

Initial high-level API:

```r
xlsx_read(
  path,
  sheet = 1,
  col_names = TRUE,
  range = NULL
)
```

Additional lightweight APIs:

```r
xlsx_sheets(path)

xlsx_cells(
  path,
  sheet = 1
)

xlsx_rows(
  path,
  sheet = 1
)
```

Possible low-level streaming API:

```r
xlsx_stream_cells(
  path,
  sheet = 1,
  callback
)
```

The first release should keep the public API deliberately narrow.

### Status, 2026-09-19: `xlsx_sheets()`, `xlsx_cells()` and `xlsx_read()`

`xlsx_read(path, sheet, col_names, range)`, `xlsx_cells()`, `xlsx_rows()` and
`xlsx_stream_cells()` are all implemented. Section 12 is complete.

`xlsx_stream_cells(path, sheet, callback, chunk_size)` hands the callback a
chunk of cells at a time and stops when it returns `FALSE`. A chunk never
splits a row, so `chunk_size` is a lower bound: the boundary falls at the
first row end at or after it. A callback that saw half a row could do nothing
useful with it.

It is the only entry that calls R while the archive and the parser are open,
which is why both are owned by external pointers with registered finalizers
rather than by the C stack. The callback may signal a condition or be
interrupted, and either unwinds past every `close()` on that stack. Asserted
rather than assumed: an erroring callback propagates its message, the same
file then reads normally, and 300 aborted reads return to the same in-use
memory after a `gc()`.

**Measured, and the benefit is not the one section 9 implies.** On a 20000 by
10 sheet:

| | elapsed |
| --- | --- |
| `xlsx_cells()`, whole sheet | 0.42 s |
| `xlsx_stream_cells()`, read to the end | 0.37 s |
| `xlsx_stream_cells()`, stopping after one chunk | **0.02 s** |

Early termination is the win, and it is a large one: finding something near
the top of a large worksheet costs a twentieth of reading it.

Peak memory for a *full* read is not improved -- 68 MB against 62 MB for
`xlsx_cells()` on the same sheet. Each chunk is an allocation R need not
collect before the next is made, so the high-water mark is unchanged even
though nothing holds the whole worksheet at once. What the API bounds is what
the *caller* has to keep, which is the useful guarantee and the one the
documentation makes.

`range` takes A1 notation, and either corner may name a cell, a column or a
row: `"B2:D10"` is a rectangle, `"A:C"` is three whole columns, `"2:10"` nine
whole rows. Corners may be given in either order. The rectangle is what is
asked for rather than what the data happens to fill, so a range wider than the
sheet still yields its own columns; narrowing it to the data would make the
result depend on the file rather than the request.

**Blank rows are kept, including directly beneath the header.** A worksheet
may omit an empty row from its XML, and until `range` existed `xlsx_read()`
dropped such a row when it fell immediately after the header while preserving
it anywhere else -- an inconsistency that came from deriving the row span from
the body rather than from the sheet, and that the readxl fixture
`blanks.xlsx` records in its `same_row_first` and `same_row_middle`
worksheets. Keeping every blank row is easier to predict than keeping only the
interior ones, and `range` is now the way to start further down.

`xlsx_cells()` was built before `xlsx_read()` on purpose. It needs only the
cell event model of section 13, whereas `xlsx_read()` additionally needs the
column builders of section 14 and the epoch handling of section 11, so
building it first would have coupled three unproven things. It also makes the
`valid/` corpus assertable for the first time: until there was a way to read a
cell, a fixture could only be checked for opening at all.

---

## 13. Cell reader abstraction

The internal reader should expose a simple cell event model independent of xlsxio internals.

Example:

```c
typedef enum {
    ZU_XLSX_BLANK,
    ZU_XLSX_STRING,
    ZU_XLSX_NUMBER,
    ZU_XLSX_LOGICAL,
    ZU_XLSX_DATE,
    ZU_XLSX_DATETIME,
    ZU_XLSX_ERROR
} zu_xlsx_type;

typedef struct {
    uint32_t row;
    uint32_t col;
    zu_xlsx_type type;

    const char *text;
    size_t text_len;

    double number;
    int logical;
} zu_xlsx_cell;
```

This provides a stable boundary between:

```text
xlsxio / OOXML parsing
```

and:

```text
R data-frame construction
```

### Status, 2026-09-19: implemented, in C rather than as a public header

`zu_cell_type` and the classification live in `src/zuxlsx.c` as an enum and
`classify_cell()`. The struct of section 13 is not materialised per cell:
cells accumulate into parallel arrays -- row, column, type, text, number --
which is the same boundary with the layout section 14 wants, and avoids one
allocation per cell.

Populating it needed vendored patch 0003. xlsxio reported every cell as text,
read the `t=` attribute only to test for `"s"`, and located `xl/styles.xml`
without ever opening it, so neither the OOXML type nor the number format was
reachable through its API. The patch adds
`xlsxioread_sheet_last_cell_type()` and `xlsxioread_sheet_last_cell_is_date()`
without changing any existing signature.

One boundary detail worth keeping: `xlsxioread_sheet_next_cell()` returns
`NULL` for end of row, and a blank cell as a non-`NULL` empty string. Treating
`NULL` as a value does not terminate the row.

The enum is not the one sketched above. It is `zu_cell_type`, with six values
in this order: `ZU_CELL_BLANK`, `NUMBER`, `STRING`, `BOOLEAN`, `ERROR`, `DATE`
(`src/zuxlsx.c`). There is no separate datetime: a cell is a date or not, and
whether a date column becomes `Date` or `POSIXct` is decided per column in R,
from whether any serial carries a fraction. `R/cells.R`'s `CELL_TYPES`
mirrors the C order, not this section's -- its comment claiming otherwise is
wrong. Both the enum and the section 13 sketch use the `zu_` prefix, which is
zukomp's public C namespace; see "Position in the `zu*` family" at the end of
this document. Nothing collides today, because the enum is private to one
translation unit, but it is the wrong prefix to keep.

---

## 14. Column building

For `xlsx_read()`, avoid constructing one R object per cell where possible.

Preferred pipeline:

```text
cell events
   |
   v
column builders
   |
   +-- numeric buffer
   +-- logical buffer
   +-- string references
   +-- missingness
   |
   v
final R vectors
   |
   v
data.frame
```

Type inference should preferably happen over a controlled sample or through progressive promotion:

```text
logical
   ->
numeric
   ->
character
```

with explicit handling for date/datetime columns.

### Status, 2026-09-19: implemented, but as a post-pass rather than streaming

*Superseded by the next block (2026-09-20): the post-pass now runs in C, in
`C_read_xlsx()`, and `build_column()` no longer exists in `R/`. It is still a
post-pass -- the cell list is materialised before any column is built -- so
the point about streaming below stands. Kept for the measurement history.*

`xlsx_read()` builds columns in R from the cells `xlsx_cells()` returns, in
`R/read.R`. Promotion is by inspection rather than progressively: a column of
blanks is logical, booleans stay logical, numbers give a double, dates give
`Date` or `POSIXct`, and anything mixed or holding a string or a cell error
becomes character. Rows are placed by row number, not by order of arrival, so
a column that is blank in the middle keeps its alignment.

**This is not yet the streaming pipeline section 9 describes.** Cells are
materialised in full before columns are built, so peak memory is roughly the
size of the sheet's data rather than of one column at a time. The XML is still
streamed -- the parser suspends per cell and the worksheet is never held as
text -- so `DESCRIPTION`'s claim that a workbook need not be held in memory in
full remains true of the document, but the cell list is a second copy that a
streaming builder would not need.

### Done, 2026-09-20: columns are built in C, and the text mostly stays there

Measured first, on a 20000 by 10 sheet of 200000 cells. The intermediate cell
list was 12.8 MB against a 4.7 MB result, and 7.5 MB of that -- 59% -- was the
cell text. Seven of the ten columns were numeric and discarded it.

**A streaming builder cannot discard that text.** Promoting a column to
character returns each cell as it was written, and a column is only known to
be character once a string appears in it, which may be thousands of rows after
the numbers:

```text
stored text     '1.50'  '2.0e3'  '0.30'
xlsx_read gives '1.50'  '2.0e3'  '0.30'
from a double   '1.5'   '2000'   '0.3'
```

So the section as originally written asked for something whose price was not
understood: dropping the text would silently rewrite every mixed column.

What was done instead is to decide each column's type in C, from the cell list
that already exists there, and build only what the column turns out to be. A
numeric column emits doubles and its text is never allocated in R at all,
while a column that promotes still gets the original text, because in C it is
still there when the decision is made. `C_read_xlsx()` does that; the type
rules mirror R's former `build_column()` exactly.

Measured after:

| | peak | above baseline | elapsed |
| --- | --- | --- | --- |
| before, pivoting in R over `xlsx_cells()` | 119 MB | 76 MB | 0.48 s |
| after, columns built in C | 56 MB | 18 MB | 0.30 s |

Four times less memory, and a third faster, which was not the aim. The earlier
estimate in this section of 29 MB down to 17 MB was wrong in the conservative
direction: it had not counted the type factor and the intermediate data frame
that `xlsx_read()` was also building.

The epoch arithmetic deliberately stayed in R. It is the fiddliest part of the
package -- two epochs, one counting a day that never existed -- it is already
covered by tests, and being vectorised it costs one call per date column
rather than one per cell. C reports which columns are date serials and R
converts them.

Range clipping moved into C as well, so a range no longer pays for the rest of
the worksheet in memory before discarding it.

Evidence the rewrite is faithful: all 346 tests passed unchanged on the first
run, and the external corpus reports the identical 1785804 cells across 363
real workbooks.

## 15. Error handling

Errors should be surfaced as structured R conditions where practical.

Important error classes include:

```text
zuxlsx_error
zuxlsx_zip_error
zuxlsx_xml_error
zuxlsx_ooxml_error
zuxlsx_sheet_error
zuxlsx_type_error
```

### Status, 2026-09-18, extended to 2026-09-29: ten classes are raised

`R/conditions.R` implements the nesting -- every class above is followed by
`zuxlsx_error`, so `tryCatch(zuxlsx_error = ...)` catches all of them -- and
conditions carry the offending `path`. Implemented:

| Class | Raised when |
| --- | --- |
| `zuxlsx_input_error` | an argument is not usable: `path` is not one string, does not exist, or is a directory; a bad `sheet`, `range`, `col_names`, `callback` or `chunk_size` |
| `zuxlsx_zip_error` | the file will not open as a ZIP archive |
| `zuxlsx_xml_error` | `[Content_Types].xml` or `xl/workbook.xml` is not well-formed, naming the part and line |
| `zuxlsx_ooxml_error` | the archive opened and its XML parses, but it declares no worksheets |
| `zuxlsx_sheet_error` | the workbook opened, but has no such worksheet |
| `zuxlsx_unsupported_format_error` | an `.xlsb`, a legacy `.xls`, or another OLE2 container (section 21a) |
| `zuxlsx_encrypted_error` | an encrypted workbook read without a password; a subclass of `zuxlsx_unsupported_format_error` |
| `zuxlsx_password_error` | the password does not open it; a subclass of `zuxlsx_encrypted_error` (section 21d) |
| `zuxlsx_integrity_error` | the HMAC does not match, or the encryption parameters or package are inconsistent (section 21d) |
| `zuxlsx_memory_error` | an allocation failed while reading |

`zuxlsx_input_error`, `zuxlsx_memory_error`,
`zuxlsx_unsupported_format_error` and `zuxlsx_encrypted_error` are additions
to the list above, and decryption added `zuxlsx_password_error` and
`zuxlsx_integrity_error` (sections 21d and 21g). `zuxlsx_sheet_error` arrived
with `xlsx_cells()`, and `zuxlsx_xml_error` is raised as of 2026-09-19. A
status the R layer does not recognise is itself raised, as a bare
`zuxlsx_error`.

`zuxlsx_xml_error` covers the two parts it names and nothing else. A worksheet
that stops being well-formed half way through currently ends the read early
with no condition at all; that is #38, not a ninth class.

Only `zuxlsx_type_error` is still unraised. Nothing promotes a cell to a
column type that could conflict, because a column that cannot hold its cells
becomes character rather than failing. The name is reserved for `col_types`
(#27), where a requested type and a cell can disagree: #27 decides whether
that raises `zuxlsx_type_error` or coerces to `NA` with a warning.

`zuxlsx_xml_error` needed no sixth xlsxio patch. xlsxio does not report why a
parse produced nothing, but Expat and miniz are both linked here directly, so
once a workbook has already failed to declare a worksheet the two parts that
must be well formed -- `[Content_Types].xml` and `xl/workbook.xml` -- are
parsed again in this package's own code purely to find out which one is
broken. That path runs only on a failure, so it costs nothing, and it turns
"declares no worksheets" into "xl/workbook.xml could not be parsed (line 4)".

The boundary is the point: XML that parses but declares no worksheet stays
`zuxlsx_ooxml_error`. Calling that an XML error would send the reader looking
for a syntax problem that is not there.

Note that the worksheet name is checked in R against `xlsx_sheets()` rather
than left to the native layer. Opening a worksheet that does not exist yields
a handle reporting no rows, so an unknown name would otherwise be
indistinguishable from an empty sheet.

The C layer never calls `Rf_error()`. Every entry point returns a
`(status, value)` pair and `zuxlsx_unwrap()` turns a non-`"ok"` status into the
condition, which is what keeps the longjmp away from the ZIP handle and the
parser. An unrecognised status is itself an error rather than a `NULL`.

Useful context should include:

- file name
- ZIP member
- worksheet
- XML line/column where available
- cell reference where available

Malformed XLSX input should never cause undefined behavior or process crashes.

### Status, 2026-10-28: a worksheet that ends early is an error

xlsxio's `xlsxioread_sheet_next_row()` returns 0 at the end of a worksheet and
on an error alike, so a damaged or truncated worksheet used to read as the
rows before the damage, with `"ok"`. Patch 0008 adds
`xlsxioread_sheet_finish()`, which every reader calls once the row loop has
run out, and four statuses come from it:

| Status | Class | Why the worksheet stopped |
| --- | --- | --- |
| `sheet_xml` | `zuxlsx_xml_error` | Expat reported a parse error, recorded when it happened |
| `sheet_range` | `zuxlsx_ooxml_error` | a cell reference past `XFD1048576` |
| `sheet_shared_string` | `zuxlsx_ooxml_error` | a `t="s"` index that is not a number, is negative, or is past the table |
| `sheet_zip` | `zuxlsx_zip_error` | the member's size or CRC-32 did not match, which miniz checks when it is closed |

The detail carries the worksheet's name and the XML line rather than a part
name, which xlsxio resolves internally and does not expose. A sheet whose
part is never found still reads as empty: a chartsheet is listed among the
sheets and has no worksheet part, and making that an error broke real
workbooks in the corpus (`WithChartSheet.xlsx`, `56557.xlsx`). The
callback reader reports the failure after the chunks it has already handed
over -- those stay handed over -- and only when the callback did not stop the
read itself.

`zuxlsx_ooxml_error` therefore now means "well formed, but not a valid
workbook" rather than only "declares no worksheet".

The corpus run caught two things the hand-built tests did not. A
shared-string table may hold an empty `<si/>`, which xlsxio stores as a NULL
entry, so it is the table's size, not a NULL lookup, that says whether an
index resolves. And `bug69769.xlsx` writes an index as `<v>2 </v>`; XML
Schema allows whitespace around an integer, and that cell used to read as
the text "2 " rather than as its string. Both are in patch 0008, as are two shared-string bugs that read as blank or
wrong text without any error: an empty `<si/>` was never added to the table,
so every later index resolved one entry off; and a table written with a
namespace prefix (`<x:sst><x:si>`, as `style-alternate-content.xlsx` and a
report generator in the corpus write it) was not read at all, so every
string came back blank. Workbooks
whose string table xlsxio cannot read at all -- an Excel 2007 beta file with
`<sstItem>` rather than `<si>` -- used to read every string as blank; they
are now `zuxlsx_ooxml_error`, which `tools/corpus/expected.tsv` records.

`agile_crypto` and the unrecognised-status fallback carry `zuxlsx_error`
alone; they used to list it twice.

**Update, 2026-10-28: every part is checked (#38, #39).** The shared-string
table and the styles part are parsed before the worksheet, through an
xlsxio function whose "did it parse?" answer upstream had commented out, so
damage there loaded as far as the damage. Patch 0009 adds a checked variant;
a part that is not well formed is `zuxlsx_xml_error` naming it, and one that
fails its size or CRC-32 is `zuxlsx_zip_error` (`part_zip`). The parts read
to find the worksheets -- `[Content_Types].xml`, `xl/workbook.xml` and its
relationships, `xl/_rels/workbook.xml.rels` -- go through paths that report
nothing, so
`C_xlsx_sheets` validates their CRC-32 with `mz_zip_validate_file()` while
listing, which every reader does first; they are small, so listing stays
cheap. A workbook part under another name is not covered. The pinned
"KNOWN GAP" CRC test now expects the error.

---

## 16. Security and robustness

XLSX is an untrusted ZIP + XML container.

The reader should explicitly defend against:

- truncated ZIP archives
- corrupt central directories
- duplicate ZIP entries
- extreme uncompressed sizes
- compression bombs
- malformed XML
- invalid relationships
- missing workbook parts
- invalid shared-string indices
- extreme row/column indices
- integer overflow
- pathological XML nesting
- excessively large individual strings

Potential limits should be configurable internally and documented.

### Status, 2026-09-19: eight of thirteen are covered by tests

`test-hostile.R` and `test-malformed.R` cover truncated archives, corrupt
central directories, duplicate entries, extreme uncompressed sizes, malformed
XML, missing workbook parts, pathological nesting and excessively large
strings -- see 17.4b for what each one established.

Not yet covered, because they need the reading API to be reachable at all:
invalid relationships beyond a dangling `r:id`, invalid shared-string indices,
extreme row and column indices, and integer overflow in cell references.
Compression bombs are also untested: every hand-built archive here uses stored
entries, so a real bomb needs a DEFLATE writer the test helper does not have.

**Update, 2026-09-21.** Relationships are now covered further than that line
says: a dangling `r:id`, a self-referential relationship, a relationship with
no `Id` and one with an empty `Id` all have tests, the last two because the
fuzzer found a NULL dereference there (`0007-null-relationship-id-crash`).
`test-hostile.R` also pins one defect rather than hiding it -- a corrupt
CRC-32 is not detected, and the test says so in its name. Invalid
shared-string indices, extreme row and column indices, integer overflow in
cell references and compression bombs remain uncovered.

**Update, 2026-10-28.** Invalid shared-string indices, extreme row and
column indices and integer overflow in cell references are covered, by patch
0008 and `test-hostile.R`: a reference past `XFD1048576` is
`zuxlsx_ooxml_error` and is refused before the padding loops walk towards
it (one cell at `A99999999999` used to keep the reader busy for minutes), and
the parsers saturate one past the grid so a long reference cannot wrap
`size_t`. A shared-string index that does not resolve is
`zuxlsx_ooxml_error` rather than a blank cell; an empty `<v/>` names no index
and stays blank. A worksheet's CRC-32 is now checked; the workbook part's,
read through the sheet-list path, is still the pinned gap. `range` is bounded
to the grid in R and again in C. The nesting test used to put its nesting
outside the root element, so it was refused for having two roots; it now
nests 100,000 deep inside a real workbook and worksheet, and both read.
Compression bombs are covered too: `helper-zip.R` now writes DEFLATE members
(memCompress()'s zlib stream with its header and trailer cut off), and
`test-hostile.R` builds a 50 MB worksheet that deflates to about 50 KB. Read
honestly it streams through and is then refused on its (deliberately wrong)
checksum without the uncompressed size ever being held; declaring 2000 bytes
for it cuts it off at the declared size, which ends the worksheet early and
is an error. The diagnostic path that re-parses `[Content_Types].xml` and
`xl/workbook.xml` streams them too, instead of extracting each to the heap at
its declared size, and it locates members as patch 0005 does, first match
and tolerant of case and backslashes, so it diagnoses the part the reader
read.

Under gctorture the tests that build tens of megabytes in R -- the bomb, the
DIFAT container, 100,000-deep nesting, the many-segment decryption and the
hash-and-key grid -- skip, through `ZUXLSX_LIGHT_TESTS`, and the damage sweeps
run a seventh of their cases: they test limits, not protection, and at a
collection per twenty allocations they took the job past two hours.

**Update, 2026-10-28: DOCTYPE (#47).** zuxlsx links raw Expat, so it gets
zuxml's compiled-in policy -- `XML_GE 0`, no `XML_DTD`, so no entity is
expanded and none is fetched -- but not the DOCTYPE refusal zuxml applies at
its own seam. An internal subset's `&e;` therefore reached a cell as literal
text. Patch 0010 installs a start-DOCTYPE handler on every parser xlsxio
creates, and `check_part()` in `src/zuxlsx.c` does the same for the parts
listing validates (now parsed as well as CRC-checked, so a broken
`xl/_rels/workbook.xml.rels` is an error naming it rather than worksheets
that read as empty). Parts xlsxio never reads are not checked: POI's
`xlsx-corrupted.xlsx` has a root `_rels/.rels` that is the word
"CORRUPTED", and its data is intact and reads. `encinfo.c` already refused one. Either way a DOCTYPE is
`zuxlsx_xml_error`, in any part.

No configurable limits exist yet. Nothing in the reader caps a part size, a
string length or a sheet count; the defenses that hold today come from Expat's
and miniz's own behavior rather than from a policy this package sets.

**Measured, 2026-09-22: cell coordinates are the cheapest attack.** xlsxio
parses a cell reference with no upper bound and no overflow check, and pads
every row and column it skips. A 1,707-byte workbook with two cells, `A1`
and `ZZZZZZ1`, makes the vendored reader, driven with this package's flags,
hand back 321,272,406 cells in 5.2 seconds, each of which `src/zuxlsx.c` would
copy and keep; a second cell at `A2000000000` instead asks for two billion
rows. Nothing in `src/`
checks for an interrupt meanwhile. Capping coordinates at the sheet limits is
#41, interrupts are #42, and the limits policy this section asks for is #26.
zukomp's own `max_output`/`max_ratio` limits do not help here: this package
links miniz's ZIP reader directly and never goes through zukomp's stream
driver.

---

## 17. Test strategy

There is no single canonical XLSX equivalent of `JSONTestSuite`.

Testing should combine several corpora. Four sources, in the order they earn
their keep:

1. **SheetJS `test_files`** -- the best ready-made broad XLSX corpus, with
   formula-heavy workbooks, hidden sheets, dates, and compatibility oddities.
2. **Apache POI `test-data`** -- a regression corpus accumulated over years
   from real interoperability bugs.
3. **xlsxio's own fixtures** -- narrow, but they exercise precisely the reader
   being adapted here, so a failure is unambiguous.
4. **Generated mutation cases** -- the only source that can target the seam
   this package actually owns, which is miniz to Expat to xlsxio.

ECMA-376 / ISO/IEC 29500 defines what a conforming consumer should accept but
states that it does not include a test suite, so there is no official
conformance corpus to fall back on. That is what makes 17.4 load-bearing
rather than supplementary.

### Settled, 2026-09-19: three tiers, not one suite

Examples are a fourth thing, and were doing nothing at all. Every exported
function documented `system.file("extdata", "two-sheets.xlsx")` guarded by
`if (nzchar(path))`, and that file did not exist, so `system.file()` returned
`""` and every example body was skipped -- on CRAN, on every platform, since
the package was created. The guard made it silent.

`inst/extdata/two-sheets.xlsx` now exists, generated by
`tools/fixtures/make-extdata.R` and committed, and the guards are gone. This
is worth more than tidiness: CRAN runs examples on every platform it checks,
so the documented usage of the public API is now verified there rather than
merely printed. `tests/testthat/test-extdata.R` asserts what the fixture
contains, because an example that stops demonstrating what its text claims is
worse than no example; the generator's `--check` mode asserts the committed
bytes are still what it produces, and runs in CI because `tools/` is not
installed and a test cannot reach it.

The question was posed as ship-with-the-package versus CI-only, and both
answers were wrong. Tests do not all have to live in the same place, and the
expensive ones do not belong in the package at all.

**Tier 1, `tests/testthat/` — ships.** Fast, small, deterministic. Its job is
regression protection on every platform CRAN checks, so its binding
constraints are tarball size and check time, not coverage. It stays cheap
deliberately.

**Tier 2, `tools/corpus/` — committed, not shipped.** The external corpus and
its runner, excluded by `.Rbuildignore`, run in CI on every pull request.
Because it does not ship, the size limit that forced talk of "a few dozen
curated files" disappears: the whole of POI's spreadsheet corpus is in scope,
and curation becomes a question of coverage rather than bytes.

**Tier 3 — run once, record the result.** Soundness work that does not need
repeating on every change: fuzzing (section 18), sanitiser runs, a full
differential against another reader. The script stays so it can be re-run when
something underneath it changes; the finding goes in this document.

The corpus files are fetched rather than committed. 20 MB of another project's
fixtures does not belong in this repository's history, and `checksums.sha256`
pins every byte, so a moved or rewritten upstream fails the fetch instead of
silently changing what is tested. The network dependency is acceptable
precisely because it is tier 2: tier 1 never touches the network, so the suite
that must not flake cannot.

Licensing stays simple under this split. Nothing from POI is redistributed,
so the Apache-2.0 notice obligations that a vendored subset would have created
do not arise.

### 17.1 xlsxio fixtures

Use xlsxio's own fixtures and tests first because they directly exercise the upstream reader logic being adapted.

### 17.2 SheetJS test files -- unavailable

The obvious first choice, and it cannot be used. GitHub has disabled
`SheetJS/test_files` under its Terms of Service, flagged `private_information`;
the API returns 403 and the tarball 404s. Even if a mirror were found,
vendoring files that were removed for containing personal data into a package
is not a reasonable thing to do. Recorded so the question is not reopened
blindly.

The categories it would have covered -- shared and inline strings, formulas,
sparse sheets, unusual styles, Unicode, dates, malformed files -- are covered
by POI below and by the generated corpus of 17.4.

Relevant cases include:

- shared strings
- inline strings
- formulas
- sparse sheets
- hidden sheets
- unusual styles
- Unicode
- dates
- malformed files
- large files

### 17.3 Apache POI test data

Apache POI has a long-lived collection of OOXML regression files and compatibility fixtures.

### 17.3a Status, 2026-09-19: wired up, and it found two things

`tools/corpus/` fetches all 352 `.xlsx` files from POI's
`test-data/spreadsheet` at a pinned commit and reads every worksheet of every
one. 334 read; 18 error, and `expected.tsv` pins each outcome so that a file
which starts failing, or starts passing, is reported either way.

Most of the 18 are correct refusals: twelve clusterfuzz-minimised or crash
testcases, and a `.docx` renamed `.xlsx`. Two more were checked rather than
assumed -- `deep-data.xlsx` has no end-of-central-directory at all, which
`unzip` also refuses, so `zuxlsx_zip_error` is right.

Two findings came out of it.

**`49609.xlsx` was a real interoperability gap, now fixed** by vendored patch
0005. It is a valid archive holding valid OOXML, but its member names use
backslashes and lowercase -- `[content_types].xml`, `xl\styles.xml`,
`_rels\.rels`. xlsxio opened the literal `[Content_Types].xml` and located
members with `MZ_ZIP_FLAG_CASE_SENSITIVE`, so the part was never found. Excel
reads that file; now so does this. The corpus count went from 334 to 335, and
`run` reported the improvement in the same way it would report a regression,
which is what the baseline is for.

The fix is not simply "clear the case-sensitive flag", and the reason is worth
keeping. `mz_zip_reader_locate_file_v2()` resolves a duplicated member name
differently depending on that flag -- set, the earlier member wins; clear, the
later one. Clearing it turned this package's duplicate handling from
first-wins to last-wins, which `test-hostile.R` caught immediately. Which copy
of a duplicated part a reader picks is a security property, so it must follow
from position rather than from a lookup flag, and patch 0005 scans the central
directory itself and takes the first match.

Matching tolerantly also widens what counts as a duplicate: two members
differing only in case, or only in which slash they use, now collide where
they did not before. Those resolve by position as well, and are tested.

**Encrypted workbooks needed their own error, and so did xlsb.** Both are now
`zuxlsx_unsupported_format_error`; see section 21a.

### 17.3b Status, 2026-09-18

Seven readxl interoperability workbooks are committed under
`tests/testthat/sheets/`, with per-file provenance and checksums in
`MANIFEST.tsv` there; each was verified byte for byte against readxl at commit
`47f8aeac`. `tools/vendor/verify` checks them alongside the vendored source, and
a test walks the manifest so that a fixture added without its own test still
has to open. The generated corpus below is still to be built.

### 17.4 Generated fixtures

Maintain small deterministic workbooks generated specifically for `zuxlsx`,
in four categories rather than three: splitting `unusual/` into
`unusual-valid/` (conforming files a too-strict reader would wrongly reject)
and `hostile/` (files built to attack the reader) separates two goals that
pull in opposite directions. The first guards against over-strictness, the
second against under-strictness, and a single category blurs which failure a
test is protecting against.

```text
tests/xlsx/
├── valid/
│   ├── minimal.xlsx
│   ├── shared_strings.xlsx
│   ├── inline_strings.xlsx
│   ├── numeric_types.xlsx
│   ├── booleans.xlsx
│   ├── dates.xlsx
│   ├── formulas.xlsx
│   ├── empty_cells.xlsx
│   ├── sparse_rows.xlsx
│   ├── multiple_sheets.xlsx
│   ├── unicode.xlsx
│   ├── utf8_edge_cases.xlsx
│   └── large_shared_strings.xlsx
│
├── unusual-valid/
│   ├── strict_ooxml.xlsx
│   ├── no_shared_strings.xlsx
│   ├── reordered_zip_entries.xlsx
│   ├── unusual_relationship_paths.xlsx
│   ├── zip64.xlsx
│   └── very_large_sheet.xlsx
│
├── invalid/
│   ├── truncated_zip.xlsx
│   ├── corrupt_central_directory.xlsx
│   ├── missing_workbook.xml.xlsx
│   ├── missing_relationship.xlsx
│   ├── malformed_sheet_xml.xlsx
│   ├── malformed_shared_strings.xlsx
│   ├── bad_cell_reference.xlsx
│   └── invalid_xml_encoding.xlsx
│
└── hostile/
    ├── zip_bomb.xlsx
    ├── huge_shared_string.xlsx
    ├── extreme_row_number.xlsx
    ├── extreme_column_number.xlsx
    ├── duplicate_entries.xlsx
    └── recursive_relationships.xlsx
```

### 17.4b Status, 2026-09-19: built in-test, not committed

The adversarial half of the tree above is implemented, as
`tests/testthat/test-malformed.R`, `test-hostile.R` and `test-unusual.R`,
built byte by byte by `helper-zip.R` rather than committed as `.xlsx` files.

This is a deliberate split from the rule that fixtures are committed. That
rule exists so a *corpus* file has provenance -- it came from somewhere, and
its bytes must not drift. A synthetic adversarial input has the opposite
property: its value is entirely in how it is malformed, which a committed
binary hides. `write_zip()` and `write_workbook()` make the malformation the
literal subject of each test -- `central_offset_delta = 64L`, a
`declared_size` the member cannot back, the same part name twice -- and no ZIP
library will produce those on request, so the bytes have to be assembled by
hand regardless. Committed fixtures remain the rule for 17.1--17.3, which are
real files from real projects.

This needed no reading API. `xlsx_sheets()` already drives miniz, Expat and
xlsxio end to end, so every layer is reachable today.

What this established about the current reader:

| Behavior | Status |
| --- | --- |
| Internal entity expansion (billion laughs) | Not performed; reference survives verbatim |
| External entities (XXE) | Not resolved; no file is read off disk |
| Pathological nesting | Refused |
| Declared size larger than the member | Refused on header arithmetic, no allocation attempt |
| Duplicate archive members | First in the central directory wins, deterministically |
| Corrupt central directory / overcounted entries | `zuxlsx_zip_error` |
| Malformed or non-UTF-8 XML | Refused |
| **Corrupt CRC-32** | **Not detected** -- see below |

The first two hold because of how Expat behaves by default, not because
zuxlsx configures it. xlsxio calls `XML_ParserCreate` itself, so the defense
is inherited and could be lost silently in an xlsxio bump. That is why they
are pinned by assertion rather than assumed.

**Known gap: CRC-32 is never verified.** miniz's extract-iter path does not
check it, so a member whose bytes were corrupted in transit parses as if
intact. `test-hostile.R` characterizes this with a test that is written to
fail once validation is added. Section 16 lists corrupt archives among the
things to defend against; nothing does so yet. Tracked as #39. It matters
more alongside #38: a DEFLATE stream corrupted mid-worksheet ends the read
early without a condition, so today a damaged file returns plausible,
truncated data rather than an error.

### 17.4c Status, 2026-09-19: `valid/` covered, and it found a bug

`test-valid.R` covers the `valid/` category -- numeric forms parsed to the
double R would parse, formula cells reporting their cached value, sparse rows
and columns, a 2000-entry shared string table resolved at both ends, a 33000
character string, astral-plane and right-to-left text, XML-escaped characters,
and worksheets read independently of one another.

Separately, `test-corpus.R` asserts the *content* of the seven committed
workbooks for the first time. Until `xlsx_read()` existed they could only be
checked for opening, which left the real-producer corpus -- the part that
actually tests interoperability -- almost unexercised.

**Doing so found a row-alignment bug.** A row omitted from the worksheet XML
was being dropped rather than kept as a blank row, so values on either side of
a gap moved next to each other and every row index below it was wrong. The
readxl fixture `blanks.xlsx` contains a worksheet named `same_row_middle`
which exists to catch exactly this, and it had been passing only because
nothing asserted its contents.

The cause was trusting xlsxio's row padding, which inserts a single row for an
omitted range however wide it is: a sheet with data on rows 1, 2 and 5 arrives
as rows 1, 2, 4, 5. `xlsx_read()` now spans the range of row numbers the cells
themselves carry, which is independent of that padding. The quirk is pinned by
a characterisation test rather than patched in xlsxio, since nothing above the
cell layer needs the padding to be right.

**Correction, 2026-09-22: the last sentence is wrong (#40).** What xlsxio
inserts for an omitted row range is one blank padding *cell*, in the row just
above the next row that has data; rows 1, 2 and 10 arrive with a blank at row
9. The same happens before the first row, when it is row 3 or lower: a table
starting at row 3 gets a blank cell at row 2, one starting at row 6 a blank at
row 5, and one starting at row 2 nothing. `C_read_xlsx()` takes the top of the
table from the lowest row any cell carries, blanks included, so such a table
starts one row early. With `col_names = TRUE` the padding row becomes the
header, the names come out `X1`, `X2`, ..., and the real header is read as
data, which usually promotes its column to character. Traced against the
vendored reader with this package's flags; no test starts a table below row 2
without `range`.

**Fixed, 2026-10-28 (#40).** Without `range`, the extent now comes from
non-blank cells only, as in readxl: empty rows above
and below the table and empty columns either side are not part of it, and a
sheet whose styled empty cells run far past its data reads as its data.
`xlsx_cells()` still reports padding blanks, and its documentation says so.
`xlsx_rows()` runs from row 1, so `rows[[n]]` is row n.

**Interrupts (#42).** Every row loop checks for an interrupt every thousand
rows, under `R_UnwindProtect`: the cleanup closes the reader and worksheet,
wipes the plaintext and frees the cells as the interrupt -- or a
`setTimeLimit()` limit, which is signalled at the same check -- unwinds. The
continuation is made before any reader opens and kept in the cell bag's
protected slot, so the check never allocates while the C stack owns an open
handle.

### 17.4d Strict OOXML, 2026-09-20: found by looking, not by erroring

`strict_ooxml.xlsx` was listed here as still to build, and needing a real
producer. Both were wrong. Apache POI's corpus already carried four strict
workbooks, and they were already being read -- as completely empty.

ECMA-376 has two namespace families. Transitional is what Excel writes by
default; strict is the ISO/IEC 29500 variant it writes for "Strict Open XML
Spreadsheet", and the relationship `Type` attributes are among the URIs that
differ. xlsxio matched the transitional spelling alone, so no worksheet,
shared string table or styles part was ever located. Vendored patch 0006 fixes
it; the four files went from 0 cells to 6, 15, 31 and 37.

**The corpus recorded all four as `ok` the whole time**, because its criterion
was "did reading raise a condition". A workbook that lists its worksheets and
then yields nothing passes that test perfectly, which is precisely the failure
a corpus exists to catch.

So `expected.tsv` now records the sheet and cell counts as well as the
outcome, and `run` compares all of them. Silent emptiness is visible, and so
is a fix: under the old format the patch above changed nothing that the
baseline could see.

That immediately surfaced 25 further workbooks that list sheets and read no
cells. Spot-checked rather than assumed: they contain no `<c>` elements at all,
being POI fixtures for headers, tab colours and drawings. Genuinely empty, not
more of the same.

### 17.4e ZIP64, 2026-09-20

Built by hand, as suspected, and no producer was needed. ZIP64 lifts the
format's 32-bit limits: a field that will not fit is stored as all-ones and
the real value moves into a ZIP64 extra field, with a ZIP64 end of central
directory record and locator ahead of the ordinary one. `write_zip64()`
produces tiny archives that use those structures anyway, which is how the
format is covered without a four gigabyte fixture -- and is what writers
themselves do when streaming, not knowing the final size in advance.

All three places the escaping can happen are covered: the end-of-central-
directory counts and offsets, the per-entry sizes and local header offset, and
both together. A reader handling only one of them fails on real archives. The
fixtures were cross-checked against system `unzip`, which accepts them, so
they are well-formed ZIP64 rather than merely readable by miniz.

The negative controls matter more than the positive ones here, because a
reader that ignored ZIP64 entirely would pass the positive tests. Destroying
the ZIP64 end-of-central-directory signature, or the central directory offset
inside it, both give `zuxlsx_zip_error` -- so those structures are genuinely
being read.

**Characterised, not required: the ZIP64 locator is not consulted.** miniz
finds the record by scanning for its signature rather than by following the
locator, so a locator pointing far past the end of the file changes nothing.
That is permissive rather than wrong, since the record it finds is the right
one, but it means an archive malformed in exactly that way is read rather than
refused. Pinned by a test, because a future miniz that began honouring the
locator would change it silently.

With this, the `unusual-valid/` fixtures that needed a real producer are
covered. Section 17.4's tree as a whole is **not** complete, and this line
used to say it was. As of 2026-09-22 no test builds:

- `invalid/malformed_sheet_xml` or `invalid/malformed_shared_strings` -- a
  malformed worksheet currently returns the rows before the damage with no
  condition (#38);
- `invalid/bad_cell_reference`, `hostile/extreme_row_number` or
  `hostile/extreme_column_number` (#41);
- `hostile/zip_bomb` -- every hand-built archive here is stored, and the
  helper has no DEFLATE writer (section 16; limits are #26).

---

## 18. Fuzz testing

The format is well suited to structure-aware fuzzing.

Instead of only mutating arbitrary bytes:

```text
valid XLSX
   |
   v
unpack ZIP
   |
   v
select component
   |
   +-- workbook.xml
   +-- relationships
   +-- sharedStrings.xml
   +-- styles.xml
   +-- worksheet XML
   +-- ZIP metadata
   |
   v
mutate
   |
   v
repack
   |
   v
zuxlsx
```

### Status, 2026-09-20: built, and it found a process crash

`tools/fuzz/` implements exactly the pipeline above, and it is tier 3 work:
excluded from the build, run by hand rather than on every change, its result
recorded here rather than its runtime repeated.

**The sanitiser is the point, not the mutation.** The package's tests run
inside R, and R is not built with one here or on most machines, so a heap
overflow that does not land on something fatal produces a *passing* test: a
value comes back, it looks plausible, nothing reports the read went out of
bounds. `tools/fuzz/harness.c` drives the same calls `src/zuxlsx.c` makes,
including the accessors the vendored patches add, so the C can be exercised
under AddressSanitizer and UndefinedBehaviorSanitizer with no R in the way.

Structure-awareness is what makes it reach anything. Mutating an `.xlsx` as a
flat byte stream breaks the archive before a parser is reached in almost every
case. Unpacking, mutating one part and repacking keeps the container valid:
measured on a sample run, every mutant opened as an archive and about two
thirds produced cells.

Mutants are generated from `set.seed(index)`, so a finding is reproducible by
its number and no binary has to be kept.

**What it found.** At mutant 2421 of a 3000-run, a single byte flipped in
`xl/_rels/workbook.xml.rels` turned `Id="rId1"` into `Kd="rId1"`. xlsxio read
the now-absent attribute and compared it with `strcasecmp`, which does not
accept NULL, so a `<Relationship>` carrying a worksheet `Type` and no `Id`
dereferenced NULL.

That is a *process crash*, not an error. A 1573-byte workbook ended the R
session with SIGSEGV -- no condition, nothing to catch -- which is precisely
what section 16 says malformed input must never do. Fixed by vendored patch
0007 and regression-tested from a minimal reproducer rather than the mutant.

Upstream xlsxio is affected, and it was verified there rather than assumed:
the 0.2.36 release sources were built separately and crash identically. It is
reported as <https://github.com/brechtsanders/xlsxio/issues/151>. If the fix
is taken upstream, patch 0007 goes away when the vendored release is bumped
past it.

The whole file was audited for the same pattern afterwards. Every other
`XML_Char_icmp` on an attribute result is either NULL-checked first or uses
`XML_Char_icmp_ins`, which handles NULL itself; this was the only one.

Baselines, for comparison against future runs: the 363-file external corpus
reports no sanitiser finding at all, and a 3000-mutant campaign after the fix
reports none either.

## 19. Portability

The design should support:

- Linux
- macOS
- Windows / Rtools

Using static/native libraries supplied by `zuxml` and `zukomp` avoids the main portability problem of trying to link directly against another R package's loaded shared object.

The package should not rely on:

```text
zuxml.so
zukomp.so
```

being loadable by the platform dynamic linker at runtime.

Instead:

```text
zuxml / zukomp
      |
      v
build-time static linkage
      |
      v
zuxlsx shared library
```

This should also make binary R packages easier to relocate.

---

## 20. Licensing

The licenses of all vendored and linked components must remain compatible.

Expected stack:

```text
xlsxio  -> MIT
Expat   -> MIT-style
miniz   -> MIT / public-domain-compatible terms depending on version
```

`zuxlsx` should preserve required license notices for the xlsxio code it vendors.

`zuxml` and `zukomp` remain responsible for the notices associated with their vendored libraries, but redistribution through static linking should still be reviewed when preparing CRAN/package licensing metadata.

### Status, 2026-09-22: reviewed, and done for Expat and miniz

The review happened in #14. Static linking redistributes both libraries, so
`inst/COPYRIGHTS` carries their copyright lines in a section of its own
("Expat and miniz (linked, not bundled)"), and their full licence texts are
installed from `inst/licenses/`. Both files are byte-identical to the
siblings' vendored `COPYING` and `LICENSE` as of 2026-09-22; nothing checks
that they stay so.

Two things remain. `inst/COPYRIGHTS`'s own account of the xlsxio patches is
stale -- it still opens with "two local patches ... Neither is upstream" above
a list of seven (#48). TF-PSA-Crypto (Apache-2.0, taken by zucrypt under
that option of its dual licence) has been redistributed since #64 linked
zucrypt's archive, and got the same treatment in that commit:
`inst/licenses/tf-psa-crypto-LICENSE`, recorded in `inst/COPYRIGHTS`
(section 21d).

---

## 21. Initial implementation scope

Version 0.1 should focus on:

1. Open `.xlsx` ZIP archive using miniz.
2. Enumerate workbook sheets.
3. Parse workbook relationships.
4. Parse shared strings.
5. Stream worksheet XML through Expat.
6. Emit rows and cells.
7. Build an R `data.frame`.
8. Support basic scalar cell types.
9. Support dates/datetimes.
10. Provide clear structured errors.
11. Add a representative interoperability test corpus.

Out of scope initially:

- writing `.xlsx`
- charts
- images
- macros / `.xlsm` manipulation
- pivot tables
- rich formatting preservation
- formula calculation
- legacy `.xls`

Formula cells can expose the cached value and optionally the formula text, but `zuxlsx` should not evaluate formulas.

*The two status blocks below are this list's, not section 21c's. They used to
sit after 21c, where they read as the status of decryption; moved here
unchanged on 2026-09-22, with a correction after them.*

### Status, 2026-09-19: 10 of 11

Done: 1 open the archive, 2 enumerate sheets, 3 parse relationships, 4 parse
shared strings, 5 stream worksheet XML, 6 emit rows and cells, 7 build an R
`data.frame`, 8 basic scalar cell types, 9 dates and datetimes including both
epochs, 10 structured errors.

Partial: 11 the corpus -- `valid/`, `unusual-valid/`, `invalid/` and
`hostile/` are all covered, and the committed workbooks are asserted on
content rather than only on opening. Outstanding are `strict_ooxml.xlsx` and
`zip64.xlsx`, which need a real producer, and the external corpora of 17.1 to
17.3, which remain an open decision.

Known limitations rather than missing items: column building is a post-pass
rather than streaming (section 14), `xlsx_read_cells()` is unimplemented
(section 12), and `zuxlsx_xml_error` and `zuxlsx_type_error` remain unraised
(section 15).

### Status, 2026-09-21: 11 of 11

Item 11 is done too. The corpus question resolved both ways: the shaped cases
of 17.4 are built inside the tests that need them rather than committed
(`test-valid.R`, `test-unusual.R`, `test-malformed.R`, `test-hostile.R`), and
the external corpora of 17.1 to 17.3 are answered by `tools/corpus/` -- 352
Apache POI workbooks, fetched rather than committed, run in CI against a
recorded outcome per file. `strict_ooxml.xlsx` and `zip64.xlsx` no longer need
a real producer: strict OOXML is written by `strict_workbook_parts()` and read
via `0006-strict-ooxml-relationship-types`, and ZIP64 archives have their own
tests.

Of the limitations listed above, only one still holds: column building is
still a post-pass. `xlsx_read_cells()` shipped, and `zuxlsx_xml_error` is
raised with the part and line. `zuxlsx_type_error` is still unraised and
probably always will be -- a column that cannot hold its cells becomes
character rather than failing.

### Correction, 2026-09-22

"11 of 11" overstates item 11. Parts of 17.4's `invalid/` and `hostile/`
trees were never built (17.4e lists them), and item 5, streaming worksheet
XML, streams without noticing when the XML breaks off (#38). The corpus is
363 files rather than 352: 351 `.xlsx`, 11 `.xlsb` and one with no extension.
`zuxlsx_type_error` is now reserved for `col_types` (#27; section 15). What is
left before a release is tracked in `.agents/roadmap.md`, not here.

### 21a. Formats that are not broken files

Two kinds of real spreadsheet reached this reader and were reported as
damage. Both now raise `zuxlsx_unsupported_format_error`, which exists to
separate "zuxlsx cannot read this" from "this file is corrupt".

**Encrypted workbooks.** Password-to-open does not protect a ZIP; it wraps the
package in an OLE2/CFB container, so nothing that opens ZIPs can even see the
workbook. Detected from the eight byte compound-file signature before the file
is handed to the reader, since afterwards the only available answer is
"corrupt archive".

That signature identifies the container, not what is inside it: a legacy .xls
is also OLE2. The original costing said distinguishing the two meant reading
the CFB directory, which is "most of the work of reading a CFB", so the
message named both possibilities rather than guessing.

**Revised 2026-09-20.** That over-costed it. Reading a *stream* out of a CFB
does need the FAT, the miniFAT, the directory tree and the mini stream.
Reading the directory *names* needs the header, the FAT and the directory
chain, and stops there -- no mini stream, no stream contents, no password. It
is roughly 150 lines, and it is enough to tell the two apart: an encrypted
package has `EncryptionInfo` and `EncryptedPackage`, a BIFF workbook has
`Workbook` or `Book`.

So `ole2_kind()` now classifies, and the two formats get different advice.
`zuxlsx_encrypted_error` is a subclass of `zuxlsx_unsupported_format_error`,
so code written against the old behaviour keeps working while code that wants
to prompt for a password can catch the specific class. A container that is
neither still reports as plain OLE2 -- the classifier must not reach for a
better message when it does not have one.

Everything in it is bounds-checked and every walk is bounded, because a
workbook that arrives encrypted is a workbook somebody else produced. The
sector offset is computed in 64-bit so a sector number near 2^32 cannot wrap
into a small valid-looking offset; the directory walk is capped; a FAT chain
pointing at itself terminates; a name length outside 2..64 bytes is refused
before it is used. `test-ole2.R` sweeps truncations at every length through
the header and first sectors, seeded byte corruption, and a deliberately
self-referential FAT.

This does not read an encrypted workbook. It tells the user they have one.

**xlsb.** An `.xlsb` is a genuine OPC package -- a ZIP, with XML content types
and relationships. Only the workbook and worksheet parts differ, holding BIFF12
binary records instead of XML, so xlsxio finds no part of the content type it
wants and the workbook appears to declare no worksheets. Recognised by the
presence of `xl/workbook.bin`, checked only once a workbook has already failed
to declare a worksheet, so a file that reads normally pays nothing.

### 21b. Decryption: deferred, 2026-09-19

Reading an encrypted workbook was costed and deliberately left for later.

It needs four things, and only the last is small: a CFB container reader
(sector chains, FAT and miniFAT, directory tree -- 600 to 900 lines, of which
the directory-name subset is now written, see 21 above);
AES-128 and AES-256 in ECB and CBC, plus SHA-1 and SHA-512, none of which this
package links today; both schemes, since standard encryption (Office 2007,
AES-128 ECB, SHA-1) and agile encryption (Office 2010 onward and the default
since 2013, usually AES-256 CBC with SHA-512) share nothing but a container;
and the glue that hands the decrypted bytes to miniz. Roughly 2000 to 2500
lines.

The obstacle is section 3 rather than the size. Depending on the `openssl` R
package would require system libssl and contradict the no-system-dependency
premise outright, so the consistent route is a fourth sibling -- `zucrypt`,
vendoring a small AES and SHA the way `zuxml` vendors Expat -- which roughly
doubles the surface of the project.

Three consequences worth recording. Decryption cannot stream: the whole
package must be decrypted before the ZIP is readable, so section 9's promise
would need qualifying for encrypted files. A password passed from R cannot be
wiped, since R strings are immutable and may be copied or cached, which is
documentable rather than fixable. And correctness needs known-answer vectors
for AES and SHA, because "it decrypted something" proves nothing.

Of the three main R readers -- readxl, openxlsx and openxlsx2 -- none supports
this, and all three fail less informatively than detection alone achieves. If
it is built, agile should come first, since that is what current Excel writes.

### 21c. Decryption: agile only, 2026-09-20

The costing above has been overtaken on two points, and the scope is now
decided: **agile encryption only. Standard encryption is out of scope.**

**The crypto is no longer an obstacle.** `zucrypt` exists, vendors
TF-PSA-Crypto, and publishes exactly the primitives this needs through a
static archive with no runtime dependency -- which is the route section 3
demanded and the reason that package was written. A 60-line R prototype using
only its public functions decrypted `tests/testthat/fixtures/ole2/
two-sheets-encrypted.xlsx` to a byte-exact match of the known plaintext, and
rejected a wrong password through the verifier. Nothing is missing from it.

**Agile only.** Standard encryption (Office 2007: AES-128, ECB, SHA-1) shares
nothing with agile but the container, so supporting it is a second
implementation rather than a variation on the first. Agile has been Excel's
default since 2013. A standard-encrypted file will be recognised and refused
with a message naming the scheme, not decrypted -- and refusing it explicitly
is the point, because the alternative is deriving a key with the wrong
algorithm and reporting a wrong password.

The two are told apart by the eight-byte prefix on `EncryptionInfo`: agile is
version 4.4 with flags `0x40`, which is `04 00 04 00 40 00 00 00` and is what
the real fixture carries. Anything else is not agile.

What remains, in order:

1. **CFB stream reading.** The gap. Section 21's classifier reads directory
   *names*; reading *contents* needs the FAT chain walk, the miniFAT and the
   mini stream, and the root entry's mini-stream container. `EncryptionInfo`
   is 1441 bytes in the real fixture, so it lives in the mini stream and
   there is no avoiding that path. 250 to 400 lines on top of what exists,
   and it needs the same hostile-input treatment -- this is the layer whose
   allocation bug made msoffcrypto-tool write corrupt files.
2. **Parsing `EncryptionInfo`.** XML, and this package already links `zuxml`,
   so it is parsing rather than a new dependency. Check the version prefix
   first and refuse anything that is not agile.
3. **Derivation and the segment loop, in C.** Straightforward once 1 and 2
   exist. `zucrypt`'s incremental hash and explicit CBC chaining state were
   built for this shape.
4. **Verifying payload integrity** before any plaintext reaches the reader.
   Agile's descriptor carries an encrypted HMAC key and value in its
   `dataIntegrity` element (the real fixture has one, beside
   `hashAlgorithm="SHA512"` and `spinCount="100000"`); a package that fails
   the check is an integrity error, reported
   as such, not a workbook to parse. `zucrypt`'s design section 9 requires
   this and `zucrypt` provides HMAC. *(Added 2026-09-22: the list originally
   went straight from derivation to parsing.)*
5. **Handing the plaintext to xlsxio**, via `xlsxioread_open_memory()`, which
   the vendored xlsxio already provides under `USE_MINIZ` (through
   `mz_zip_reader_init_mem()`); `zucrypt`'s design section 9 records the same
   choice. *(Section 9 here does not settle it, as this item used to say.)*
   The classifiers in `src/zuxlsx.c` -- `ole2_kind()`, `file_is_xlsb()`,
   `first_malformed_part()` -- take a path, so they need memory counterparts
   first; that is #25.

**Not yet designed, and needed before #22 is built** (added 2026-09-22):

- **The API.** Which functions take a password, and how. `zucrypt`'s design
  sketches `read_xlsx(path, password = )`; every reader and `xlsx_sheets()`
  would need the same argument.
- **The password's encoding.** Agile derives from the UTF-16LE form of the
  password, converted without normalisation or truncation (`zucrypt` design
  section 9); an R string is UTF-8 or native, so the conversion is this
  package's.
- **Caps before expensive work:** on the spin count, on the descriptor's size
  and on the decrypted package's size, set with the other limits of #26.
- **After decryption the package is still checked.** POI's corpus holds
  `protected_passtika.xlsb`, an encrypted `.xlsb`; decrypting it must end in
  `zuxlsx_unsupported_format_error`, not in "declares no worksheets".
- **Licensing:** TF-PSA-Crypto becomes redistributed code (section 20).
- **Release order:** `zucrypt` must be on CRAN before a zuxlsx release that
  links it. *(This is why decryption was first put in 0.2.0; the revision
  below moves it into 0.1.0, with zucrypt's release as the blocker.)*

*Settled, 2026-09-29, by sections 21d to 21g:* the API is `password =` on all
five readers; the password is converted to UTF-16LE in C, strictly; the spin
count is capped at the specification's 10,000,000, and the lower, configurable
caps on it and on the decrypted size are #26's; an encrypted `.xlsb` and a
broken part inside the plaintext are diagnosed as such, because the
classifiers now take a buffer as well as a path; TF-PSA-Crypto's licence is
installed (section 20). Of the five steps above, 1 to 3 and 5 are done and 4
(the HMAC) runs before any plaintext exists; #25 is now only the public
read-from-memory API. What decryption still hands to the roadmap's Stage 8:
#26, #45, and #68 (each read decrypts twice, section 21g).

**The conflict with `zucrypt`, resolved on its side.** `zucrypt`'s design
section 13 planned a Standard (AES-ECB, SHA-1) integration to follow this
one, and its CLAUDE.md justifies AES-ECB as existing for Office
compatibility. Agile never uses ECB, and Standard is out of scope here, so
that ECB has no consumer; pedrobtz/zucrypt#29 removes it.

**The spin loop must be in C.** The real file specifies 100000 iterations. In
R that measured 0.74 s, at 7.4 microseconds per iteration -- almost entirely
`.Call` overhead, since the hash itself is nanoseconds. In C it is a few
milliseconds. In R every open would feel broken.

**On proving it correct.** That the prototype reproduces the plaintext shows
the parameters were read correctly; it does not show the scheme is right,
because the prototype and `zucrypt`'s known-answer tests share an
implementation. The independent check is that `msoffcrypto-tool` produced the
fixture and decrypts it to the same bytes. Keep that cross-check in the suite;
it is the only part of this that is genuinely independent.

The three consequences recorded in 21b stand unchanged: decryption cannot
stream, a password passed from R cannot be wiped, and known-answer vectors are
what make correctness meaningful rather than "it decrypted something".

**Revised 2026-09-29: the order, and the release.** Password-protected
workbooks ship in 0.1.0, after zucrypt 0.1.0 reaches CRAN, rather than in a
later release. Step 3 comes first, because zucrypt freezes its ABI 1 on the
code that calls it (pedrobtz/zucrypt#43); steps 1, 2 and 4 do not call zucrypt
and follow. #25 (reading from memory), #26 (limits) and #45 (fuzzing this
package's own C) are prerequisites for shipping it.

### 21d. Step 3, the decryption core: done, 2026-09-29

`src/agile.c` is the core, over `libzucrypt.a`, and step 3's test is met:
given the `EncryptionInfo` parameters, it decrypts
`two-sheets-encrypted.xlsx` to exactly the bytes msoffcrypto-tool encrypted.
The parameters are read in R for now, by `tests/testthat/helper-ole2.R`,
which reads CFB stream contents (FAT, miniFAT, mini stream) and the XML by
pattern -- test code only, and the specification for steps 1 and 2 in C.
`agile_decrypt()` in `R/decrypt.R` is the R entry point, and is internal: no
exported function reaches it until the reader finds the two streams itself.

**Linking.** `LinkingTo: zucrypt` and a third `lib_dir()` in `configure`, in
the same shape as the other two; no define is needed, since `zucrypt.h` names
no backend type. zucrypt's symbols stay local to `zuxlsx.so` (its archive is
compiled with hidden visibility), and zucrypt's own namespace can be loaded
alongside -- two private copies of the backend, which do not interfere.
TF-PSA-Crypto's Apache-2.0 licence is installed as
`inst/licenses/tf-psa-crypto-LICENSE` and recorded in `inst/COPYRIGHTS`.
`xlsx_info()` reports its version, from a call into the archive.

**The backend's lifetime** belongs to the DLL: `zuc_init()` in
`R_init_zuxlsx()` and `zuc_shutdown()` in `R_unload_zuxlsx()`, which
`.onUnload` makes run. Not per call: every decryption would pay for it, and
nothing gains. A failed `zuc_init()` is remembered rather than raised, since
`R_init_` must not longjmp; decryption then reports `ZUC_ERR_NOT_READY` and
`xlsx_info()` reports `NA`.

**No R below the `.Call`.** `agile.c` includes no R header. Every zucrypt
handle is created and freed within one call, and every buffer that held key
material -- the password as UTF-16, each hash in the chain, the derived keys,
the intermediate key, the HMAC key -- is wiped with `zuc_secure_zero()` on
every path out. The output vector is allocated before the core runs, at the
size the ciphertext can back, so R's allocator never runs while a key is
live. The core has no interrupt check: the spin count is capped (below), so
the longest possible run is about seven seconds.

What the four items #22 found missing from 21c now say:

1. **dataIntegrity is verified before plaintext exists.** The order is
   verifier, then HMAC over the ciphertext, then the segment loop; a file
   that fails either check has had nothing decrypted. The HMAC covers the
   whole `EncryptedPackage` stream *including* its eight-byte length, which
   is what msoffcrypto-tool computes and what [MS-OFFCRYPTO] 2.3.4.14 says,
   so a length altered to a smaller, still-consistent value is caught, and
   so are trailing bytes.
2. **The password is UTF-16LE**, converted in C from UTF-8 that R has already
   made UTF-8 and validated. The C decoder is strict anyway -- overlong forms,
   encoded surrogates and code points past U+10FFFF are refused, never
   repaired, since a repaired password is a different password -- and a
   character outside the BMP becomes a surrogate pair. A second fixture,
   `two-sheets-encrypted-utf16.xlsx`, has the password `zü✓🔑` to prove it.
3. **A `password =` argument** is not added yet: it arrives with step 4, when
   the reader can use it. The note it needs is in `R/decrypt.R` already --
   the password cannot be wiped, because R strings are immutable and may
   have been copied before they arrive.
4. **Refusing standard encryption by name** is step 2's, since the version
   prefix is in `EncryptionInfo`. The core does its share: it refuses by name
   any cipher but AES, any chaining but CBC, and any hash but SHA-1 and
   SHA-2, before looking at a single size.

**Conditions**, provisional until the `password =` API settles them, and
reachable only through the internal function today:

| Class | Raised when |
| --- | --- |
| `zuxlsx_password_error`, under `zuxlsx_encrypted_error` | the verifier does not match |
| `zuxlsx_integrity_error` | the HMAC does not match, or the parameters or package are inconsistent |
| `zuxlsx_unsupported_format_error` | a well-formed description of an algorithm this does not implement |

A wrong password sits under `zuxlsx_encrypted_error` so one handler covers
"needs a password" and "that one was wrong". An unsupported algorithm does
not, because no password will help and a handler that prompts for one must
not see it. A wrong password and a damaged verifier are indistinguishable by
construction, and the message says so; a damaged intermediate key is not,
because the verifier passes and the HMAC then fails.

**Parameters are checked before use**, and a size that contradicts the named
algorithm is malformed rather than a hint to try another: block size 16, key
bits 128, 192 or 256, hash size equal to the named hash's, salt size
1..65536 and equal to the salt's length, every encrypted field whole blocks
and long enough for what it decrypts to, and the declared plaintext length
no longer than the ciphertext present can back -- checked before allocating.

**The spin count is capped at 10,000,000**, the limit [MS-OFFCRYPTO] 2.3.4.10
sets. That is the specification rather than a policy, and it bounds a hostile
file at about 7 seconds; a lower configurable cap, and one on the decrypted
size, are #26's. The fixture's 100000 costs 70 ms in all, at 0.70 us per
iteration against OpenSSL's 0.50 us for one SHA-512 of the same 68 bytes.

### 21e. Step 1, reading CFB streams: done, 2026-09-29

`src/cfb.c` reads a stream's contents out of a CFB container held in memory:
header, DIFAT (the header's 109 entries and any DIFAT sectors after them),
FAT, directory, miniFAT and the mini stream in the root entry's chain,
versions 3 and 4. Like `agile.c` it is plain C with no R header, and the
`.Call` wrapper does no R allocation while the container is open; the stream
buffers it copies from afterwards belong to an external pointer, so an
allocation failure part way through cannot leak them. `cfb_streams()` in
`R/cfb.R` is internal, like `agile_decrypt()`.

It works over a buffer rather than a `FILE *`, unlike `ole2_kind()`, because
decryption needs the whole package in memory regardless -- 21b's "decryption
cannot stream" -- and because #25 wants reading from memory anyway.
`ole2_kind()` kept reading only the header and directory from the file,
which is what a classifier should cost; replacing it with this reader was
left as a decision for #25.

**Update, 2026-10-28: replaced.** The review of 6327d52 (#89) found that the
two readers disagreed. `ole2_kind()` consulted only the header's 109 DIFAT
entries, sized the file with a `long` from `ftell` (32 bits on Windows), and
counted streams inside a storage, while `cfb.c` follows DIFAT sectors, works
in 64 bits and looks at the root only. A large encrypted workbook could
therefore be classified as "some other OLE2 document" although it could be
decrypted, and streams in a storage were "needs a password" without one and
unsupported with one. `resolve_source()` now reads an OLE2 file once and
`ole2_classify()` asks `cfb_open()` and `cfb_has_stream()`; the same bytes
are then decrypted. Reading the whole container to classify it costs memory
only for OLE2 files, which is never the normal path. Making the switch
showed that `tools/make-ole2.R` wrote `ENDOFCHAIN` where [MS-CFB] wants
`NOSTREAM` for an absent sibling or child, which a reader that follows the
tree refuses; the generator is fixed and its fixtures regenerated, and every
file in `fixtures/ole2/` is now pinned in `SHA256SUMS`, which
`tools/vendor/verify` checks (#83).

Both places that open the file directly, the signature check and
`read_file()`, go through `zuxlsx_fopen_utf8()` in `src/utf8file.c`, which
converts the UTF-8 path to UTF-16 and calls `_wfopen` on Windows as miniz
did, and zuarchive now does, for the archive (#90). It is its own translation unit because
`<windows.h>` and R's headers do not mix.

Where it is stricter than some readers, deliberately:

- **Streams are found by walking the root's child tree** (2.6.4), not by
  scanning every entry. `Version` and `DataSpaceMap` exist in every
  encrypted workbook, inside the `\006DataSpaces` storage; a scan would find
  them at the root, and would find an `EncryptedPackage` planted in a
  storage just as readily. The walk visits each entry once, however the
  sibling ids loop.
- **A name at the root twice is malformed.** [MS-CFB] forbids it, and
  choosing one would be guessing which the producer meant.
- **A chain that revisits a sector is malformed**, in the FAT and in the
  miniFAT. Bounding the walk by the sector count is not enough: a stream
  that needs twenty sectors can point its first at itself and be read as
  one sector twenty times without the walk ever growing long.
- **A stream's size must be backed by its chain** before anything is copied,
  and can never exceed the buffer, so the allocation is bounded by the
  input rather than by the file's word for it.
- **A sector the buffer does not wholly contain is unreadable.** A truncated
  final sector is not zero-padded, as olefile does; a stream needing it is
  malformed.
- The header's fixed fields are checked -- version and sector shift
  agreeing, byte order, mini sector shift, the 4096-byte cutoff -- and a v3
  size's high 32 bits are ignored, as 2.6.3 requires, while a v4 size is 64
  bits.

The test containers are built in the test, by `cfb_build()` in
`tests/testthat/helper-cfb.R`: a spec-shaped writer covering what no
committed fixture does -- version 4, a DIFAT sector (a 7.3 MB stream), and
streams of every size class either side of the mini stream cutoff. The C is
checked against it and against `helper-ole2.R`'s reader, written
separately. `tools/make-ole2.R`'s synthetic fixtures are *not* valid input
here and are not used: its writer puts small streams in regular sectors,
which [MS-CFB] does not allow, because it only ever needed the directory.

Under ASan and UBSan, outside R: every truncation of four containers (the
two real fixtures, a built v3 and v4) and 160,000 randomly damaged copies,
with no report. The proper fuzzer is #45's.

**Update, 2026-12-03: replaced by zuarchive's reader.** `src/cfb.c` is gone.
zuarchive's Compound File reader is adapted from it, keeps every rule
above, and is fuzzed and tested in zuarchive (its roadmap Stage 4), now
zukomp's archive layer (section 5's update of 2026-12-30).
`src/archive.c` keeps the `cfb_open()` / `cfb_has_stream()` /
`cfb_stream()` interface over it. zuarchive names a stream by its path from
the root entry and compares it exactly; `find_at_root()` in `archive.c`
finds a root-level stream by name with ASCII case folded, as [MS-CFB] 2.6.4
compares names, and two such streams at the root are still malformed.

One behaviour changed. A root child tree whose sibling ids loop was walked
around by `cfb.c`, which visited each entry once; zuarchive refuses the
container as malformed, so such a workbook is now
`zuxlsx_integrity_error` (the test in `test-cfb.R` says so). [MS-CFB] 2.6.4
requires the tree to be a red-black tree, which a cycle is not, so the file
is malformed by the specification and zuarchive's check was not loosened.

The synthetic `encrypted-agile.xlsx` from `tools/make-ole2.R` is refused by
both readers alike: its `EncryptionInfo` is under 4096 bytes and so belongs
in the mini stream, and the generator puts it in regular sectors. No test
reads that stream.

### 21f. Step 2, parsing EncryptionInfo: done, 2026-09-29

`src/encinfo.c` reads the `EncryptionInfo` stream into the same
`agile_params` the core takes, and `C_decrypt_ole2()` now runs steps 1 to 3
in one call: container bytes and a password in, the plaintext package out.
`decrypt_ole2()` in `R/decrypt.R` is its internal R entry point; step 4 --
handing the result to xlsxio, and a `password =` argument -- is what exposes
it.

**The version prefix is read before any XML**, and decides: 4.4 is agile;
2.2, 3.2 and 4.2 are standard encryption; 3.3 and 4.3 are extensible; any
other is unknown. Each non-agile scheme gets its own status and a message
naming it, all `zuxlsx_unsupported_format_error` and none
`zuxlsx_encrypted_error`, since no password will help. This is #22's fourth
missing item: standard encryption refused by name. Agile's reserved flags
must be exactly `0x40`, as 2.3.4.10 fixes them.

**Expat, in namespace mode.** Elements are matched as `uri|local`, never by
prefix: a producer may bind the encryption namespace to any prefix, or the
password namespace as a default on the element, and the result is the same.
Patch 0002 fixed exactly that prefix mistake in xlsxio. The document element
must be `<encryption>` in the encryption namespace; `keyData`,
`dataIntegrity` and `keyEncryptors` are recognised only as its children, and
the password `encryptedKey` only inside a `keyEncryptor` whose `uri` is the
password key encryptor's. A certificate-only file is its own status, since it
is well formed and simply cannot be opened with a password. Two `keyData`,
two `dataIntegrity` or two password keys are malformed rather than a choice.
Unknown elements and attributes are ignored, as the schema is extensible.

**A DOCTYPE is refused outright**, internal subset or not, through a
start-DOCTYPE handler that stops the parser. zuxml's Expat already treats
every entity beyond the five built-ins as an error (`XML_GE 0`); this makes
the refusal explicit and independent of that build choice.

**Values are parsed, not judged.** Counts are decimal digits only, at most
`INT_MAX`; base64 is strict RFC 4648, whole quanta, padding only at the end.
Anything else becomes `NA` or `NULL`, and `agile_decrypt()` -- which checks
every parameter anyway -- reports the file as malformed. One place decides
what is acceptable, whichever parser supplied the values.

The C parser is checked against `helper-ole2.R`'s on both fixtures with
`identical()`, and every other case rewrites the fixture's descriptor and
repacks it with `cfb_build()`. Under ASan and UBSan, linked to zuxml's Expat
archive: every truncation of the stream and 100,000 randomly damaged or
spliced copies, with no report.

### 21g. Step 4, `password =` on the readers: done, 2026-09-29

All five readers -- `xlsx_read()`, `xlsx_cells()`, `xlsx_rows()`,
`xlsx_stream_cells()` and `xlsx_sheets()` -- take `password = NULL`. With no
password nothing changes: an encrypted package is still reported, now with a
message that says to pass one. With a password, `resolve_source()` in
`src/zuxlsx.c` reads the file into C memory, runs steps 1 to 3
(`decrypt_package()`), and the reader opens the plaintext with
`xlsxioread_open_memory()`, which patch 0001 already implements on
`mz_zip_reader_init_mem()`. No patch was needed.

`resolve_source()` reports a cryptographic backend failure as a C
`zuc_status`, and each entry point turns it into the condition's detail with
`source_detail()`. It handed back a `SEXP *` at first, and rchk cannot follow
a `SEXP` whose address is taken: it skipped the variable in all four entry
points and called its own result incomplete (found 2026-10-28, when CI moved
onto r-actions).

**The plaintext never becomes an R object and never touches the disk.** It
lives in `malloc`'d memory owned by an external pointer whose finalizer wipes
it with `zuc_secure_zero()` before freeing it, and each reader disposes of
it explicitly as soon as the reader is closed. miniz reads it in place, so it
must outlive the reader. Three of the readers close the reader before any R
allocation, so that holds by construction. `xlsx_stream_cells()` keeps the
reader open across R callbacks, so there the plaintext moves into
`reader_handle` and one finalizer closes the reader and *then* wipes the
buffer -- two finalizers would run in no guaranteed order. This answers 21b's
"decryption cannot stream": the package is decrypted whole, into memory the
package controls and clears, and the worksheet is then streamed from it as
usual.

**The failure diagnostics look inside the plaintext.** `file_is_xlsb()` and
`first_malformed_part()` take a buffer as well as a path, so an encrypted
`.xlsb`, or an encrypted package whose `xl/workbook.xml` is broken, is
reported as exactly that. The container is classified before any
decryption, which is right: it is asking about the container.

**Policy.** A password is ignored for a workbook that is not encrypted, and
changes nothing for a legacy `.xls` or an unrecognised OLE2 container. A
wrong password is `zuxlsx_password_error` from every reader, a subclass of
`zuxlsx_encrypted_error`; the two classes and `zuxlsx_integrity_error` are
now reachable from exported functions and documented in
`?"zuxlsx-conditions"`, so their provisional status in 21d ends here.

**Hash and key sizes.** The committed fixtures are SHA-512 with AES-256. The
tests' `agile_encrypt()` takes `hash` and `key_bits`, and every combination
the decryptor accepts -- SHA-1, SHA-256, SHA-384, SHA-512 with 128, 192 and
256-bit keys -- round-trips, including those where the hash is shorter than
the key and the derived key is padded with 0x36 (#82). That encryptor reads
the same specification the decryptor does, so an independently produced
SHA-1/AES-128 workbook is still wanted as a fixture.

**The plaintext on an unwind.** `xlsx_stream_cells()` calls R while the
decrypted package is open. The callback now runs under `R_UnwindProtect`,
whose cleanup closes the reader and wipes the plaintext as the stack
unwinds, rather than at whatever GC next runs the finalizer (#80). Shared
strings and Expat's buffers are freed by xlsxio without being wiped; the
"wiped when the read ends" claim is about the package, not every copy of a
cell's text.

**Known cost: two decryptions per read** (accepted for 0.1.0 on
2026-10-28, #107, milestone v0.1.1). `resolve_sheet()` lists the
worksheets through `C_xlsx_sheets` before every read, to check a name or map
a position, and each call decrypts. On the fixture that is 140 ms instead of
70, almost all of it the spin loop. Resolving the sheet in C, in the same
call that reads it, removes it; that is #68, not part of this.

**Testing.** The msoffcrypto-tool fixtures prove every reader returns
exactly what it returns for the plaintext. `agile_encrypt()` in
`tests/testthat/helper-agile.R` builds encrypted workbooks of any content
from zucrypt's R functions -- not independent of the decryptor, so it proves
plumbing, never the scheme -- which reaches an encrypted `.xlsb`, a broken
part, a package that is not a ZIP, one spanning many segments, and the
callback reader holding the plaintext while R code errors.

---

## 22. Design rationale

The core design is intentionally small:

```text
           zuxlsx
              |
            xlsxio
          /         \
       Expat        miniz
         ^            ^
         |            |
       zuxml        zukomp
```

Advantages:

- no additional system XML dependency
- no additional ZIP dependency
- no minizip requirement
- no duplicated vendoring of Expat/miniz in source
- simple streaming architecture
- compact native dependency graph
- reusable `zu*` package ecosystem
- static/native linking keeps runtime behavior simple
- natural path toward fuzzing and hardening

The main adaptation cost is replacing xlsxio's minizip/libzip ZIP backend with a thin miniz backend.

That is preferable to introducing another ZIP implementation solely to satisfy xlsxio's existing API.

### Status, 2026-09-22: the adaptation cost was not the ZIP backend

The ZIP backend was one patch of seven. The other six are not adaptation but
correction and extension of the OOXML logic xlsxio was vendored to supply:
0002, 0006 and 0007 fix how relationships are resolved (a namespace prefix,
the strict namespace family, a NULL dereference); 0003 and 0004 add styles
parsing, cell types and the date epoch, which upstream never had; 0005
replaces member lookup outright. Only 0007 is plausibly going upstream
(brechtsanders/xlsxio#151), so this is a fork carried as patches, and every
upstream bump is a rebase of all seven.

What xlsxio still contributes is the worksheet state machine, the
shared-string loader and the relationship walk, and the worksheet state
machine is where the open defects are: it ends a malformed sheet like a clean
one (#38), pads skipped rows in a way `read_xlsx()` misreads (#40), and
accepts any coordinate (#41). Those are Stage 8 of `.agents/roadmap.md`, to
be fixed before 0.1.0 by patch or in `src/zuxlsx.c`.

**Decision trigger, recorded rather than taken.** Replace xlsxio's worksheet
parser with one written in this package directly against Expat and miniz --
keeping xlsxio's workbook, relationship and shared-string code -- when either
the patch set reaches ten, or an upstream xlsxio release is the first whose
patches do not apply cleanly. Until then vendoring stays the cheaper choice.

---

## 23. Summary

`zuxlsx` should be a thin R-oriented XLSX reader built from three layers:

```text
xlsxio
  -> understands OOXML / XLSX

zuxml
  -> provides Expat headers and native implementation

zukomp
  -> provides miniz headers and native implementation
```

`zuxlsx` declares:

```text
LinkingTo:
    zuxml,
    zukomp
```

and links the native libraries supplied by those packages into `zuxlsx` at installation time.

The resulting package has a self-contained native reader based on:

```text
XLSX ZIP
  -> miniz
  -> Expat
  -> xlsxio
  -> R column builders
```

This keeps the implementation small while reusing the existing `zu*` native-library ecosystem.

---

## Position in the `zu*` family (reviewed 2026-09-22)

This table is identical in all five repositories' design documents. Change it in all five
together, or not at all.

| | zukomp | zuxml | zucrypt | zuxlsx | zuhttp |
|---|---|---|---|---|---|
| Role | provider | provider | provider | consumer | standalone |
| R prefix | `komp_` | `xml_` | `crypt_` | `read_xlsx()`, `xlsx_` | `zu_` |
| Info function | `komp_info()` | `zuxml_info()` | `crypt_info()` | `zuxlsx_native()` ([zuxlsx#46](https://github.com/pedrobtz/zuxlsx/issues/46)) | `zu_info()` |
| Root condition class | `zukomp_error` | `zuxml_error` | `zucrypt_error` | `zuxlsx_error` | `zu_error` ([zuhttp#19](https://github.com/pedrobtz/zuhttp/issues/19)) |
| Public C prefix | `zu_` / `ZU_` | `zux_` / `ZUX_` | `zuc_` / `ZUC_` | none | none — but the internal C code uses `zu_` and collides with `zukomp.h` ([zuhttp#15](https://github.com/pedrobtz/zuhttp/issues/15)) |
| Registered table | `zukomp_get_api(version)` via `zukomp-r.h` | `zuxml_api_v2` via `ZUXML_DEFINE_API_GET` in `zuxml.h` ([zuxml#36](https://github.com/pedrobtz/zuxml/issues/36)) | `zucrypt_get_api(version)` via `zucrypt-r.h` | — | — |
| Table consumers today | none (fixture `tools/zukomptest`) | none (no fixture) | none (fixture `tests/consumer/zucrypttest`) | — | — |
| Static archive | `lib${R_ARCH}/libzukomp.a` + `miniz.h` | `lib/libzuxml.a` + `expat.h`, `expat_external.h` | `lib/libzucrypt.a` + `zucrypt.h` | — | — |
| Archive consumers today | zuxlsx (miniz ZIP reader only); fixture `tools/zukomplink` | zuxlsx (xlsxio); fixture `tools/zuxmltest` | none; zuxlsx 0.2.0 agile decryption ([zuxlsx#22](https://github.com/pedrobtz/zuxlsx/issues/22)); no fixture package ([zucrypt#32](https://github.com/pedrobtz/zucrypt/issues/32)) | — | — |
| Upstream licence installed | `licenses/miniz-LICENSE` | no ([zuxml#42](https://github.com/pedrobtz/zuxml/issues/42)) | no ([zucrypt#33](https://github.com/pedrobtz/zucrypt/issues/33)) | Expat's and miniz's in `inst/licenses/`; xlsxio's not ([zuxlsx#62](https://github.com/pedrobtz/zuxlsx/issues/62)) | no: vendored picohttpparser and uriparser ([zuhttp#52](https://github.com/pedrobtz/zuhttp/issues/52)); zlib and TLS are system libraries |
| Symbols hidden (`$(C_VISIBILITY)`) | no ([zukomp#34](https://github.com/pedrobtz/zukomp/issues/34)) | no ([zuxml#39](https://github.com/pedrobtz/zuxml/issues/39)) | yes, audited | no | no ([zuhttp#15](https://github.com/pedrobtz/zuhttp/issues/15)) |
| r-actions pin | commit, v1.7.0 | mostly floating `@v1` ([zuxml#39](https://github.com/pedrobtz/zuxml/issues/39)) | commit, v1.9.0 | not used ([zuxlsx#44](https://github.com/pedrobtz/zuxlsx/issues/44)) | coverage only, `@v1` ([zuhttp#18](https://github.com/pedrobtz/zuhttp/issues/18)) |
| `Depends: R` | 4.0 | 4.1 | 4.1 | 4.1 | 3.5 |

**Relationships, as decided rather than as hoped:**

- **zuhttp consumes no sibling in 0.x.** Compression is system zlib (zuhttp D-7, accepted
  2026-09-07). Pin digests come from the TLS backend: OpenSSL computes them today, and
  macOS and Windows refuse pins until SubjectPublicKeyInfo extraction lands
  ([zuhttp#4](https://github.com/pedrobtz/zuhttp/issues/4), [zuhttp#12](https://github.com/pedrobtz/zuhttp/issues/12)). zuxml could at most
  be a `Suggests:` for a future `zu_resp_xml()`. So zukomp's criterion 11 is deferred beyond 0.1.0
  ([zukomp#32](https://github.com/pedrobtz/zukomp/issues/32)), and zucrypt's hope of a
  table-mode consumer in zuhttp ([zucrypt#14](https://github.com/pedrobtz/zucrypt/issues/14))
  has no taker today.
- **zuxlsx is the only real consumer in the family**, and it consumes archives only: zuxml's
  Expat and zukomp's miniz ZIP reader now, and zucrypt's primitives for agile decryption in
  0.2.0. None of zukomp's codec registry, stream driver or `max_output`/`max_ratio` limits
  reaches zuxlsx. Standard (ECB) encryption is out of scope there, so zucrypt's ECB has no
  consumer ([zucrypt#29](https://github.com/pedrobtz/zucrypt/issues/29)).
- **No sibling uses any registered table.** All three tables are proven only by fixtures (or,
  for zuxml, not at all). That is an argument for keeping each table small and marked as the
  part most likely to change before a first consumer exists.
- **An archive fix reaches a consumer only when the consumer is rebuilt.** A security bump
  in Expat, miniz or TF-PSA-Crypto therefore means re-releasing zuxlsx too
  ([zuxlsx#15](https://github.com/pedrobtz/zuxlsx/issues/15)).

**Convergence targets** (each tracked where the change has to happen):

- Archives install under `lib${R_ARCH}`, with the upstream licence under `licenses/` and every
  `file.copy()` checked, as zukomp does ([zuxml#42](https://github.com/pedrobtz/zuxml/issues/42),
  [zucrypt#33](https://github.com/pedrobtz/zucrypt/issues/33)).
- Table resolvers follow `zukomp-r.h`: a pure-C99 `<pkg>.h` with an R-only `<pkg>-r.h`, a
  union cast of `DL_FUNC`, lazy resolution, and NULL on a version mismatch.
- Only `R_init_<pkg>` is exported from each shared object.
- Each consumer shape has one fixture package under `tools/` that runs on all three OSes.
  A plain `main()` does not count ([zucrypt#32](https://github.com/pedrobtz/zucrypt/issues/32)).
- Providers that zuxlsx tracks at `@main` build zuxlsx in CI
  ([zukomp#35](https://github.com/pedrobtz/zukomp/issues/35), [zuxml#39](https://github.com/pedrobtz/zuxml/issues/39)).
- `main` carries a `.9000` development version between releases, so a consumer can test a
  version instead of probing for files.
- **CRAN order:** zuxml and zukomp first, then zuxlsx 0.1.0. zucrypt must reach CRAN before
  zuxlsx 0.2.0 (decryption). zuhttp is independent.
