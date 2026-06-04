#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <signal.h>

#include "state.h"
#include "camera.h"
#include "ocr.h"
#include "drug_parser.h"
#include "drug_lookup.h"
#include "tts.h"
#include "server.h"
#include "../vendor/cJSON.h"

static SharedState g_state;

static void handle_sigint(int sig) {
    (void)sig;
    g_state.stop = 1;
}

/* build the spoken summary from parsed label + FDA info */
static void build_spoken_text(const DrugInfo *d, const FDAInfo *f,
                               char *out, size_t outlen) {
    char buf[4096] = {0};
    size_t pos = 0;

    /* drug name */
    const char *name = (f->found && f->brand_name[0]) ? f->brand_name : d->drug_name;
    if (name[0])
        pos += snprintf(buf + pos, sizeof(buf) - pos, "This is %s. ", name);

    /* generic name (if different) */
    const char *gen = (f->found && f->generic_name[0]) ? f->generic_name : d->generic_name;
    if (gen[0] && strcasecmp(gen, name) != 0)
        pos += snprintf(buf + pos, sizeof(buf) - pos, "Also known as %s. ", gen);

    /* purpose / indication */
    const char *purp = (f->found && f->purpose[0]) ? f->purpose :
                       (f->found && f->indications[0]) ? f->indications : NULL;
    if (purp && pos < sizeof(buf) - 2)
        pos += snprintf(buf + pos, sizeof(buf) - pos, "%s ", purp);

    /* dosage */
    const char *dos = (f->found && f->dosage_admin[0]) ? f->dosage_admin :
                      d->dosage_instructions[0] ? d->dosage_instructions : NULL;
    if (!dos && d->dosage_amount[0]) dos = d->dosage_amount;
    if (dos && pos < sizeof(buf) - 2)
        pos += snprintf(buf + pos, sizeof(buf) - pos, "%s ", dos);

    /* warnings (up to 2) */
    int warn_count = f->found ? f->warning_count : d->warning_count;
    for (int i = 0; i < warn_count && i < 2 && pos < sizeof(buf) - 2; i++) {
        const char *w = f->found ? f->warnings[i] : d->warnings[i];
        pos += snprintf(buf + pos, sizeof(buf) - pos, "%s ", w);
    }

    /* expiry */
    if (d->expiry_date[0]) {
        if (d->is_expired)
            pos += snprintf(buf + pos, sizeof(buf) - pos,
                            "Warning: This medication expired in %s. Do not use. ", d->expiry_date);
        else
            pos += snprintf(buf + pos, sizeof(buf) - pos,
                            "Expires %s. ", d->expiry_date);
    }

    strncpy(out, buf, outlen - 1);
    out[outlen - 1] = '\0';
}

/* broadcast a full scan_result JSON to all WS clients */
static void broadcast_scan_result(SharedState *s, const DrugInfo *d, const FDAInfo *f) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "type", "scan_result");

    cJSON_AddStringToObject(root, "drug_name",    d->drug_name);
    cJSON_AddStringToObject(root, "generic_name", d->generic_name);
    cJSON_AddStringToObject(root, "dosage_amount", d->dosage_amount);
    cJSON_AddStringToObject(root, "dosage_instructions", d->dosage_instructions);
    cJSON_AddStringToObject(root, "expiry_date",  d->expiry_date);
    cJSON_AddBoolToObject(root,   "is_expired",   d->is_expired);
    cJSON_AddNumberToObject(root, "confidence",   (double)d->confidence);

    cJSON *warns = cJSON_CreateArray();
    for (int i = 0; i < d->warning_count; i++)
        cJSON_AddItemToArray(warns, cJSON_CreateString(d->warnings[i]));
    cJSON_AddItemToObject(root, "warnings", warns);

    /* FDA info */
    cJSON_AddBoolToObject(root,   "fda_found",     f->found);
    cJSON_AddStringToObject(root, "fda_brand",     f->brand_name);
    cJSON_AddStringToObject(root, "fda_generic",   f->generic_name);
    cJSON_AddStringToObject(root, "fda_purpose",   f->purpose);
    cJSON_AddStringToObject(root, "fda_dosage",    f->dosage_admin);
    cJSON_AddStringToObject(root, "fda_indication",f->indications);

    cJSON *fw = cJSON_CreateArray();
    for (int i = 0; i < f->warning_count; i++)
        cJSON_AddItemToArray(fw, cJSON_CreateString(f->warnings[i]));
    cJSON_AddItemToObject(root, "fda_warnings", fw);

    char *json = cJSON_PrintUnformatted(root);
    ws_broadcast(s, json);
    free(json);
    cJSON_Delete(root);
}

/* OCR worker thread */
static void *ocr_worker(void *arg) {
    SharedState *s = (SharedState *)arg;

    TessAPI *tess = ocr_init();
    if (!tess) {
        fprintf(stderr, "[ocr_worker] Tesseract init failed, worker exiting\n");
        return NULL;
    }

    while (!s->stop) {
        if (!s->scan_requested) { usleep(50000); continue; }

        /* clear flag */
        pthread_mutex_lock(&s->lock);
        s->scan_requested = 0;
        s->state = STATE_SCANNING;
        pthread_mutex_unlock(&s->lock);
        ws_broadcast(s, "{\"type\":\"state_change\",\"state\":\"Scanning\"}");

        /* grab latest JPEG frame */
        pthread_mutex_lock(&s->frame_lock);
        if (!s->jpeg_buf || s->jpeg_len == 0) {
            pthread_mutex_unlock(&s->frame_lock);
            pthread_mutex_lock(&s->lock);
            s->state = STATE_IDLE;
            pthread_mutex_unlock(&s->lock);
            ws_broadcast(s, "{\"type\":\"scan_error\",\"message\":\"No camera frame available\"}");
            ws_broadcast(s, "{\"type\":\"state_change\",\"state\":\"Idle\"}");
            continue;
        }
        unsigned char *jbuf = malloc(s->jpeg_len);
        size_t jlen = s->jpeg_len;
        memcpy(jbuf, s->jpeg_buf, jlen);
        pthread_mutex_unlock(&s->frame_lock);

        /* run OCR */
        char *raw = ocr_run(tess, jbuf, jlen);
        free(jbuf);

        if (!raw || strlen(raw) < 5) {
            free(raw);
            pthread_mutex_lock(&s->lock);
            s->state = STATE_IDLE;
            pthread_mutex_unlock(&s->lock);
            ws_broadcast(s, "{\"type\":\"scan_error\",\"message\":\"No medication text detected. Try better lighting or hold the label closer.\"}");
            ws_broadcast(s, "{\"type\":\"state_change\",\"state\":\"Idle\"}");
            continue;
        }

        /* parse label */
        DrugInfo parsed;
        parse_label(raw, &parsed);
        free(raw);

        /* lookup FDA */
        pthread_mutex_lock(&s->lock);
        s->state = STATE_LOOKING_UP;
        pthread_mutex_unlock(&s->lock);
        ws_broadcast(s, "{\"type\":\"state_change\",\"state\":\"Looking Up\"}");

        FDAInfo fda;
        const char *lookup_name = parsed.drug_name[0] ? parsed.drug_name : "unknown";
        drug_lookup(lookup_name, &fda);

        /* build spoken text */
        char spoken[4096];
        build_spoken_text(&parsed, &fda, spoken, sizeof(spoken));

        /* store results in shared state */
        pthread_mutex_lock(&s->lock);
        memcpy(s->drug_name,         parsed.drug_name,         sizeof(s->drug_name));
        memcpy(s->generic_name,      parsed.generic_name,      sizeof(s->generic_name));
        memcpy(s->dosage_amount,     parsed.dosage_amount,     sizeof(s->dosage_amount));
        memcpy(s->dosage_instructions, parsed.dosage_instructions, sizeof(s->dosage_instructions));
        memcpy(s->expiry_date,       parsed.expiry_date,       sizeof(s->expiry_date));
        s->is_expired    = parsed.is_expired;
        s->warning_count = parsed.warning_count;
        for (int i = 0; i < parsed.warning_count; i++)
            memcpy(s->warnings[i], parsed.warnings[i], sizeof(s->warnings[i]));

        memcpy(s->fda_purpose,    fda.purpose,    sizeof(s->fda_purpose));
        memcpy(s->fda_dosage_admin, fda.dosage_admin, sizeof(s->fda_dosage_admin));
        memcpy(s->fda_indications, fda.indications, sizeof(s->fda_indications));
        s->fda_warning_count = fda.warning_count;
        for (int i = 0; i < fda.warning_count; i++)
            memcpy(s->fda_warnings[i], fda.warnings[i], sizeof(s->fda_warnings[i]));
        s->fda_found = fda.found;

        strncpy(s->spoken_text, spoken, sizeof(s->spoken_text) - 1);
        s->state = STATE_READY;
        int rate = s->tts_rate;
        pthread_mutex_unlock(&s->lock);

        /* broadcast result */
        ws_broadcast(s, "{\"type\":\"state_change\",\"state\":\"Ready\"}");
        broadcast_scan_result(s, &parsed, &fda);

        /* speak */
        pthread_mutex_lock(&s->lock);
        s->state = STATE_SPEAKING;
        pthread_mutex_unlock(&s->lock);
        ws_broadcast(s, "{\"type\":\"state_change\",\"state\":\"Speaking\"}");
        tts_speak(spoken, rate, s);
    }

    ocr_destroy(tess);
    return NULL;
}

int main(void) {
    signal(SIGINT, handle_sigint);
    signal(SIGPIPE, SIG_IGN);

    state_init(&g_state);
    drug_parser_init();

    /* start camera thread */
    pthread_t cam_tid;
    pthread_create(&cam_tid, NULL, camera_thread, &g_state);

    /* start OCR worker thread */
    pthread_t ocr_tid;
    pthread_create(&ocr_tid, NULL, ocr_worker, &g_state);

    /* run HTTP/WebSocket server (blocks until stop) */
    server_run(&g_state, 5001);

    g_state.stop = 1;
    pthread_join(cam_tid, NULL);
    pthread_join(ocr_tid, NULL);
    state_destroy(&g_state);
    printf("\n[mediscan] shutdown complete\n");
    return 0;
}
