# The LinkingTo wiring: <expat.h>, <zuarchive.h>, <miniz.h> and <zucrypt.h>
# found through LinkingTo (zuarchive.h is zukomp's), libzuxml.a, libzukomp.a
# and libzucrypt.a found by ./configure and linked in. None of it is
# visible from R except by calling something that cannot work without it.

test_that("the native libraries are the ones we linked", {
  native <- xlsx_info()
  expect_named(native, c("xlsxio", "expat", "miniz", "tf_psa_crypto"))

  # xlsxio is vendored here, so its version is pinned by
  # tools/vendor/manifest.tsv rather than by whatever is installed.
  # tools/vendor/verify checks this literal against the manifest and the
  # vendored header, which the tests cannot read: tools/ is not installed.
  expect_identical(native$xlsxio, "0.2.36")

  # These came out of the archives. Asserting the shape rather than exact
  # versions: a zuxml, zukomp or zucrypt update should not fail this, but a
  # build that somehow linked nothing should. TF-PSA-Crypto's is NA only if
  # zuc_init() failed when the DLL loaded.
  expect_match(native$expat, "^expat_[0-9]+\\.[0-9]+\\.[0-9]+$")
  expect_match(native$miniz, "^[0-9]+\\.[0-9]+\\.[0-9]+$")
  expect_match(native$tf_psa_crypto, "^[0-9]+\\.[0-9]+\\.[0-9]+$")
})

test_that("a workbook's sheets can be listed", {
  # Everything at once: zukomp's archive layer opens the ZIP over miniz, finds
  # xl/workbook.xml and inflates it; Expat parses it; xlsxio walks the
  # result. If any archive is missing this does not reach an assertion.
  sheets <- xlsx_sheets(test_path("sheets", "utf8-sheet-names.xlsx"))
  expect_identical(sheets, c("µ", "∂"))
})

test_that("sheet names survive as UTF-8", {
  sheets <- xlsx_sheets(test_path("sheets", "utf8-sheet-names.xlsx"))
  expect_identical(Encoding(sheets), c("UTF-8", "UTF-8"))
})

test_that("a workbook with no optional parts still lists its sheet", {
  # No sharedStrings.xml and no styles.xml. Reaching workbook.xml must not
  # depend on parts that are allowed to be absent.
  expect_identical(
    xlsx_sheets(test_path("sheets", "no-styles-or-sharedStrings-parts.xlsx")),
    "Sheet1"
  )
})

test_that("a multi-sheet workbook reports them in workbook order", {
  expect_identical(
    xlsx_sheets(test_path("sheets", "blanks.xlsx")),
    c("different_rows", "same_row_first", "same_row_middle")
  )
})

test_that("every fixture in the corpus can be opened", {
  # The per-file manifest is the list of what we claim to handle; walking it
  # means a fixture added without a test still has to open.
  manifest <- read.delim(
    test_path("sheets", "MANIFEST.tsv"),
    stringsAsFactors = FALSE
  )
  expect_gt(nrow(manifest), 0L)

  for (file in manifest$file) {
    sheets <- xlsx_sheets(test_path("sheets", file))
    expect_type(sheets, "character")
    expect_gt(length(sheets), 0L)
  }
})
