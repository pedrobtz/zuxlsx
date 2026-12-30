# xlsx_read(): the column builders of design section 14, and the epoch
# handling of section 11.

test_that("a column takes the type its cells support", {
  path <- withr::local_tempfile(fileext = ".xlsx")
  write_workbook(path, styled_workbook_parts(list(
    c(txt("A1", "n"), txt("B1", "b"), txt("C1", "s"), txt("D1", "empty")),
    c(num("A2", 1), '<c r="B2" t="b"><v>1</v></c>', txt("C2", "x")),
    c(num("A3", 2.5), '<c r="B3" t="b"><v>0</v></c>', txt("C3", "y"))
  )))

  out <- xlsx_read(path)
  expect_identical(out$n, c(1, 2.5))
  expect_identical(out$b, c(TRUE, FALSE))
  expect_identical(out$s, c("x", "y"))
  # A column with no cells at all is logical NA, which promotes to anything.
  expect_identical(out$empty, c(NA, NA))
})

test_that("a column mixing types becomes character", {
  path <- withr::local_tempfile(fileext = ".xlsx")
  write_workbook(path, styled_workbook_parts(list(
    c(txt("A1", "mixed")),
    c(num("A2", 1)),
    c(txt("A3", "two"))
  )))

  expect_identical(xlsx_read(path)$mixed, c("1", "two"))
})

test_that("a cell error makes its column character rather than being dropped", {
  path <- withr::local_tempfile(fileext = ".xlsx")
  write_workbook(path, styled_workbook_parts(list(
    c(txt("A1", "v")),
    c(num("A2", 1)),
    c('<c r="A3" t="e"><v>#N/A</v></c>')
  )))

  expect_identical(xlsx_read(path)$v, c("1", "#N/A"))
})

test_that("blank cells keep their row alignment", {
  # The gap in the middle of one column must not pull the rows below it up.
  path <- withr::local_tempfile(fileext = ".xlsx")
  write_workbook(path, styled_workbook_parts(list(
    c(txt("A1", "a"), txt("B1", "b")),
    c(num("A2", 1), num("B2", 10)),
    c(num("A3", 2)),
    c(num("A4", 3), num("B4", 30))
  )))

  out <- xlsx_read(path)
  expect_identical(out$a, c(1, 2, 3))
  expect_identical(out$b, c(10, NA, 30))
})

test_that("col_names = FALSE keeps the first row as data", {
  path <- withr::local_tempfile(fileext = ".xlsx")
  write_workbook(path, styled_workbook_parts(list(c(num("A1", 1)), c(num("A2", 2)))))

  out <- xlsx_read(path, col_names = FALSE)
  expect_named(out, "X1")
  expect_identical(out$X1, c(1, 2))
})

test_that("duplicate and missing header names are made unique", {
  path <- withr::local_tempfile(fileext = ".xlsx")
  write_workbook(path, styled_workbook_parts(list(
    c(txt("A1", "x"), txt("B1", "x"), txt("D1", "z")),
    c(num("A2", 1), num("B2", 2), num("C2", 3), num("D2", 4))
  )))

  # Column C has no header, so it falls back to its position.
  expect_named(xlsx_read(path), c("x", "x_1", "X3", "z"))
})

test_that("col_names must be a single TRUE or FALSE", {
  path <- withr::local_tempfile(fileext = ".xlsx")
  write_workbook(path)

  expect_error(xlsx_read(path, col_names = NA), class = "zuxlsx_input_error")
  expect_error(xlsx_read(path, col_names = "yes"), class = "zuxlsx_input_error")
  expect_error(xlsx_read(path, col_names = c(TRUE, FALSE)), class = "zuxlsx_input_error")
})

test_that("a date column is a Date, read against the workbook's epoch", {
  # The same serial under the two epochs is four years and a day apart. This
  # is the failure that made reading workbookPr/@date1904 necessary.
  by_epoch <- function(date1904) {
    path <- withr::local_tempfile(fileext = ".xlsx")
    parts <- styled_workbook_parts(
      cells = list(c(txt("A1", "d")), c(num("A2", 45324, s = 1))),
      formats = c(0L, 14L)
    )
    if (date1904) {
      parts[["xl/workbook.xml"]] <- sub(
        "<sheets>", '<workbookPr date1904="1"/><sheets>',
        parts[["xl/workbook.xml"]], fixed = TRUE
      )
    }
    write_workbook(path, parts)
    xlsx_read(path)$d
  }

  expect_identical(by_epoch(FALSE), as.Date("2024-02-02"))
  expect_identical(by_epoch(TRUE), as.Date("2028-02-03"))
})

test_that("the 1900 system's phantom leap day is accounted for", {
  # Excel counts a 29 February 1900 that never existed, so no single origin
  # works: serial 1 is 1 January 1900 and serial 61 is 1 March 1900. Using
  # 1899-12-30 throughout puts everything before March 1900 a day early.
  serial <- function(v) {
    path <- withr::local_tempfile(fileext = ".xlsx")
    write_workbook(path, styled_workbook_parts(
      cells = list(c(txt("A1", "d")), c(num("A2", v, s = 1))),
      formats = c(0L, 14L)
    ))
    xlsx_read(path)$d
  }

  expect_identical(serial(1), as.Date("1900-01-01"))
  expect_identical(serial(59), as.Date("1900-02-28"))
  expect_identical(serial(61), as.Date("1900-03-01"))
  expect_identical(serial(45324), as.Date("2024-02-02"))
  # Serial 60 denotes no real date.
  expect_true(is.na(serial(60)))
})

test_that("a date carrying a time of day becomes POSIXct", {
  # Coercing to Date would silently drop the time.
  path <- withr::local_tempfile(fileext = ".xlsx")
  write_workbook(path, styled_workbook_parts(
    cells = list(c(txt("A1", "d")), c(num("A2", 45324.5, s = 1))),
    formats = c(0L, 14L)
  ))

  out <- xlsx_read(path)$d
  expect_s3_class(out, "POSIXct")
  expect_identical(format(out, tz = "UTC"), "2024-02-02 12:00:00")
})

test_that("a committed fixture reads, and its 1904 epoch is honoured", {
  # blanks.xlsx really does carry date1904="1"; it was authored on a Mac.
  cells <- xlsx_cells(test_path("sheets", "blanks.xlsx"), 1)
  expect_true(attr(cells, "date1904"))

  out <- xlsx_read(test_path("sheets", "blanks.xlsx"), 1)
  expect_s3_class(out, "data.frame")
  expect_gt(nrow(out), 0L)
})

test_that("promotion to character keeps the cell as it was written", {
  # The property that decides how columns may be built. A column is only known
  # to be character once a string appears in it, which may be thousands of
  # rows after the numbers -- so the numbers' original text has to still be
  # available at that point.
  #
  # Building columns in C keeps it available, because the text is there when
  # the decision is made. A streaming builder that dropped the text and
  # reformatted from the stored double would silently rewrite every mixed
  # column, and that is why this package does not stream them.
  path <- withr::local_tempfile(fileext = ".xlsx")
  write_workbook(path, styled_workbook_parts(list(
    c(txt("A1", "v")),
    c(num("A2", "1.50")),
    c(num("A3", "2.0e3")),
    c(num("A4", "0.30")),
    c(txt("A5", "a string, which forces the column to character"))
  )))

  out <- xlsx_read(path)$v
  expect_identical(out[1:3], c("1.50", "2.0e3", "0.30"))
  # What reformatting from the double would have given instead.
  expect_false(identical(out[1:3], as.character(c(1.50, 2.0e3, 0.30))))
})

test_that("a column of only numbers is a double, not text", {
  # The complement: when nothing forces promotion, the text is never needed
  # and is never built in R at all.
  path <- withr::local_tempfile(fileext = ".xlsx")
  write_workbook(path, styled_workbook_parts(list(
    c(txt("A1", "v")), c(num("A2", "1.50")), c(num("A3", "2.50"))
  )))

  out <- xlsx_read(path)$v
  expect_type(out, "double")
  expect_identical(out, c(1.5, 2.5))
})

test_that("a time on the phantom leap day is NA, and its neighbours stay apart", {
  # 59.5 is noon on 28 February 1900 and 61.5 noon on 1 March. Anything from
  # 60 to 61 is a time on 29 February 1900, which never existed.
  path <- withr::local_tempfile(fileext = ".xlsx")
  write_workbook(path, styled_workbook_parts(
    cells = list(
      c(txt("A1", "d")), c(num("A2", 59.5, s = 1)),
      c(num("A3", 60.5, s = 1)), c(num("A4", 61.5, s = 1))
    ),
    formats = c(0L, 22L)
  ))

  out <- xlsx_read(path)$d
  expect_identical(
    format(out, "%Y-%m-%d %H:%M", tz = "UTC"),
    c("1900-02-28 12:00", NA, "1900-03-01 12:00")
  )
})

test_that("ISO 8601 date cells read as dates", {
  path <- withr::local_tempfile(fileext = ".xlsx")
  write_workbook(path, styled_workbook_parts(list(
    c(txt("A1", "d"), txt("B1", "t")),
    c('<c r="A2" t="d"><v>2024-01-15</v></c>',
      '<c r="B2" t="d"><v>2024-02-01T10:00:00</v></c>')
  )))

  out <- xlsx_read(path)
  expect_identical(out$d, as.Date("2024-01-15"))
  expect_identical(
    format(out$t, tz = "UTC"),
    "2024-02-01 10:00:00"
  )
})

test_that("a table is found wherever it starts, and blank cells do not move it", {
  # xlsxio pads one blank cell above a table that starts at row 3 or below,
  # which used to become the header row (#40). And a sheet whose blank
  # cells reach past its data -- styled empty cells -- reads as its data.
  table_at <- function(top, left = 1L, extra = NULL) {
    path <- withr::local_tempfile(fileext = ".xlsx", .local_envir = parent.frame())
    col <- function(k) LETTERS[left + k - 1L]
    rows <- paste0(
      '<row r="', top, '">', txt(paste0(col(1), top), "name"),
      txt(paste0(col(2), top), "n"), "</row>",
      '<row r="', top + 1L, '">', txt(paste0(col(1), top + 1L), "a"),
      num(paste0(col(2), top + 1L), 1), "</row>",
      extra
    )
    parts <- workbook_parts()
    parts[["xl/worksheets/sheet1.xml"]] <- paste0(
      '<?xml version="1.0"?>',
      '<worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main">',
      "<sheetData>", rows, "</sheetData></worksheet>"
    )
    write_workbook(path, parts)
    xlsx_read(path)
  }
  expected <- data.frame(name = "a", n = 1, stringsAsFactors = FALSE)
  for (top in c(1L, 2L, 3L, 10L)) {
    expect_identical(table_at(top), expected, info = top)
  }
  # Leading empty columns too.
  expect_identical(table_at(3L, left = 2L), expected)
  # Blank cells below and to the right are not data.
  expect_identical(
    table_at(1L, extra = '<row r="50"><c r="A50" s="1"/><c r="H50"/></row>'),
    expected
  )
})

test_that("a workbook at a path outside any one code page is read", {
  # The archive is opened by zuarchive, from the UTF-8 path this package
  # passes; on Windows it converts it to UTF-16 and calls _wfopen(), as
  # miniz did, so under R 4.1 too a name no single code page holds (Greek
  # and CJK together) opens. Elsewhere the test holds the path to arriving
  # intact.
  skip_if(
    .Platform$OS.type != "windows" && !isTRUE(l10n_info()[["UTF-8"]]),
    "the locale cannot name such a file"
  )
  src <- test_path("sheets", "utf8-sheet-names.xlsx")
  dir <- file.path(withr::local_tempdir(), intToUtf8(c(0x76ee, 0x5f55)))
  dir.create(dir)
  path <- file.path(dir, paste0(intToUtf8(c(0x3a9, 0x2d, 0x65e5, 0x672c)), ".xlsx"))
  expect_true(file.copy(src, path))
  expect_identical(xlsx_sheets(path), xlsx_sheets(src))
  expect_identical(xlsx_read(path), xlsx_read(src))
  expect_identical(xlsx_cells(path, sheet = 2), xlsx_cells(src, sheet = 2))
})
