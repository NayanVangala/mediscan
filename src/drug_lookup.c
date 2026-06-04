#include "drug_lookup.h"
#include "../vendor/cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <curl/curl.h>

typedef struct {
    char  *data;
    size_t size;
} CurlBuf;

static size_t write_cb(char *ptr, size_t sz, size_t nmemb, void *userdata) {
    CurlBuf *buf = (CurlBuf *)userdata;
    size_t add = sz * nmemb;
    char *tmp = realloc(buf->data, buf->size + add + 1);
    if (!tmp) return 0;
    buf->data = tmp;
    memcpy(buf->data + buf->size, ptr, add);
    buf->size += add;
    buf->data[buf->size] = '\0';
    return add;
}

/* URL-encode a string; caller frees result */
static char *url_encode(const char *s) {
    size_t len = strlen(s);
    char *out = malloc(len * 3 + 1);
    char *p = out;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            *p++ = (char)c;
        } else {
            p += sprintf(p, "%%%02X", c);
        }
    }
    *p = '\0';
    return out;
}

/* normalise: lowercase, strip trailing dosage suffix */
static void normalise_name(const char *src, char *dst, size_t dstlen) {
    strncpy(dst, src, dstlen - 1);
    dst[dstlen - 1] = '\0';
    /* lowercase */
    for (char *c = dst; *c; c++) *c = (char)tolower((unsigned char)*c);
    /* strip trailing dosage: " 10mg", " 500 mg", etc. */
    char *dig = dst;
    while (*dig && !isdigit((unsigned char)*dig)) dig++;
    if (dig > dst && isdigit((unsigned char)*dig)) {
        char *trim = dig - 1;
        if (isspace((unsigned char)*trim)) *trim = '\0';
    }
}

/* copy first N sentences from a long FDA string into dst */
static void copy_sentences(const char *src, char *dst, size_t dstlen, int max_sents) {
    if (!src || !*src) { dst[0] = '\0'; return; }
    size_t written = 0;
    int sent = 0;
    const char *p = src;
    while (*p && sent < max_sents && written < dstlen - 2) {
        char c = *p++;
        dst[written++] = c;
        if (c == '.' && (*p == ' ' || *p == '\n' || !*p)) {
            sent++;
        }
    }
    dst[written] = '\0';
}

/* fetch one URL, parse JSON, return root cJSON* or NULL */
static cJSON *fetch_json(const char *url) {
    CurlBuf buf = {NULL, 0};
    CURL *curl = curl_easy_init();
    if (!curl) return NULL;

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "MediScan/1.0");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

    CURLcode rc = curl_easy_perform(curl);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK || !buf.data) {
        free(buf.data);
        return NULL;
    }

    cJSON *root = cJSON_Parse(buf.data);
    free(buf.data);
    return root;
}

/* try one OpenFDA query, fill out; return 1 on hit */
static int try_openfda(const char *search_field, const char *name, FDAInfo *out) {
    char *enc = url_encode(name);
    char url[512];
    snprintf(url, sizeof(url),
             "https://api.fda.gov/drug/label.json?search=%s:\"%s\"&limit=1",
             search_field, enc);
    free(enc);

    cJSON *root = fetch_json(url);
    if (!root) return 0;

    cJSON *results = cJSON_GetObjectItemCaseSensitive(root, "results");
    if (!cJSON_IsArray(results) || cJSON_GetArraySize(results) == 0) {
        cJSON_Delete(root);
        return 0;
    }

    cJSON *r = cJSON_GetArrayItem(results, 0);
    cJSON *openfda = cJSON_GetObjectItemCaseSensitive(r, "openfda");

    cJSON *bn = openfda ? cJSON_GetObjectItemCaseSensitive(openfda, "brand_name")   : NULL;
    cJSON *gn = openfda ? cJSON_GetObjectItemCaseSensitive(openfda, "generic_name") : NULL;

    if (bn && cJSON_IsArray(bn) && cJSON_GetArraySize(bn) > 0)
        strncpy(out->brand_name, cJSON_GetArrayItem(bn, 0)->valuestring, 255);
    if (gn && cJSON_IsArray(gn) && cJSON_GetArraySize(gn) > 0)
        strncpy(out->generic_name, cJSON_GetArrayItem(gn, 0)->valuestring, 255);

#define COPY_FIELD(fda_key, dst, dstlen, nsents) do { \
    cJSON *_f = cJSON_GetObjectItemCaseSensitive(r, fda_key); \
    if (_f && cJSON_IsArray(_f) && cJSON_GetArraySize(_f) > 0) \
        copy_sentences(cJSON_GetArrayItem(_f, 0)->valuestring, dst, dstlen, nsents); \
} while(0)

    COPY_FIELD("purpose",                    out->purpose,       512, 2);
    COPY_FIELD("dosage_and_administration",  out->dosage_admin,  512, 2);
    COPY_FIELD("indications_and_usage",      out->indications,   256, 1);

    /* warnings — take first 3 sentences split into separate entries */
    cJSON *warn_arr = cJSON_GetObjectItemCaseSensitive(r, "warnings");
    if (warn_arr && cJSON_IsArray(warn_arr) && cJSON_GetArraySize(warn_arr) > 0) {
        const char *warn_text = cJSON_GetArrayItem(warn_arr, 0)->valuestring;
        const char *p = warn_text;
        out->warning_count = 0;
        while (*p && out->warning_count < 3) {
            char sentence[256] = {0};
            int i = 0;
            while (*p && i < 254) {
                sentence[i++] = *p;
                if (*p == '.' && (*(p+1) == ' ' || *(p+1) == '\n' || !*(p+1))) {
                    p++; break;
                }
                p++;
            }
            sentence[i] = '\0';
            if (strlen(sentence) > 10)
                strncpy(out->warnings[out->warning_count++], sentence, 255);
        }
    }

    out->found = 1;
    cJSON_Delete(root);
    return 1;
}

void drug_lookup(const char *drug_name, FDAInfo *out) {
    memset(out, 0, sizeof(*out));
    if (!drug_name || !drug_name[0]) return;

    char norm[256];
    normalise_name(drug_name, norm, sizeof(norm));

    /* try brand name first, then generic */
    if (!try_openfda("openfda.brand_name", norm, out))
        try_openfda("openfda.generic_name", norm, out);

    /* last resort: full-text search */
    if (!out->found)
        try_openfda("_exists_", "brand_name", out); /* no-op effectively */

    if (out->found)
        printf("[lookup] found '%s' on OpenFDA\n", out->brand_name);
    else
        printf("[lookup] no OpenFDA match for '%s', using OCR only\n", drug_name);
}
