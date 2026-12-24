/* desenho-gl.h — desenhista GLES2 do Brisa Tela (ver desenho-gl.c). Tudo na thread principal (dona do EGL). */
#ifndef TELA_DESENHO_GL_H
#define TELA_DESENHO_GL_H
#include "decod.h"

/* onde o quadro foi parar na janela (para converter toque → pixel remoto) */
typedef struct { double ox, oy, dw, dh; int qw, qh; } Mapa;

int  gl_inicia(void *dpy_x11, unsigned long janela);   /* 0 = ok */
void gl_quadro(const Quadro *q);                       /* envia os planos para as texturas (depois: solta) */
void gl_desenha(int vw, int vh, Mapa *m);              /* desenha o último quadro, com a proporção, e troca */
void gl_fecha(void);
#endif
