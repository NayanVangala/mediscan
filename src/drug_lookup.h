#pragma once

typedef struct {
    char brand_name[256];
    char generic_name[256];
    char purpose[512];
    char dosage_admin[512];
    char indications[256];
    char warnings[3][256];
    int  warning_count;
    int  found;   /* 1 = OpenFDA hit, 0 = ocr_only */
} FDAInfo;

void drug_lookup(const char *drug_name, FDAInfo *out);
