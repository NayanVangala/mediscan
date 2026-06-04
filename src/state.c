#include "state.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/socket.h>
#include <stdint.h>

void state_init(SharedState *s) {
    memset(s, 0, sizeof(*s));
    pthread_mutex_init(&s->lock, NULL);
    pthread_mutex_init(&s->frame_lock, NULL);
    pthread_mutex_init(&s->ws_clients_lock, NULL);
    for (int i = 0; i < MAX_WS_CLIENTS; i++) {
        pthread_mutex_init(&s->ws_clients[i].write_lock, NULL);
        s->ws_clients[i].fd = -1;
        s->ws_clients[i].active = 0;
    }
    s->state = STATE_IDLE;
    s->tts_rate = 140;
    s->camera_index = 0;
    s->jpeg_buf = NULL;
    s->jpeg_len = 0;
}

void state_destroy(SharedState *s) {
    pthread_mutex_destroy(&s->lock);
    pthread_mutex_destroy(&s->frame_lock);
    pthread_mutex_destroy(&s->ws_clients_lock);
    for (int i = 0; i < MAX_WS_CLIENTS; i++)
        pthread_mutex_destroy(&s->ws_clients[i].write_lock);
    free(s->jpeg_buf);
}

void ws_add_client(SharedState *s, int fd) {
    pthread_mutex_lock(&s->ws_clients_lock);
    for (int i = 0; i < MAX_WS_CLIENTS; i++) {
        if (!s->ws_clients[i].active) {
            s->ws_clients[i].fd = fd;
            s->ws_clients[i].active = 1;
            break;
        }
    }
    pthread_mutex_unlock(&s->ws_clients_lock);
}

void ws_remove_client(SharedState *s, int fd) {
    pthread_mutex_lock(&s->ws_clients_lock);
    for (int i = 0; i < MAX_WS_CLIENTS; i++) {
        if (s->ws_clients[i].active && s->ws_clients[i].fd == fd) {
            s->ws_clients[i].active = 0;
            s->ws_clients[i].fd = -1;
            break;
        }
    }
    pthread_mutex_unlock(&s->ws_clients_lock);
}

/* encode and send a WebSocket text frame to a single fd */
static void ws_send_frame(int fd, pthread_mutex_t *write_lock, const char *payload) {
    size_t plen = strlen(payload);
    unsigned char header[10];
    int hlen = 0;

    header[0] = 0x81; /* FIN + text opcode */
    if (plen <= 125) {
        header[1] = (unsigned char)plen;
        hlen = 2;
    } else if (plen <= 65535) {
        header[1] = 126;
        header[2] = (plen >> 8) & 0xFF;
        header[3] = plen & 0xFF;
        hlen = 4;
    } else {
        header[1] = 127;
        uint64_t pl = (uint64_t)plen;
        for (int i = 0; i < 8; i++)
            header[2 + i] = (pl >> (56 - 8 * i)) & 0xFF;
        hlen = 10;
    }

    pthread_mutex_lock(write_lock);
    send(fd, header, hlen, MSG_NOSIGNAL);
    send(fd, payload, plen, MSG_NOSIGNAL);
    pthread_mutex_unlock(write_lock);
}

void ws_broadcast(SharedState *s, const char *json) {
    pthread_mutex_lock(&s->ws_clients_lock);
    for (int i = 0; i < MAX_WS_CLIENTS; i++) {
        if (s->ws_clients[i].active) {
            ws_send_frame(s->ws_clients[i].fd,
                          &s->ws_clients[i].write_lock,
                          json);
        }
    }
    pthread_mutex_unlock(&s->ws_clients_lock);
}

const char *scan_state_name(ScanState st) {
    switch (st) {
        case STATE_IDLE:        return "Idle";
        case STATE_SCANNING:    return "Scanning";
        case STATE_LOOKING_UP:  return "Looking Up";
        case STATE_READY:       return "Ready";
        case STATE_SPEAKING:    return "Speaking";
        default:                return "Unknown";
    }
}
