#include "server.h"
#include "state.h"
#include "tts.h"
#include "../vendor/cJSON.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/stat.h>

#include <CommonCrypto/CommonDigest.h>

/* ── base64 ─────────────────────────────────────────────────────────── */
static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void base64_encode(const unsigned char *in, size_t ilen, char *out) {
    size_t i = 0, j = 0;
    unsigned char buf3[3], buf4[4];
    int it = 0;
    while (ilen--) {
        buf3[it++] = in[i++];
        if (it == 3) {
            buf4[0] = (buf3[0] & 0xfc) >> 2;
            buf4[1] = ((buf3[0] & 0x03) << 4) | ((buf3[1] & 0xf0) >> 4);
            buf4[2] = ((buf3[1] & 0x0f) << 2) | ((buf3[2] & 0xc0) >> 6);
            buf4[3] = buf3[2] & 0x3f;
            for (int k = 0; k < 4; k++) out[j++] = B64[(int)buf4[k]];
            it = 0;
        }
    }
    if (it) {
        for (int k = it; k < 3; k++) buf3[k] = 0;
        buf4[0] = (buf3[0] & 0xfc) >> 2;
        buf4[1] = ((buf3[0] & 0x03) << 4) | ((buf3[1] & 0xf0) >> 4);
        buf4[2] = ((buf3[1] & 0x0f) << 2) | ((buf3[2] & 0xc0) >> 6);
        buf4[3] = buf3[2] & 0x3f;
        for (int k = 0; k < it + 1; k++) out[j++] = B64[(int)buf4[k]];
        while (it++ < 3) out[j++] = '=';
    }
    out[j] = '\0';
}

/* ── static file serving ─────────────────────────────────────────────── */
static const char *mime_type(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot) return "application/octet-stream";
    if (!strcmp(dot, ".html")) return "text/html; charset=utf-8";
    if (!strcmp(dot, ".js"))   return "application/javascript";
    if (!strcmp(dot, ".css"))  return "text/css";
    if (!strcmp(dot, ".ico"))  return "image/x-icon";
    return "application/octet-stream";
}

static void serve_file(int fd, const char *rel_path) {
    /* locate static/ relative to executable; fall back to cwd */
    char path[512];
    snprintf(path, sizeof(path), "static%s", rel_path);

    FILE *f = fopen(path, "rb");
    if (!f) {
        /* 404 */
        const char *r404 = "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\n\r\nNot Found";
        send(fd, r404, strlen(r404), MSG_NOSIGNAL);
        return;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    rewind(f);

    char header[256];
    int hlen = snprintf(header, sizeof(header),
        "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %ld\r\n"
        "Cache-Control: no-cache\r\n\r\n", mime_type(path), sz);
    send(fd, header, hlen, MSG_NOSIGNAL);

    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
        send(fd, buf, n, MSG_NOSIGNAL);
    fclose(f);
}

/* ── MJPEG streaming ─────────────────────────────────────────────────── */
typedef struct { int fd; SharedState *s; } MjpegArgs;

static void *mjpeg_thread(void *arg) {
    MjpegArgs *a = (MjpegArgs *)arg;
    int fd = a->fd;
    SharedState *s = a->s;
    free(a);

    const char *header =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: multipart/x-mixed-replace; boundary=frame\r\n"
        "Cache-Control: no-cache\r\n"
        "Connection: keep-alive\r\n\r\n";
    if (send(fd, header, strlen(header), MSG_NOSIGNAL) < 0) {
        close(fd); return NULL;
    }

    while (!s->stop) {
        pthread_mutex_lock(&s->frame_lock);
        if (!s->jpeg_buf || s->jpeg_len == 0) {
            pthread_mutex_unlock(&s->frame_lock);
            usleep(50000);
            continue;
        }
        unsigned char *jbuf = malloc(s->jpeg_len);
        size_t jlen = s->jpeg_len;
        memcpy(jbuf, s->jpeg_buf, jlen);
        pthread_mutex_unlock(&s->frame_lock);

        char part_header[128];
        int phlen = snprintf(part_header, sizeof(part_header),
            "\r\n--frame\r\nContent-Type: image/jpeg\r\nContent-Length: %zu\r\n\r\n", jlen);
        if (send(fd, part_header, phlen, MSG_NOSIGNAL) < 0 ||
            send(fd, jbuf, jlen, MSG_NOSIGNAL) < 0) {
            free(jbuf); break;
        }
        free(jbuf);
        usleep(66000); /* ~15 fps */
    }
    close(fd);
    return NULL;
}

/* ── WebSocket handshake ─────────────────────────────────────────────── */
static int ws_handshake(int fd, const char *key) {
    const char *magic = "258EAFA5-E914-4789-0CA3-37773A2A2244";
    char combined[128];
    snprintf(combined, sizeof(combined), "%s%s", key, magic);

    unsigned char sha[CC_SHA1_DIGEST_LENGTH];
    CC_SHA1(combined, (CC_LONG)strlen(combined), sha);

    char accept[64];
    base64_encode(sha, CC_SHA1_DIGEST_LENGTH, accept);

    char resp[512];
    int rlen = snprintf(resp, sizeof(resp),
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: %s\r\n\r\n", accept);
    return send(fd, resp, rlen, MSG_NOSIGNAL) > 0 ? 0 : -1;
}

/* ── WebSocket frame reading ─────────────────────────────────────────── */
static int ws_read_frame(int fd, char *out, size_t outlen) {
    unsigned char hdr[2];
    if (recv(fd, hdr, 2, MSG_WAITALL) != 2) return -1;

    int masked = (hdr[1] & 0x80) != 0;
    uint64_t plen = hdr[1] & 0x7F;

    if (plen == 126) {
        unsigned char ext[2];
        if (recv(fd, ext, 2, MSG_WAITALL) != 2) return -1;
        plen = ((uint64_t)ext[0] << 8) | ext[1];
    } else if (plen == 127) {
        unsigned char ext[8];
        if (recv(fd, ext, 8, MSG_WAITALL) != 8) return -1;
        plen = 0;
        for (int i = 0; i < 8; i++) plen = (plen << 8) | ext[i];
    }

    unsigned char mask[4] = {0};
    if (masked && recv(fd, mask, 4, MSG_WAITALL) != 4) return -1;

    if (plen >= outlen) return -1; /* too large */
    if ((size_t)recv(fd, out, (size_t)plen, MSG_WAITALL) != (size_t)plen) return -1;

    if (masked)
        for (uint64_t i = 0; i < plen; i++)
            out[i] ^= mask[i % 4];

    out[plen] = '\0';
    return (int)plen;
}

/* ── handle WebSocket message ────────────────────────────────────────── */
static void handle_ws_message(const char *json_str, SharedState *s) {
    cJSON *msg = cJSON_Parse(json_str);
    if (!msg) return;

    cJSON *type_j = cJSON_GetObjectItemCaseSensitive(msg, "type");
    if (!cJSON_IsString(type_j)) { cJSON_Delete(msg); return; }
    const char *type = type_j->valuestring;

    if (!strcmp(type, "scan_trigger")) {
        pthread_mutex_lock(&s->lock);
        s->scan_requested = 1;
        pthread_mutex_unlock(&s->lock);

    } else if (!strcmp(type, "tts_control")) {
        cJSON *action = cJSON_GetObjectItemCaseSensitive(msg, "action");
        if (cJSON_IsString(action) && !strcmp(action->valuestring, "stop"))
            tts_stop(s);

    } else if (!strcmp(type, "set_tts_rate")) {
        cJSON *rate = cJSON_GetObjectItemCaseSensitive(msg, "rate");
        if (cJSON_IsNumber(rate)) {
            int r = (int)rate->valuedouble;
            if (r >= 60 && r <= 300) {
                pthread_mutex_lock(&s->lock);
                s->tts_rate = r;
                pthread_mutex_unlock(&s->lock);
                char resp[64];
                snprintf(resp, sizeof(resp), "{\"type\":\"tts_rate\",\"rate\":%d}", r);
                ws_broadcast(s, resp);
            }
        }

    } else if (!strcmp(type, "retrigger")) {
        pthread_mutex_lock(&s->lock);
        char text[4096];
        strncpy(text, s->spoken_text, sizeof(text) - 1);
        int rate = s->tts_rate;
        pthread_mutex_unlock(&s->lock);
        if (text[0]) {
            pthread_mutex_lock(&s->lock);
            s->state = STATE_SPEAKING;
            pthread_mutex_unlock(&s->lock);
            char sc[64];
            snprintf(sc, sizeof(sc), "{\"type\":\"state_change\",\"state\":\"Speaking\"}");
            ws_broadcast(s, sc);
            tts_speak(text, rate, s);
        }

    } else if (!strcmp(type, "set_camera")) {
        cJSON *idx = cJSON_GetObjectItemCaseSensitive(msg, "index");
        if (cJSON_IsNumber(idx)) {
            pthread_mutex_lock(&s->lock);
            s->camera_index   = (int)idx->valuedouble;
            s->camera_changed = 1;
            pthread_mutex_unlock(&s->lock);
        }
    }

    cJSON_Delete(msg);
}

/* ── WebSocket connection thread ─────────────────────────────────────── */
typedef struct { int fd; SharedState *s; } ConnArgs;

static void *ws_conn_thread(void *arg) {
    ConnArgs *a = (ConnArgs *)arg;
    int fd = a->fd;
    SharedState *s = a->s;
    free(a);

    ws_add_client(s, fd);

    /* send initial state */
    char init[256];
    pthread_mutex_lock(&s->lock);
    snprintf(init, sizeof(init), "{\"type\":\"state_change\",\"state\":\"%s\"}",
             scan_state_name(s->state));
    pthread_mutex_unlock(&s->lock);
    ws_broadcast(s, init);

    char frame[MAX_BROADCAST_MSG];
    while (!s->stop) {
        int n = ws_read_frame(fd, frame, sizeof(frame) - 1);
        if (n < 0) break;
        if (n == 0) continue;
        handle_ws_message(frame, s);
    }

    ws_remove_client(s, fd);
    close(fd);
    return NULL;
}

/* ── HTTP connection thread ──────────────────────────────────────────── */
static void *http_conn_thread(void *arg) {
    ConnArgs *a = (ConnArgs *)arg;
    int fd = a->fd;
    SharedState *s = a->s;
    free(a);

    char req[4096] = {0};
    int  rlen = 0;
    /* read until we have the full header block */
    while (rlen < (int)sizeof(req) - 1) {
        int n = (int)recv(fd, req + rlen, sizeof(req) - 1 - rlen, 0);
        if (n <= 0) break;
        rlen += n;
        if (strstr(req, "\r\n\r\n")) break;
    }

    /* parse first line */
    char method[8], path[256], proto[16];
    sscanf(req, "%7s %255s %15s", method, path, proto);

    /* check for WebSocket upgrade */
    char ws_key[64] = {0};
    char *kp = strstr(req, "Sec-WebSocket-Key:");
    if (kp) {
        kp += 18;
        while (*kp == ' ') kp++;
        int ki = 0;
        while (*kp && *kp != '\r' && *kp != '\n' && ki < 63) ws_key[ki++] = *kp++;
        ws_key[ki] = '\0';
    }

    if (ws_key[0] != '\0') {
        /* WebSocket upgrade */
        if (ws_handshake(fd, ws_key) == 0) {
            ConnArgs *wa = malloc(sizeof(ConnArgs));
            wa->fd = fd; wa->s = s;
            pthread_t tid;
            pthread_attr_t attr;
            pthread_attr_init(&attr);
            pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
            pthread_create(&tid, &attr, ws_conn_thread, wa);
            pthread_attr_destroy(&attr);
            return NULL; /* fd handled by ws thread */
        }
        close(fd);
        return NULL;
    }

    /* MJPEG feed */
    if (!strcmp(path, "/video_feed")) {
        MjpegArgs *ma = malloc(sizeof(MjpegArgs));
        ma->fd = fd; ma->s = s;
        pthread_t tid;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        pthread_create(&tid, &attr, mjpeg_thread, ma);
        pthread_attr_destroy(&attr);
        return NULL;
    }

    /* static files */
    if (!strcmp(path, "/")) path[0] = '\0', strcat(path, "/index.html");
    serve_file(fd, path);
    close(fd);
    return NULL;
}

/* ── main server accept loop ─────────────────────────────────────────── */
void server_run(SharedState *s, int port) {
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {0};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port        = htons((uint16_t)port);

    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind"); close(srv); return;
    }
    listen(srv, 16);
    printf("[server] listening on http://localhost:%d\n", port);

    while (!s->stop) {
        struct sockaddr_in cli;
        socklen_t cli_len = sizeof(cli);
        int cfd = accept(srv, (struct sockaddr *)&cli, &cli_len);
        if (cfd < 0) { usleep(10000); continue; }

        ConnArgs *a = malloc(sizeof(ConnArgs));
        a->fd = cfd; a->s = s;
        pthread_t tid;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        pthread_create(&tid, &attr, http_conn_thread, a);
        pthread_attr_destroy(&attr);
    }
    close(srv);
}
