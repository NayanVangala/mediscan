#include "drug_parser.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <regex.h>
#include <time.h>

/* ── compiled regex patterns (initialised once) ──────────────────────── */
static regex_t re_generic;     /* lowercase name in parens */
static regex_t re_dosage_amt;  /* "500 mg", "10mcg", etc. */
static regex_t re_dosage_verb; /* sentences with take/use/apply + frequency */
static regex_t re_expiry_kw;   /* EXP / USE BY / BEST BEFORE */
static regex_t re_date_mdy;    /* MM/DD/YYYY or MM-DD-YYYY */
static regex_t re_date_dmy;    /* DD MMM YYYY */
static regex_t re_date_my;     /* MMM YYYY or MMM/YYYY */
static regex_t re_warn_kw;     /* WARNING / CAUTION / DO NOT */

void drug_parser_init(void) {
    regcomp(&re_generic,     "\\(([a-z][a-zA-Z -]+)\\)",                     REG_EXTENDED);
    regcomp(&re_dosage_amt,  "([0-9]+\\.?[0-9]*) *(mg|mcg|g|mL|ml|IU|units?|%)", REG_EXTENDED | REG_ICASE);
    regcomp(&re_dosage_verb, "(take|use|apply|give|administer|instill|inhale) [^\n.]{5,120}"
                             "(daily|twice|once|morning|evening|night|bedtime|with food|per day|a day)",
                             REG_EXTENDED | REG_ICASE);
    regcomp(&re_expiry_kw,   "(EXP(IRY|IRES?)?\\.?|USE BY|BEST BEFORE|BB\\.?|USE BEFORE)",
                             REG_EXTENDED | REG_ICASE);
    regcomp(&re_date_mdy,    "([0-9]{1,2})[/\\-\\.]([0-9]{1,2})[/\\-\\.]([0-9]{2,4})", REG_EXTENDED);
    regcomp(&re_date_dmy,    "([0-9]{1,2}) ?(JAN|FEB|MAR|APR|MAY|JUN|JUL|AUG|SEP|OCT|NOV|DEC) ?([0-9]{4})",
                             REG_EXTENDED | REG_ICASE);
    regcomp(&re_date_my,     "(JAN|FEB|MAR|APR|MAY|JUN|JUL|AUG|SEP|OCT|NOV|DEC)[./\\- ]?([0-9]{4})",
                             REG_EXTENDED | REG_ICASE);
    regcomp(&re_warn_kw,     "(WARNING|CAUTION|DO NOT|AVOID|KEEP OUT|MAY CAUSE|SIDE EFFECT|ALERT)",
                             REG_EXTENDED | REG_ICASE);
}

/* ── helpers ─────────────────────────────────────────────────────────── */

static void str_copy_match(char *dst, size_t dstlen,
                            const char *src, regmatch_t m) {
    size_t len = (size_t)(m.rm_eo - m.rm_so);
    if (len >= dstlen) len = dstlen - 1;
    memcpy(dst, src + m.rm_so, len);
    dst[len] = '\0';
}

static int month_num(const char *s) {
    static const char *months[] = {"JAN","FEB","MAR","APR","MAY","JUN",
                                   "JUL","AUG","SEP","OCT","NOV","DEC"};
    char upper[4] = {0};
    for (int i = 0; i < 3 && s[i]; i++) upper[i] = (char)toupper((unsigned char)s[i]);
    for (int i = 0; i < 12; i++)
        if (strncmp(upper, months[i], 3) == 0) return i + 1;
    return 0;
}

static int is_past_date(int year, int month, int day) {
    time_t now = time(NULL);
    struct tm *tm_now = localtime(&now);
    int cy = tm_now->tm_year + 1900;
    int cm = tm_now->tm_mon + 1;
    int cd = tm_now->tm_mday;
    if (year < cy) return 1;
    if (year == cy && month < cm) return 1;
    if (year == cy && month == cm && day < cd) return 1;
    return 0;
}

/* ── drug name: find first all-caps line of >= 4 chars ──────────────── */
static void extract_drug_name(const char *text, DrugInfo *out) {
    char line[256];
    const char *p = text;
    while (*p) {
        /* copy one line */
        int i = 0;
        while (*p && *p != '\n' && i < 255) line[i++] = *p++;
        if (*p == '\n') p++;
        line[i] = '\0';

        /* trim whitespace */
        char *start = line;
        while (*start && isspace((unsigned char)*start)) start++;
        int end = (int)strlen(start) - 1;
        while (end >= 0 && isspace((unsigned char)start[end])) start[end--] = '\0';

        if (strlen(start) < 4) continue;

        /* check all-caps (letters only, allow hyphens and spaces) */
        int all_caps = 1, has_letter = 0;
        for (char *c = start; *c; c++) {
            if (isalpha((unsigned char)*c)) {
                has_letter = 1;
                if (islower((unsigned char)*c)) { all_caps = 0; break; }
            } else if (*c != ' ' && *c != '-') {
                all_caps = 0; break;
            }
        }
        if (all_caps && has_letter && strlen(start) >= 4) {
            strncpy(out->drug_name, start, sizeof(out->drug_name) - 1);
            return;
        }
    }
    /* fallback: longest all-caps token */
    char best[256] = {0};
    const char *tok = text;
    char token[256];
    while (*tok) {
        int i = 0;
        while (*tok && !isspace((unsigned char)*tok) && i < 255) token[i++] = *tok++;
        while (*tok && isspace((unsigned char)*tok)) tok++;
        token[i] = '\0';
        if (i >= 4) {
            int ac = 1, hl = 0;
            for (char *c = token; *c; c++) {
                if (isalpha((unsigned char)*c)) { hl = 1; if (islower((unsigned char)*c)) { ac = 0; break; } }
                else if (*c != '-') { ac = 0; break; }
            }
            if (ac && hl && i > (int)strlen(best)) strncpy(best, token, 255);
        }
    }
    strncpy(out->drug_name, best, sizeof(out->drug_name) - 1);
}

static void extract_generic(const char *text, DrugInfo *out) {
    regmatch_t m[2];
    if (regexec(&re_generic, text, 2, m, 0) == 0)
        str_copy_match(out->generic_name, sizeof(out->generic_name), text, m[1]);
}

static void extract_dosage(const char *text, DrugInfo *out) {
    regmatch_t m[4];
    if (regexec(&re_dosage_amt, text, 4, m, 0) == 0) {
        char amount[32] = {0}, unit[16] = {0};
        str_copy_match(amount, sizeof(amount), text, m[1]);
        str_copy_match(unit,   sizeof(unit),   text, m[2]);
        snprintf(out->dosage_amount, sizeof(out->dosage_amount), "%s %s", amount, unit);
    }

    regmatch_t mv[3];
    if (regexec(&re_dosage_verb, text, 3, mv, 0) == 0) {
        size_t len = (size_t)(mv[0].rm_eo - mv[0].rm_so);
        if (len >= sizeof(out->dosage_instructions)) len = sizeof(out->dosage_instructions) - 1;
        memcpy(out->dosage_instructions, text + mv[0].rm_so, len);
        out->dosage_instructions[len] = '\0';
        /* capitalise first letter */
        out->dosage_instructions[0] = (char)toupper((unsigned char)out->dosage_instructions[0]);
    }
}

static void extract_expiry(const char *text, DrugInfo *out) {
    regmatch_t kw[2];
    if (regexec(&re_expiry_kw, text, 2, kw, 0) != 0) return;

    const char *after_kw = text + kw[0].rm_eo;
    /* skip colons, spaces */
    while (*after_kw && (isspace((unsigned char)*after_kw) || *after_kw == ':')) after_kw++;

    int year = 0, month = 0, day = 1;
    char mon_str[8] = {0};
    regmatch_t dm[4];

    if (regexec(&re_date_dmy, after_kw, 4, dm, 0) == 0) {
        char d[4] = {0}, mo[8] = {0}, y[8] = {0};
        str_copy_match(d,  sizeof(d),  after_kw, dm[1]);
        str_copy_match(mo, sizeof(mo), after_kw, dm[2]);
        str_copy_match(y,  sizeof(y),  after_kw, dm[3]);
        day   = atoi(d);
        month = month_num(mo);
        year  = atoi(y);
        snprintf(out->expiry_date, sizeof(out->expiry_date), "%02d %s %d", day, mo, year);
    } else if (regexec(&re_date_my, after_kw, 3, dm, 0) == 0) {
        str_copy_match(mon_str, sizeof(mon_str), after_kw, dm[1]);
        char y[8] = {0};
        str_copy_match(y, sizeof(y), after_kw, dm[2]);
        month = month_num(mon_str);
        year  = atoi(y);
        /* last day of month for comparison */
        static int days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
        day = (month >= 1 && month <= 12) ? days[month-1] : 28;
        snprintf(out->expiry_date, sizeof(out->expiry_date), "%s %d", mon_str, year);
    } else if (regexec(&re_date_mdy, after_kw, 4, dm, 0) == 0) {
        char p1[8] = {0}, p2[8] = {0}, p3[8] = {0};
        str_copy_match(p1, sizeof(p1), after_kw, dm[1]);
        str_copy_match(p2, sizeof(p2), after_kw, dm[2]);
        str_copy_match(p3, sizeof(p3), after_kw, dm[3]);
        month = atoi(p1); day = atoi(p2); year = atoi(p3);
        if (year < 100) year += 2000;
        snprintf(out->expiry_date, sizeof(out->expiry_date), "%02d/%02d/%04d", month, day, year);
    }

    if (year > 0 && month > 0)
        out->is_expired = is_past_date(year, month, day);
}

static void extract_warnings(const char *text, DrugInfo *out) {
    out->warning_count = 0;
    const char *p = text;
    while (out->warning_count < 5) {
        regmatch_t m[2];
        if (regexec(&re_warn_kw, p, 2, m, 0) != 0) break;
        const char *start = p + m[0].rm_so;
        /* capture to end of line, max 120 chars */
        char buf[128] = {0};
        int i = 0;
        while (start[i] && start[i] != '\n' && i < 120) {
            buf[i] = start[i];
            i++;
        }
        buf[i] = '\0';
        /* de-dup: skip if already present */
        int dup = 0;
        for (int j = 0; j < out->warning_count; j++) {
            if (strncmp(out->warnings[j], buf, 40) == 0) { dup = 1; break; }
        }
        if (!dup)
            strncpy(out->warnings[out->warning_count++], buf, 255);
        p = p + m[0].rm_eo;
    }
}

static float compute_confidence(const DrugInfo *d) {
    float s = 0.0f;
    if (d->drug_name[0])         s += 0.35f;
    if (d->dosage_amount[0])     s += 0.20f;
    if (d->expiry_date[0])       s += 0.20f;
    if (d->dosage_instructions[0]) s += 0.15f;
    if (d->warning_count > 0)    s += 0.10f;
    return s;
}

void parse_label(const char *raw_text, DrugInfo *out) {
    memset(out, 0, sizeof(*out));
    if (!raw_text) return;

    extract_drug_name(raw_text, out);
    extract_generic(raw_text, out);
    extract_dosage(raw_text, out);
    extract_expiry(raw_text, out);
    extract_warnings(raw_text, out);
    out->confidence = compute_confidence(out);

    printf("[parser] name='%s' dosage='%s' expiry='%s' conf=%.2f\n",
           out->drug_name, out->dosage_amount, out->expiry_date, out->confidence);
}
