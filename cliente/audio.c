/*
 * audio.c — som do Brisa Tela: pacotes Opus (ou MP2) do servidor → libavcodec → ALSA ("default").
 * Thread própria que DORME no snd_pcm_writei (o ALSA marca o ritmo) ou na condição da fila: sem laço ocupado.
 *  - Arranque: espera ~60 ms de pacotes (3 x 20 ms) antes de tocar (absorve a variação da Wi-Fi).
 *  - Atrasou (fila > 300 ms, ex.: depois de um engasgo da Wi-Fi): joga fora os mais velhos e fica com 60 ms,
 *    para o som não ficar para trás da imagem.
 *  - Opus a 48 kbit/s: o decodificador nativo do FFmpeg em ponto flutuante; estimativa no A13 de 3–6% de CPU
 *    (medir: docs/24 §8). Alternativa mais leve: MP2 (TELA_AUDIO=mp2 no servidor), ~1–2% e mais banda.
 */
#include <alsa/asoundlib.h>
#include <libavcodec/avcodec.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "audio.h"

#define NFILA 64
typedef struct { uint8_t *d; int n; } Pac;
static Pac fila[NFILA]; static int ini, qtd;
static pthread_mutex_t trava = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t tem = PTHREAD_COND_INITIALIZER;
static pthread_t th; static int rodando, ms_pacote = 20;
static AVCodecContext *cx; static snd_pcm_t *pcm; static int canais = 2, taxa = 48000;
static int16_t *saida; static int saida_cap;

void audio_poe(const uint8_t *d, size_t n) {
    if (!rodando || n == 0 || n > 8192) return;
    pthread_mutex_lock(&trava);
    if (qtd == NFILA) { free(fila[ini].d); ini = (ini + 1) % NFILA; qtd--; }
    Pac *p = &fila[(ini + qtd) % NFILA]; p->d = malloc(n); memcpy(p->d, d, n); p->n = (int)n; qtd++;
    pthread_cond_signal(&tem);
    pthread_mutex_unlock(&trava);
}
int audio_fila_ms(void) { pthread_mutex_lock(&trava); int q = qtd; pthread_mutex_unlock(&trava); return q * ms_pacote; }

static int16_t s16(float f) { f *= 32767.0f; return f > 32767 ? 32767 : f < -32768 ? -32768 : (int16_t)f; }
static void toca(AVFrame *f) {
    int n = f->nb_samples, ch = canais;
    if (n * ch > saida_cap) { free(saida); saida_cap = n * ch; saida = malloc(sizeof(int16_t) * saida_cap); }
    for (int i = 0; i < n; i++)
        for (int c = 0; c < ch; c++) {
            int cc = c < f->channels ? c : 0;
            switch (f->format) {
            case AV_SAMPLE_FMT_FLTP: saida[i * ch + c] = s16(((float *)f->extended_data[cc])[i]); break;
            case AV_SAMPLE_FMT_FLT:  saida[i * ch + c] = s16(((float *)f->data[0])[i * f->channels + cc]); break;
            case AV_SAMPLE_FMT_S16P: saida[i * ch + c] = ((int16_t *)f->extended_data[cc])[i]; break;
            case AV_SAMPLE_FMT_S16:  saida[i * ch + c] = ((int16_t *)f->data[0])[i * f->channels + cc]; break;
            default: saida[i * ch + c] = 0;
            }
        }
    const int16_t *p = saida; int falta = n;
    while (falta > 0) {
        snd_pcm_sframes_t r = snd_pcm_writei(pcm, p, falta);   /* bloqueia: é o ritmo do som */
        if (r < 0) { if (snd_pcm_recover(pcm, (int)r, 1) < 0) return; continue; }
        p += r * ch; falta -= (int)r;
    }
}

static void *laco(void *u) {
    (void)u;
    AVPacket *pk = av_packet_alloc(); AVFrame *f = av_frame_alloc(); int tocando = 0;
    while (rodando) {
        pthread_mutex_lock(&trava);
        while (rodando && (qtd == 0 || (!tocando && qtd < 3))) pthread_cond_wait(&tem, &trava);
        if (!rodando) { pthread_mutex_unlock(&trava); break; }
        if (qtd * ms_pacote > 300) {   /* atrasou: fica só com os 3 mais novos */
            while (qtd > 3) { free(fila[ini].d); ini = (ini + 1) % NFILA; qtd--; }
            snd_pcm_drop(pcm); snd_pcm_prepare(pcm);
        }
        Pac p = fila[ini]; ini = (ini + 1) % NFILA; qtd--;
        pthread_mutex_unlock(&trava);
        tocando = 1;
        pk->data = p.d; pk->size = p.n;
        if (avcodec_send_packet(cx, pk) == 0)
            while (avcodec_receive_frame(cx, f) == 0) {
                if (f->nb_samples > 0) ms_pacote = f->nb_samples * 1000 / taxa ? f->nb_samples * 1000 / taxa : 20;
                toca(f); av_frame_unref(f);
            }
        free(p.d);
        if (snd_pcm_state(pcm) == SND_PCM_STATE_XRUN) { snd_pcm_prepare(pcm); tocando = 0; }   /* esvaziou: espera de novo */
    }
    av_frame_free(&f); av_packet_free(&pk);
    return NULL;
}

/* desc vem do servidor: "opus/48000/2", "mp2/48000/2" ou "nenhum" */
int audio_inicia(const char *desc) {
    if (!desc || !strncmp(desc, "nenhum", 6)) return 0;
    enum AVCodecID id = !strncmp(desc, "opus", 4) ? AV_CODEC_ID_OPUS : !strncmp(desc, "mp2", 3) ? AV_CODEC_ID_MP2 : AV_CODEC_ID_NONE;
    const char *b = strchr(desc, '/'); if (b) { taxa = atoi(b + 1); b = strchr(b + 1, '/'); if (b) canais = atoi(b + 1); }
    if (taxa < 8000 || canais < 1 || canais > 2) { taxa = 48000; canais = 2; }
    const AVCodec *c = avcodec_find_decoder(id); if (!c) return -1;
    cx = avcodec_alloc_context3(c); cx->sample_rate = taxa; cx->channels = canais;
    cx->channel_layout = canais == 2 ? AV_CH_LAYOUT_STEREO : AV_CH_LAYOUT_MONO;
    if (avcodec_open2(cx, c, NULL) < 0) { avcodec_free_context(&cx); return -1; }
    if (snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK, 0) < 0) { avcodec_free_context(&cx); return -1; }
    if (snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED, canais, taxa, 1, 80000) < 0) {
        snd_pcm_close(pcm); pcm = NULL; avcodec_free_context(&cx); return -1;
    }
    rodando = 1;
    if (pthread_create(&th, NULL, laco, NULL)) { rodando = 0; return -1; }
    return 0;
}
void audio_para(void) {
    if (!rodando) return;
    pthread_mutex_lock(&trava); rodando = 0; pthread_cond_broadcast(&tem); pthread_mutex_unlock(&trava);
    snd_pcm_drop(pcm);   /* desbloqueia um writei pendente */
    pthread_join(th, NULL);
    snd_pcm_close(pcm); pcm = NULL; avcodec_free_context(&cx);
    while (qtd) { free(fila[ini].d); ini = (ini + 1) % NFILA; qtd--; }
}
