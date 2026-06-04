#pragma once
#include <pthread.h>
#include <stddef.h>

#define MAX_WS_CLIENTS 16
#define MAX_BROADCAST_MSG 4096

typedef enum {
    STATE_IDLE,
    STATE_SCANNING,
    STATE_LOOKING_UP,
    STATE_READY,
    STATE_SPEAKING
} ScanState;

typedef struct {
    int fd;
    pthread_mutex_t write_lock;
    int active;
} WSClient;

typedef struct SharedState {
    ScanState       state;
    pthread_mutex_t lock;
    volatile int    stop;

    /* camera */
    int  camera_index;
    int  camera_changed;

    /* latest MJPEG frame */
    pthread_mutex_t frame_lock;
    unsigned char  *jpeg_buf;
    size_t          jpeg_len;

    /* TTS */
    int  tts_rate;
    volatile int tts_stop_requested;

    /* parsed label (written by OCR worker) */
    char drug_name[256];
    char generic_name[256];
    char dosage_amount[64];
    char dosage_instructions[512];
    char expiry_date[32];
    int  is_expired;
    char warnings[5][256];
    int  warning_count;

    /* FDA info */
    char fda_purpose[512];
    char fda_dosage_admin[512];
    char fda_indications[256];
    char fda_warnings[3][256];
    int  fda_warning_count;
    int  fda_found;

    /* spoken text for TTS + retrigger */
    char spoken_text[4096];

    /* scan trigger and error */
    volatile int scan_requested;
    char last_error[256];

    /* WebSocket clients */
    WSClient        ws_clients[MAX_WS_CLIENTS];
    pthread_mutex_t ws_clients_lock;
} SharedState;

void state_init(SharedState *s);
void state_destroy(SharedState *s);
void ws_add_client(SharedState *s, int fd);
void ws_remove_client(SharedState *s, int fd);
void ws_broadcast(SharedState *s, const char *json);
const char *scan_state_name(ScanState st);
