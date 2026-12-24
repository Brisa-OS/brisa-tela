/*
 * decod-lavc.c — decodificador H.264 em SOFTWARE (libavcodec do FFmpeg 4.4 da imagem).
 * Ajustes para o A13 (1 núcleo Cortex-A8 com NEON):
 *  - 1 thread, sem atraso de quadros (AV_CODEC_FLAG_LOW_DELAY; o servidor manda Baseline, sem B-frames);
 *  - AV_CODEC_FLAG2_FAST;
 *  - "rapido": pula o filtro de desblocagem (skip_loop_filter = ALL) quando o app percebe que está atrasando
 *    (~20–30% a menos de CPU, com blocos visíveis no texto); volta ao normal quando folga.
 * Entrega QF_I420 sem cópia: os planos do AVFrame (com o passo do libavcodec); solta() libera o AVFrame.
 */
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <stdlib.h>
#include <string.h>
#include "decod.h"

typedef struct { AVCodecContext *cx; AVPacket *pk; } Lavc;

static int envia(Decod *d, const uint8_t *au, size_t n, int64_t ts_us, int chave) {
    Lavc *l = d->priv;
    if (av_new_packet(l->pk, (int)n) < 0) return -1;
    memcpy(l->pk->data, au, n);
    l->pk->pts = ts_us; l->pk->dts = ts_us;
    if (chave) l->pk->flags |= AV_PKT_FLAG_KEY;
    int r = avcodec_send_packet(l->cx, l->pk);
    av_packet_unref(l->pk);
    return r < 0 && r != AVERROR(EAGAIN) ? -1 : 0;
}
static int pega(Decod *d, Quadro *q) {
    Lavc *l = d->priv;
    AVFrame *f = av_frame_alloc(); if (!f) return 0;
    if (avcodec_receive_frame(l->cx, f) < 0) { av_frame_free(&f); return 0; }
    if (f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) { av_frame_free(&f); return 0; }
    memset(q, 0, sizeof *q);
    q->fmt = QF_I420; q->w = f->width; q->h = f->height;
    for (int i = 0; i < 3; i++) { q->p[i] = f->data[i]; q->passo[i] = f->linesize[i]; }
    q->ts_us = f->pts != AV_NOPTS_VALUE ? f->pts : f->best_effort_timestamp;
    q->dono = f; q->de = d;
    return 1;
}
static void solta(Decod *d, Quadro *q) { (void)d; AVFrame *f = q->dono; if (f) av_frame_free(&f); q->dono = NULL; }
static void rapido(Decod *d, int lig) { Lavc *l = d->priv; l->cx->skip_loop_filter = lig ? AVDISCARD_ALL : AVDISCARD_DEFAULT; }
static void fecha(Decod *d) {
    Lavc *l = d->priv;
    avcodec_free_context(&l->cx); av_packet_free(&l->pk); free(l); free(d);
}

Decod *decod_lavc_abre(void) {
    const AVCodec *c = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!c) return NULL;
    Lavc *l = calloc(1, sizeof *l); Decod *d = calloc(1, sizeof *d);
    l->cx = avcodec_alloc_context3(c); l->pk = av_packet_alloc();
    l->cx->thread_count = 1;
    l->cx->flags |= AV_CODEC_FLAG_LOW_DELAY;
    l->cx->flags2 |= AV_CODEC_FLAG2_FAST;
    if (avcodec_open2(l->cx, c, NULL) < 0) { avcodec_free_context(&l->cx); av_packet_free(&l->pk); free(l); free(d); return NULL; }
    d->nome = "software (CPU)"; d->envia = envia; d->pega = pega; d->solta = solta; d->fecha = fecha; d->rapido = rapido;
    d->priv = l;
    return d;
}
