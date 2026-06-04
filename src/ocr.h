#pragma once
#include <stddef.h>

typedef void TessAPI; /* opaque handle */

TessAPI *ocr_init(void);
void     ocr_destroy(TessAPI *api);

/* Returns malloc'd UTF-8 string. Caller must free(). NULL on failure. */
char *ocr_run(TessAPI *api, const unsigned char *jpeg_data, size_t jpeg_len);
