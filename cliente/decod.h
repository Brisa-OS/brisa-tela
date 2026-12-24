/*
 * decod.h — interface entre o FLUXO (rede), o DECODIFICADOR de vídeo e o DESENHISTA (GLES2) do Brisa Tela.
 *
 * Contrato (combinado com quem conserta o VPU/cedrus; ver docs/24-tela-remota.md §4.3):
 *  - A thread do fluxo chama envia() com UMA unidade de acesso H.264 Annex-B (um quadro inteiro, SPS/PPS
 *    repetidos antes de cada quadro-chave) e, logo depois, pega() até devolver 0. Nada bloqueia por mais que
 *    a decodificação de um quadro.
 *  - pega() devolve no máximo um quadro por chamada: planos legíveis pela CPU (QF_I420/NV12/NV12_32L32) ou, em
 *    QF_DMABUF_32L32, só os descritores do dma-buf do VPU para a GPU importar (zero cópia, como o videos 3.0).
 *  - A thread PRINCIPAL (a do EGL) é quem desenha e depois chama solta(). solta() precisa ser segura entre
 *    threads (o decodificador recicla o buffer). Enquanto o quadro não for solto o decodificador não pode
 *    reescrever a memória dele: com poucos buffers no VPU, o fluxo guarda no máximo 1 quadro pendente e solta o
 *    anterior antes de publicar o novo.
 *  - ts_us é o carimbo do servidor (relógio MONOTONIC dele, µs, instante da captura) que veio com o quadro:
 *    o app calcula a latência com ele. O decodificador só repassa (H.264 Baseline: sem reordenação).
 */
#ifndef TELA_DECOD_H
#define TELA_DECOD_H
#include <stddef.h>
#include <stdint.h>

enum {
    QF_I420 = 1,        /* 3 planos (software: libavcodec) */
    QF_NV12,            /* Y + UV intercalado, linear (VPU com desladrilhamento feito, ou outro decodificador) */
    QF_NV12_32L32,      /* Y + UV em ladrilhos 32x32 (saída crua do cedrus): o desenhista desladrilha */
    QF_DMABUF_32L32     /* zero cópia: fd[]/desloc[] do VPU; a GPU importa como R8 (Y) e GR88 (UV) "um ladrilho por
                           linha" e desladrilha no shader (docs/23 §4, package/videos 3.0). Fase VPU 2. */
};

typedef struct Quadro {
    int fmt, w, h;                       /* w/h visíveis (sem o alinhamento do decodificador) */
    const uint8_t *p[3]; int passo[3];   /* planos em memória da CPU (QF_I420/NV12/NV12_32L32) */
    int fd[2]; uint32_t desloc[2], pitch[2];   /* QF_DMABUF_32L32 */
    int64_t ts_us;                       /* captura no servidor */
    void *dono, *dono2;                  /* uso interno do decodificador (solta) */
    struct Decod *de;                    /* quem entregou (solta pelo dono certo, mesmo depois de trocar de decodificador) */
} Quadro;

typedef struct Decod Decod;
struct Decod {
    const char *nome;                    /* aparece na barra: "software (CPU)", "VPU" */
    int  (*envia)(Decod *, const uint8_t *au, size_t n, int64_t ts_us, int chave);   /* 0 = ok, <0 = erro */
    int  (*pega)(Decod *, Quadro *q);    /* 1 = entregou um quadro; 0 = nada agora */
    void (*solta)(Decod *, Quadro *q);   /* devolve o quadro (qualquer thread) */
    void (*fecha)(Decod *);
    void (*rapido)(Decod *, int ligado); /* opcional (pode ser NULL): corta qualidade para acompanhar (filtro) */
    void (*ao_quadro)(Decod *);          /* opcional, do APP: decodificador assíncrono (VPU) avisa que há quadro (outra thread) */
    void *priv;
};

Decod *decod_lavc_abre(void);   /* software, libavcodec (FFmpeg 4.4 da imagem) */
Decod *decod_vpu_abre(void);    /* VPU cedrus (V4L2 stateless); NULL enquanto não existir/funcionar */
#endif
