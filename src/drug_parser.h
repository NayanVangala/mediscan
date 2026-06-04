#pragma once

typedef struct {
    char  drug_name[256];
    char  generic_name[256];
    char  dosage_amount[64];
    char  dosage_instructions[512];
    char  expiry_date[32];
    int   is_expired;
    char  warnings[5][256];
    int   warning_count;
    float confidence;
} DrugInfo;

void drug_parser_init(void);   /* compile regex patterns once */
void parse_label(const char *raw_text, DrugInfo *out);
