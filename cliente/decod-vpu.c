/*
 * decod-vpu.c — H.264 pelo VPU (cedrus, V4L2 stateless) via GStreamer (Tela Remota 0.3, 17/12/2026).
 *
 * Mesmo caminho do app Vídeos 3.0 (aprovado em 16/12, 720p a 24 q/s): o v4l2slh264dec entrega NV12_32L32
 * (ladrilhos 32x32) e o desenho-gl.c desladrilha na CPU com memcpy em bloco (~1 ms/quadro em 480p).
 *   appsrc (H.264 Annex-B, 1 AU por buffer) ! h264parse ! v4l2slh264dec ! NV12_32L32 ! fakesink (handoff)
 * - Uma sonda no fakesink anuncia GstVideoMeta (sem ela o decodificador COPIA cada quadro) e pede folga ao pool
 *   (o app segura até 2 quadros: o pendente e o que está subindo para a GPU).
 * - envia() empurra a AU; pega() espera até 40 ms pelo quadro dela (o VPU leva poucos ms): sem isso o quadro só
 *   sairia no envio seguinte (+1 quadro de atraso).
 * - Se o VPU não entregar nada em 20 AUs seguidas, envia() devolve -2 e o app volta ao software.
 * - TELA_VPU=0 desliga (usa o software direto).
 */
#include <gst/gst.h>
#include <gst/app/gstappsrc.h>
#include <gst/video/video.h>
#include <stdlib.h>
#include <string.h>
#include "decod.h"
#include "rede.h"   /* registra() */

#define NFILA 3
typedef struct { GstBuffer *b; int w, h, tx, ty, tyuv; gsize off[2]; int64_t ts; } Item;
typedef struct {
    GstElement *pipe, *src;
    GMutex m; GCond c;
    Item fila[NFILA]; int n;
    long enviados, recebidos, sem_saida;
    Decod *d;
} Vpu;

/* geometria real do ladrilhado (alinhamento do cedrus) pela GstVideoMeta */
static void geometria(GstBuffer *b, const GstVideoInfo *info, Item *it) {
    it->w = GST_VIDEO_INFO_WIDTH(info); it->h = GST_VIDEO_INFO_HEIGHT(info);
    it->tx = (it->w + 31) / 32; it->ty = (it->h + 31) / 32; it->tyuv = (it->h / 2 + 31) / 32;
    it->off[0] = GST_VIDEO_INFO_PLANE_OFFSET(info, 0); it->off[1] = GST_VIDEO_INFO_PLANE_OFFSET(info, 1);
    GstVideoMeta *m = gst_buffer_get_video_meta(b);
    if (m && m->n_planes >= 2) {
        it->off[0] = m->offset[0]; it->off[1] = m->offset[1];
        int sx = GST_VIDEO_TILE_X_TILES(m->stride[0]), sy = GST_VIDEO_TILE_Y_TILES(m->stride[0]), uy = GST_VIDEO_TILE_Y_TILES(m->stride[1]);
        if (sx > 0) it->tx = sx;
        if (sy > 0) it->ty = sy;
        if (uy > 0) it->tyuv = uy;
    }
}

static void handoff(GstElement *fs, GstBuffer *b, GstPad *pad, gpointer u) {
    (void)fs; Vpu *v = u;
    GstCaps *caps = gst_pad_get_current_caps(pad); if (!caps) return;
    GstVideoInfo info; int ok = gst_video_info_from_caps(&info, caps); gst_caps_unref(caps);
    if (!ok || GST_VIDEO_INFO_FORMAT(&info) != GST_VIDEO_FORMAT_NV12_32L32) return;
    Item it; geometria(b, &info, &it);
    it.ts = GST_BUFFER_PTS_IS_VALID(b) ? (int64_t)(GST_BUFFER_PTS(b) / 1000) : 0;
    it.b = gst_buffer_ref(b);
    g_mutex_lock(&v->m);
    if (v->n == NFILA) { gst_buffer_unref(v->fila[0].b); memmove(v->fila, v->fila + 1, sizeof(Item) * (NFILA - 1)); v->n--; }
    v->fila[v->n++] = it; v->recebidos++; v->sem_saida = 0;
    g_cond_signal(&v->c);
    g_mutex_unlock(&v->m);
    if (v->d && v->d->ao_quadro) v->d->ao_quadro(v->d);   /* entrega na hora, sem esperar o próximo envio */
}

static GstPadProbeReturn sonda_alocacao(GstPad *pad, GstPadProbeInfo *pi, gpointer u) {
    (void)pad; (void)u;
    GstQuery *q = GST_PAD_PROBE_INFO_QUERY(pi);
    if (GST_QUERY_TYPE(q) == GST_QUERY_ALLOCATION) {
        gst_query_add_allocation_meta(q, GST_VIDEO_META_API_TYPE, NULL);
        if (gst_query_get_n_allocation_pools(q) == 0) gst_query_add_allocation_pool(q, NULL, 0, 4, 0);
    }
    return GST_PAD_PROBE_OK;
}

static int envia(Decod *d, const uint8_t *au, size_t n, int64_t ts_us, int chave) {
    Vpu *v = d->priv;
    GstBuffer *b = gst_buffer_new_allocate(NULL, n, NULL); if (!b) return -1;
    gst_buffer_fill(b, 0, au, n);
    GST_BUFFER_PTS(b) = (GstClockTime)ts_us * 1000; GST_BUFFER_DTS(b) = GST_BUFFER_PTS(b);
    if (!chave) GST_BUFFER_FLAG_SET(b, GST_BUFFER_FLAG_DELTA_UNIT);
    if (gst_app_src_push_buffer(GST_APP_SRC(v->src), b) != GST_FLOW_OK) return -1;
    g_mutex_lock(&v->m);
    v->enviados++;
    int falhou = ++v->sem_saida > 20;
    g_mutex_unlock(&v->m);
    /* erro no barramento (decodificador recusou o fluxo) */
    GstMessage *msg = gst_bus_pop_filtered(GST_ELEMENT_BUS(v->pipe), GST_MESSAGE_ERROR);
    if (msg) {
        GError *e = NULL; gchar *dbg = NULL; gst_message_parse_error(msg, &e, &dbg);
        registra("VPU: erro do GStreamer: %s (%s)", e ? e->message : "?", dbg ? dbg : "");
        if (e) g_error_free(e);
        g_free(dbg); gst_message_unref(msg); return -2;
    }
    if (falhou) registra("VPU: 20 AUs sem quadro de saída");
    return falhou ? -2 : 0;
}

static int pega(Decod *d, Quadro *q) {
    Vpu *v = d->priv;
    g_mutex_lock(&v->m);
    if (!d->ao_quadro) {   /* sem aviso assíncrono: espera o quadro da AU que acabou de entrar (até 40 ms) */
        gint64 prazo = g_get_monotonic_time() + 40000;
        while (v->n == 0 && v->recebidos < v->enviados)
            if (!g_cond_wait_until(&v->c, &v->m, prazo)) break;
    }
    if (v->n == 0) { g_mutex_unlock(&v->m); return 0; }
    Item it = v->fila[0]; memmove(v->fila, v->fila + 1, sizeof(Item) * (v->n - 1)); v->n--;
    g_mutex_unlock(&v->m);
    GstMapInfo *mi = g_new0(GstMapInfo, 1);
    if (!gst_buffer_map(it.b, mi, GST_MAP_READ) || it.off[1] + (gsize)it.tx * it.tyuv * 1024 > mi->size) {
        if (mi->data) gst_buffer_unmap(it.b, mi);
        g_free(mi); gst_buffer_unref(it.b); return 0;
    }
    memset(q, 0, sizeof *q);
    q->fmt = QF_NV12_32L32; q->w = it.w; q->h = it.h;
    q->p[0] = mi->data + it.off[0]; q->p[1] = mi->data + it.off[1];
    q->passo[0] = q->passo[1] = it.tx;   /* NV12_32L32: "passo" = ladrilhos por linha */
    q->ts_us = it.ts; q->dono = it.b; q->dono2 = mi; q->de = d;
    return 1;
}

static void solta(Decod *d, Quadro *q) {
    (void)d;
    if (q->dono) { gst_buffer_unmap(q->dono, q->dono2); g_free(q->dono2); gst_buffer_unref(q->dono); }
    q->dono = q->dono2 = NULL;
}

static void fecha(Decod *d) {
    Vpu *v = d->priv;
    gst_element_set_state(v->pipe, GST_STATE_NULL);
    for (int i = 0; i < v->n; i++) gst_buffer_unref(v->fila[i].b);
    gst_object_unref(v->pipe); free(v); free(d);
}

Decod *decod_vpu_abre(void) {
    const char *e = getenv("TELA_VPU");
    if (e && *e == '0') return NULL;
    gst_init(NULL, NULL);
    GstPluginFeature *f = gst_registry_lookup_feature(gst_registry_get(), "v4l2slh264dec");
    if (!f) { registra("VPU: sem v4l2slh264dec (gst1-plugins-bad/v4l2codecs)"); return NULL; }
    gst_object_unref(f);
    GError *err = NULL;
    GstElement *p = gst_parse_launch(
        "appsrc name=src is-live=true format=time do-timestamp=false max-bytes=4000000 "
        "caps=video/x-h264,stream-format=byte-stream,alignment=au "
        "! h264parse ! v4l2slh264dec compliance=flexible ! video/x-raw,format=NV12_32L32 "
        "! fakesink name=saida sync=false async=false signal-handoffs=true", &err);
    if (!p) { registra("VPU: pipeline: %s", err ? err->message : "?"); if (err) g_error_free(err); return NULL; }
    Vpu *v = calloc(1, sizeof *v); Decod *d = calloc(1, sizeof *d);
    g_mutex_init(&v->m); g_cond_init(&v->c);
    v->pipe = p; v->src = gst_bin_get_by_name(GST_BIN(p), "src"); gst_object_unref(v->src);
    GstElement *fs = gst_bin_get_by_name(GST_BIN(p), "saida");
    g_signal_connect(fs, "handoff", G_CALLBACK(handoff), v);
    GstPad *pad = gst_element_get_static_pad(fs, "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_QUERY_DOWNSTREAM, sonda_alocacao, NULL, NULL);
    gst_object_unref(pad); gst_object_unref(fs);
    if (gst_element_set_state(p, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        registra("VPU: não entrou em PLAYING (/dev/video?)");
        gst_object_unref(p); free(v); free(d); return NULL;
    }
    d->nome = "VPU"; d->envia = envia; d->pega = pega; d->solta = solta; d->fecha = fecha; d->rapido = NULL;
    d->priv = v; v->d = d;
    registra("VPU: v4l2slh264dec pronto");
    return d;
}
