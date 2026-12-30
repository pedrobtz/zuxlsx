/* libFuzzer target for the EncryptionInfo parser (src/encinfo.c) on
 * arbitrary bytes, which is what a password-protected workbook's
 * EncryptionInfo stream is until the parser has accepted it. Design section
 * 18, #45.
 *
 * The Compound File reader this harness also used to fuzz (src/cfb.c) is
 * gone: zuxlsx reads Compound Files through zuarchive's C interface since
 * zuarchive's Stage 8, now zukomp's archive layer, and zukomp fuzzes that
 * reader (its fuzz/zuar/cfb.c). The
 * input here is therefore the stream itself, not a container holding it.
 *
 * encinfo.c is plain C with no R, so it compiles here as it is. Expat comes
 * from zuxml's vendored sources, as libzuxml.a is built from them. agile.c
 * is not here: it needs zucrypt's backend, and it only runs on what the
 * parser has already accepted.
 *
 * Built by .github/workflows/fuzz.yaml through r-actions' fuzz.yml. With
 * -DZUXLSX_FUZZ_STANDALONE it also builds a main() that reads each file
 * named on the command line once, for running the seeds under ASan on a
 * machine without libFuzzer. */
#include "../../src/encinfo.h"

#include <stdint.h>
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  encinfo info;
  if (encinfo_parse(data, size, &info) == ENCINFO_OK) encinfo_free(&info);
  return 0;
}

#ifdef ZUXLSX_FUZZ_STANDALONE
#include <stdio.h>

int main(int argc, char **argv) {
  int k;
  for (k = 1; k < argc; k++) {
    FILE *fp = fopen(argv[k], "rb");
    uint8_t *buf = NULL;
    long n;
    if (fp == NULL) return 1;
    fseek(fp, 0, SEEK_END);
    n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    buf = malloc(n > 0 ? (size_t) n : 1);
    if (buf == NULL || fread(buf, 1, (size_t) n, fp) != (size_t) n) return 1;
    fclose(fp);
    LLVMFuzzerTestOneInput(buf, (size_t) n);
    free(buf);
  }
  return 0;
}
#endif
