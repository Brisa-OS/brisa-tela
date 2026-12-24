/*
 * desenho-gl.c — DESENHISTA do Brisa Tela: recebe um Quadro (decod.h) e mostra na janela de vídeo com OpenGL ES 2
 * (Mali-400 pelo lima). A GPU faz YUV→RGB (BT.601, faixa limitada) e a escala até 800x480: a CPU só envia os
 * planos (glTexSubImage2D). Mesmo esquema do package/videos.
 *  - QF_I420: 3 texturas LUMINANCE do tamanho do PASSO do libavcodec (sem copiar para tirar o alinhamento; o
 *    shader só lê a parte visível).
 *  - QF_NV12: Y (LUMINANCE) + UV (LUMINANCE_ALPHA).
 *  - QF_NV12_32L32: desladrilha na CPU (blocos 32x32, ~1 ms/quadro em 480p no A13) e cai no NV12.
 *  - QF_DMABUF_32L32: reservado (fase VPU 2): trazer o desladrilhador em shader + importação EGL do videos 3.0.
 */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "desenho-gl.h"

static EGLDisplay edpy; static EGLSurface esurf; static EGLContext ectx;
static GLuint prog_i420, prog_nv12, tex[3], vbo;
static int tw[3], th[3];          /* tamanho alocado de cada textura */
static int fmt_atual, qw, qh;     /* último quadro enviado */
static float esc_y, esc_uv;       /* parte visível / largura da textura (passo) */
static unsigned char *dl_y, *dl_uv; static size_t dl_tam;

static const char *VS = "attribute vec2 p; attribute vec2 t; varying vec2 v; void main(){ v=t; gl_Position=vec4(p,0.0,1.0); }";
static const char *FS_I420 =
    "precision mediump float; varying vec2 v; uniform sampler2D ty, tu, tv; uniform float ey, euv;\n"
    "void main(){ float y=1.1643*(texture2D(ty,vec2(v.x*ey,v.y)).r-0.0625);\n"
    " float u=texture2D(tu,vec2(v.x*euv,v.y)).r-0.5, w=texture2D(tv,vec2(v.x*euv,v.y)).r-0.5;\n"
    " gl_FragColor=vec4(y+1.5958*w, y-0.39173*u-0.8129*w, y+2.017*u, 1.0); }";
static const char *FS_NV12 =
    "precision mediump float; varying vec2 v; uniform sampler2D ty, tu; uniform float ey, euv;\n"
    "void main(){ float y=1.1643*(texture2D(ty,vec2(v.x*ey,v.y)).r-0.0625); vec2 c=texture2D(tu,vec2(v.x*euv,v.y)).ra-0.5;\n"
    " gl_FragColor=vec4(y+1.5958*c.y, y-0.39173*c.x-0.8129*c.y, y+2.017*c.x, 1.0); }";

static GLuint sombreador(GLenum t, const char *src) {
    GLuint s = glCreateShader(t); glShaderSource(s, 1, &src, NULL); glCompileShader(s);
    GLint ok; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char l[512]; glGetShaderInfoLog(s, sizeof l, NULL, l); fprintf(stderr, "tela: shader: %s\n", l); }
    return s;
}
static GLuint programa(const char *fs) {
    GLuint p = glCreateProgram();
    glAttachShader(p, sombreador(GL_VERTEX_SHADER, VS)); glAttachShader(p, sombreador(GL_FRAGMENT_SHADER, fs));
    glBindAttribLocation(p, 0, "p"); glBindAttribLocation(p, 1, "t"); glLinkProgram(p);
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p, "ty"), 0); glUniform1i(glGetUniformLocation(p, "tu"), 1);
    GLint tv = glGetUniformLocation(p, "tv"); if (tv >= 0) glUniform1i(tv, 2);
    return p;
}

int gl_inicia(void *dpy_x11, unsigned long janela) {
    edpy = eglGetDisplay((EGLNativeDisplayType)dpy_x11);
    if (edpy == EGL_NO_DISPLAY || !eglInitialize(edpy, NULL, NULL)) return -1;
    EGLint at[] = {EGL_RED_SIZE, 5, EGL_GREEN_SIZE, 6, EGL_BLUE_SIZE, 5, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                   EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_NONE};
    EGLConfig cfg; EGLint n;
    if (!eglChooseConfig(edpy, at, &cfg, 1, &n) || n < 1) return -1;
    esurf = eglCreateWindowSurface(edpy, cfg, (EGLNativeWindowType)janela, NULL);
    EGLint ca[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    ectx = eglCreateContext(edpy, cfg, EGL_NO_CONTEXT, ca);
    if (esurf == EGL_NO_SURFACE || ectx == EGL_NO_CONTEXT || !eglMakeCurrent(edpy, esurf, esurf, ectx)) return -1;
    prog_i420 = programa(FS_I420); prog_nv12 = programa(FS_NV12);
    glGenTextures(3, tex);
    for (int i = 0; i < 3; i++) {
        glBindTexture(GL_TEXTURE_2D, tex[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    glGenBuffers(1, &vbo); glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    eglSwapInterval(edpy, 0);   /* latência: não esperar o vblank */
    return 0;
}

static void envia_textura(int i, GLenum formato, int w, int h, const void *dados) {
    glActiveTexture(GL_TEXTURE0 + i); glBindTexture(GL_TEXTURE_2D, tex[i]);
    if (tw[i] != w || th[i] != h) { glTexImage2D(GL_TEXTURE_2D, 0, formato, w, h, 0, formato, GL_UNSIGNED_BYTE, dados); tw[i] = w; th[i] = h; }
    else glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, formato, GL_UNSIGNED_BYTE, dados);
}
/* NV12_32L32 → NV12 linear (do package/videos) */
static void desladrilha(const unsigned char *src, int tiles_x, unsigned char *dst, int w, int h) {
    for (int ty = 0; ty * 32 < h; ty++)
        for (int tx = 0; tx * 32 < w; tx++) {
            const unsigned char *t = src + ((size_t)ty * tiles_x + tx) * 1024;
            int cw = w - tx * 32 < 32 ? w - tx * 32 : 32;
            for (int r = 0; r < 32 && ty * 32 + r < h; r++) memcpy(dst + (size_t)(ty * 32 + r) * w + tx * 32, t + r * 32, cw);
        }
}

void gl_quadro(const Quadro *q) {
    int w = q->w, h = q->h, hc = (h + 1) / 2;
    if (q->fmt == QF_I420) {
        envia_textura(0, GL_LUMINANCE, q->passo[0], h, q->p[0]);
        envia_textura(1, GL_LUMINANCE, q->passo[1], hc, q->p[1]);
        envia_textura(2, GL_LUMINANCE, q->passo[2], hc, q->p[2]);
        esc_y = (float)w / q->passo[0]; esc_uv = (float)((w + 1) / 2) / q->passo[1];
    } else if (q->fmt == QF_NV12 || q->fmt == QF_NV12_32L32) {
        const unsigned char *py = q->p[0], *puv = q->p[1]; int sy = q->passo[0], suv = q->passo[1];
        if (q->fmt == QF_NV12_32L32) {
            size_t precisa = (size_t)w * h;
            if (precisa > dl_tam) { free(dl_y); free(dl_uv); dl_y = malloc(precisa); dl_uv = malloc(precisa / 2 + w); dl_tam = precisa; }
            int tx = q->passo[0] > 0 ? q->passo[0] : (w + 31) / 32;   /* ladrilhos por linha (GstVideoMeta do VPU) */
            desladrilha(q->p[0], tx, dl_y, w, h); desladrilha(q->p[1], tx, dl_uv, w, hc);
            py = dl_y; puv = dl_uv; sy = w; suv = w;
        }
        envia_textura(0, GL_LUMINANCE, sy, h, py);
        envia_textura(1, GL_LUMINANCE_ALPHA, suv / 2, hc, puv);
        esc_y = (float)w / sy; esc_uv = (float)((w + 1) / 2) / (suv / 2);
    } else return;   /* QF_DMABUF_32L32: fase VPU 2 */
    fmt_atual = q->fmt; qw = w; qh = h;
}

void gl_desenha(int vw, int vh, Mapa *m) {
    glViewport(0, 0, vw, vh); glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
    m->ox = 0; m->oy = 0; m->dw = vw; m->dh = vh; m->qw = qw; m->qh = qh;
    if (fmt_atual && qw > 0 && qh > 0) {
        double ej = (double)vw / vh, eq = (double)qw / qh, sx = 1, sy = 1;
        if (eq > ej) sy = ej / eq; else sx = eq / ej;
        m->dw = vw * sx; m->dh = vh * sy; m->ox = (vw - m->dw) / 2; m->oy = (vh - m->dh) / 2;
        GLfloat v[] = {-sx, -sy, 0, 1,  sx, -sy, 1, 1,  -sx, sy, 0, 0,  sx, sy, 1, 0};
        GLuint p = fmt_atual == QF_I420 ? prog_i420 : prog_nv12;
        glUseProgram(p);
        glUniform1f(glGetUniformLocation(p, "ey"), esc_y); glUniform1f(glGetUniformLocation(p, "euv"), esc_uv);
        glBindBuffer(GL_ARRAY_BUFFER, vbo); glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STREAM_DRAW);
        glEnableVertexAttribArray(0); glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
        glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);
        for (int i = 0; i < 3; i++) { glActiveTexture(GL_TEXTURE0 + i); glBindTexture(GL_TEXTURE_2D, tex[i]); }
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    eglSwapBuffers(edpy, esurf);
}

void gl_fecha(void) {
    if (edpy == EGL_NO_DISPLAY) return;
    eglMakeCurrent(edpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (ectx) eglDestroyContext(edpy, ectx);
    if (esurf) eglDestroySurface(edpy, esurf);
    eglTerminate(edpy); free(dl_y); free(dl_uv);
}
