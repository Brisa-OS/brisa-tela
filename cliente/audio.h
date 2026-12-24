/* audio.h — som do Brisa Tela (ver audio.c) */
#ifndef TELA_AUDIO_H
#define TELA_AUDIO_H
#include <stddef.h>
#include <stdint.h>
int  audio_inicia(const char *desc);          /* "opus/48000/2" | "mp2/48000/2" | "nenhum"; 0 = ok */
void audio_poe(const uint8_t *d, size_t n);   /* um pacote (thread do fluxo); copia */
int  audio_fila_ms(void);
void audio_para(void);
#endif
