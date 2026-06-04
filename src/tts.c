#include "tts.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <signal.h>

typedef struct {
    char        text[4096];
    int         rate;
    SharedState *s;
} TTSArgs;

/* escape single quotes so the shell doesn't break */
static void escape_for_shell(const char *src, char *dst, size_t dstlen) {
    size_t wi = 0;
    for (size_t i = 0; src[i] && wi < dstlen - 5; i++) {
        if (src[i] == '\'') {
            dst[wi++] = '\'';
            dst[wi++] = '\\';
            dst[wi++] = '\'';
            dst[wi++] = '\'';
        } else {
            dst[wi++] = src[i];
        }
    }
    dst[wi] = '\0';
}

static void *tts_thread(void *arg) {
    TTSArgs *a = (TTSArgs *)arg;
    SharedState *s = a->s;

    /* split text into words for highlighting */
    char *words[1024];
    int word_count = 0;
    char text_copy[4096];
    strncpy(text_copy, a->text, sizeof(text_copy) - 1);
    char *tok = strtok(text_copy, " \t\n\r");
    while (tok && word_count < 1024) {
        words[word_count++] = tok;
        tok = strtok(NULL, " \t\n\r");
    }

    /* build shell command */
    char escaped[8192];
    escape_for_shell(a->text, escaped, sizeof(escaped));
    char cmd[8320];
    snprintf(cmd, sizeof(cmd), "say -r %d '%s'", a->rate, escaped);

    s->tts_stop_requested = 0;
    FILE *fp = popen(cmd, "r");

    if (!fp) {
        fprintf(stderr, "[tts] popen failed\n");
        free(a);
        return NULL;
    }

    /* fire tts_word events at estimated word intervals */
    long ms_per_word = (long)((60.0 / (double)a->rate) * 1000.0);

    for (int i = 0; i < word_count; i++) {
        if (s->tts_stop_requested) break;

        char msg[64];
        snprintf(msg, sizeof(msg), "{\"type\":\"tts_word\",\"index\":%d}", i);
        ws_broadcast(s, msg);

        usleep((useconds_t)(ms_per_word * 1000));
    }

    /* wait for say to finish */
    pclose(fp);

    pthread_mutex_lock(&s->lock);
    if (s->state == STATE_SPEAKING)
        s->state = STATE_READY;
    pthread_mutex_unlock(&s->lock);

    ws_broadcast(s, "{\"type\":\"reading_done\"}");

    free(a);
    return NULL;
}

void tts_speak(const char *text, int rate, SharedState *s) {
    tts_stop(s); /* cancel any in-progress TTS */

    TTSArgs *a = malloc(sizeof(TTSArgs));
    strncpy(a->text, text, sizeof(a->text) - 1);
    a->rate = rate;
    a->s    = s;

    pthread_t tid;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_create(&tid, &attr, tts_thread, a);
    pthread_attr_destroy(&attr);
}

void tts_stop(SharedState *s) {
    s->tts_stop_requested = 1;
    /* kill any running 'say' processes owned by this user */
    system("pkill -x say 2>/dev/null");
}
