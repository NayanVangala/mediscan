#include "camera.h"
#include "state.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <libavdevice/avdevice.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>

#define FRAME_W 640
#define FRAME_H 480

static int open_camera(AVFormatContext **fmt_ctx, AVCodecContext **codec_ctx,
                        int *video_stream_idx, int cam_index) {
    /* AVFoundation device string: "video_index:audio_index", "none" to skip audio */
    char dev[32];
    snprintf(dev, sizeof(dev), "%d:none", cam_index);

    const AVInputFormat *ifmt = av_find_input_format("avfoundation");
    if (!ifmt) {
        fprintf(stderr, "[camera] avfoundation not available\n");
        return -1;
    }

    AVDictionary *opts = NULL;
    av_dict_set(&opts, "framerate", "30", 0);

    *fmt_ctx = NULL;
    int ret = avformat_open_input(fmt_ctx, dev, ifmt, &opts);
    av_dict_free(&opts);
    if (ret < 0) {
        char errbuf[128];
        av_strerror(ret, errbuf, sizeof(errbuf));
        fprintf(stderr, "[camera] failed to open camera %d: %s\n", cam_index, errbuf);
        return -1;
    }

    if (avformat_find_stream_info(*fmt_ctx, NULL) < 0) {
        fprintf(stderr, "[camera] could not find stream info\n");
        avformat_close_input(fmt_ctx);
        return -1;
    }

    *video_stream_idx = -1;
    for (unsigned i = 0; i < (*fmt_ctx)->nb_streams; i++) {
        if ((*fmt_ctx)->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            *video_stream_idx = (int)i;
            break;
        }
    }
    if (*video_stream_idx < 0) {
        fprintf(stderr, "[camera] no video stream found\n");
        avformat_close_input(fmt_ctx);
        return -1;
    }

    AVCodecParameters *cp = (*fmt_ctx)->streams[*video_stream_idx]->codecpar;
    const AVCodec *codec = avcodec_find_decoder(cp->codec_id);
    *codec_ctx = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(*codec_ctx, cp);
    if (avcodec_open2(*codec_ctx, codec, NULL) < 0) {
        fprintf(stderr, "[camera] could not open codec\n");
        avcodec_free_context(codec_ctx);
        avformat_close_input(fmt_ctx);
        return -1;
    }
    return 0;
}

static void encode_jpeg(AVFrame *src_frame, int w, int h,
                         unsigned char **out_buf, size_t *out_len) {
    const AVCodec *jpeg_codec = avcodec_find_encoder(AV_CODEC_ID_MJPEG);
    if (!jpeg_codec) return;

    AVCodecContext *jctx = avcodec_alloc_context3(jpeg_codec);
    jctx->width   = w;
    jctx->height  = h;
    jctx->pix_fmt = AV_PIX_FMT_YUVJ420P;
    jctx->time_base = (AVRational){1, 15};
    jctx->flags |= AV_CODEC_FLAG_QSCALE;

    if (avcodec_open2(jctx, jpeg_codec, NULL) < 0) {
        avcodec_free_context(&jctx);
        return;
    }

    /* convert src_frame → YUVJ420P */
    AVFrame *yuvj = av_frame_alloc();
    yuvj->width  = w;
    yuvj->height = h;
    yuvj->format = AV_PIX_FMT_YUVJ420P;
    av_frame_get_buffer(yuvj, 0);

    struct SwsContext *sws = sws_getContext(
        src_frame->width, src_frame->height, (enum AVPixelFormat)src_frame->format,
        w, h, AV_PIX_FMT_YUVJ420P, SWS_BILINEAR, NULL, NULL, NULL);
    sws_scale(sws, (const uint8_t *const *)src_frame->data,
              src_frame->linesize, 0, src_frame->height,
              yuvj->data, yuvj->linesize);
    sws_freeContext(sws);

    yuvj->quality = 5 * FF_QP2LAMBDA; /* good quality */

    AVPacket *pkt = av_packet_alloc();
    avcodec_send_frame(jctx, yuvj);
    if (avcodec_receive_packet(jctx, pkt) == 0) {
        *out_buf = (unsigned char *)malloc(pkt->size);
        *out_len = (size_t)pkt->size;
        memcpy(*out_buf, pkt->data, pkt->size);
    }

    av_packet_free(&pkt);
    av_frame_free(&yuvj);
    avcodec_free_context(&jctx);
}

static void draw_guide_rect(AVFrame *frame, int w, int h) {
    /* Draw orange guide rectangle on the raw frame (YUV420P) */
    int x0 = w / 4, y0 = h / 4, x1 = 3 * w / 4, y1 = 3 * h / 4;
    /* Y plane: set pixels to ~200 (bright-ish) along border */
    for (int x = x0; x <= x1; x++) {
        frame->data[0][y0 * frame->linesize[0] + x] = 200;
        frame->data[0][y1 * frame->linesize[0] + x] = 200;
    }
    for (int y = y0; y <= y1; y++) {
        frame->data[0][y * frame->linesize[0] + x0] = 200;
        frame->data[0][y * frame->linesize[0] + x1] = 200;
    }
}

void *camera_thread(void *arg) {
    SharedState *s = (SharedState *)arg;
    avdevice_register_all();

    AVFormatContext *fmt_ctx  = NULL;
    AVCodecContext  *codec_ctx = NULL;
    int              vid_idx  = -1;

    if (open_camera(&fmt_ctx, &codec_ctx, &vid_idx, s->camera_index) < 0) {
        fprintf(stderr, "[camera] failed to open camera, thread exiting\n");
        return NULL;
    }
    printf("[camera] started on device %d\n", s->camera_index);

    AVPacket *pkt   = av_packet_alloc();
    AVFrame  *frame = av_frame_alloc();

    while (!s->stop) {
        /* hot-swap camera */
        if (s->camera_changed) {
            s->camera_changed = 0;
            avcodec_free_context(&codec_ctx);
            avformat_close_input(&fmt_ctx);
            if (open_camera(&fmt_ctx, &codec_ctx, &vid_idx, s->camera_index) < 0) {
                fprintf(stderr, "[camera] failed to reopen camera\n");
                break;
            }
            printf("[camera] switched to device %d\n", s->camera_index);
        }

        if (av_read_frame(fmt_ctx, pkt) < 0) {
            av_packet_unref(pkt);
            usleep(10000);
            continue;
        }

        if (pkt->stream_index != vid_idx) {
            av_packet_unref(pkt);
            continue;
        }

        if (avcodec_send_packet(codec_ctx, pkt) == 0) {
            while (avcodec_receive_frame(codec_ctx, frame) == 0) {
                draw_guide_rect(frame, frame->width, frame->height);

                unsigned char *jbuf = NULL;
                size_t         jlen = 0;
                encode_jpeg(frame, FRAME_W, FRAME_H, &jbuf, &jlen);

                if (jbuf) {
                    pthread_mutex_lock(&s->frame_lock);
                    free(s->jpeg_buf);
                    s->jpeg_buf = jbuf;
                    s->jpeg_len = jlen;
                    pthread_mutex_unlock(&s->frame_lock);
                }
                av_frame_unref(frame);
            }
        }
        av_packet_unref(pkt);
    }

    av_packet_free(&pkt);
    av_frame_free(&frame);
    avcodec_free_context(&codec_ctx);
    avformat_close_input(&fmt_ctx);
    printf("[camera] thread stopped\n");
    return NULL;
}
