#include "ocr.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <tesseract/capi.h>
#include <leptonica/allheaders.h>

TessAPI *ocr_init(void) {
    TessBaseAPI *api = TessBaseAPICreate();
    if (TessBaseAPIInit3(api, NULL, "eng") != 0) {
        fprintf(stderr, "[ocr] Tesseract init failed\n");
        TessBaseAPIDelete(api);
        return NULL;
    }
    TessBaseAPISetPageSegMode(api, PSM_SINGLE_BLOCK);
    printf("[ocr] Tesseract initialized (PSM_SINGLE_BLOCK)\n");
    return (TessAPI *)api;
}

void ocr_destroy(TessAPI *api) {
    if (api) TessBaseAPIDelete((TessBaseAPI *)api);
}

static PIX *preprocess(PIX *src) {
    /* grayscale */
    PIX *gray = pixConvertRGBToGray(src, 0.0f, 0.0f, 0.0f);
    if (!gray) gray = pixClone(src);

    /* upscale 1.5x for better OCR on small label text */
    PIX *scaled = pixScale(gray, 1.5f, 1.5f);
    pixDestroy(&gray);
    if (!scaled) return NULL;

    /* unsharp mask to sharpen text edges */
    PIX *sharp = pixUnsharpMasking(scaled, 5, 0.5f);
    pixDestroy(&scaled);
    if (!sharp) return NULL;

    /* binarise with global threshold — reliable for printed labels */
    PIX *bw = pixThresholdToBinary(sharp, 140);
    pixDestroy(&sharp);
    if (!bw) return NULL;

    return bw;
}

char *ocr_run(TessAPI *api_opaque, const unsigned char *jpeg_data, size_t jpeg_len) {
    TessBaseAPI *api = (TessBaseAPI *)api_opaque;
    if (!api || !jpeg_data || jpeg_len == 0) return NULL;

    /* decode JPEG via leptonica */
    PIX *pix = pixReadMemJpeg(jpeg_data, jpeg_len, 0, 1, NULL, 0);
    if (!pix) {
        fprintf(stderr, "[ocr] failed to decode JPEG (%zu bytes)\n", jpeg_len);
        return NULL;
    }

    PIX *processed = preprocess(pix);
    pixDestroy(&pix);
    if (!processed) {
        fprintf(stderr, "[ocr] preprocessing failed\n");
        return NULL;
    }

    TessBaseAPISetImage2(api, processed);
    TessBaseAPIRecognize(api, NULL);

    char *text = TessBaseAPIGetUTF8Text(api);
    TessBaseAPIClear(api);
    pixDestroy(&processed);

    if (!text || strlen(text) < 3) {
        TessDeleteText(text);
        return NULL;
    }

    /* duplicate into malloc'd buffer so caller can free() normally */
    char *result = strdup(text);
    TessDeleteText(text);
    return result;
}
