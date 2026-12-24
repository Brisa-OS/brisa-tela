/* despacho.c — classifica endereços para o despacho do Navegador Brisa (R3). Ver despacho.h. */
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include "despacho.h"

static int id_yt(const char *p, char *id, size_t n) {   /* 11 caracteres [A-Za-z0-9_-] */
    size_t k = 0;
    while (p[k] && (isalnum((unsigned char)p[k]) || p[k] == '_' || p[k] == '-')) k++;
    if (k != 11 || n < 12) return 0;
    memcpy(id, p, 11); id[11] = 0; return 1;
}
static const char *DOCS[] = {"pdf", "epub", "cbz", "txt", "xps", "fb2", "mobi", NULL};
static const char *VIDS[] = {"mp4", "webm", "mkv", "mov", "m4v", "ogv", "avi", NULL};

int desp_tipo(const char *u, char *id, size_t nid) {
    if (!u || !id || !nid) return D_NADA;
    id[0] = 0;
    const char *h = strstr(u, "://"); if (!h) return D_NADA;
    if (strncmp(u, "http", 4)) return D_NADA;
    h += 3;
    const char *barra = strchr(h, '/'); size_t hl = barra ? (size_t)(barra - h) : strlen(h);
    char host[128]; if (hl >= sizeof host) return D_NADA;
    for (size_t i = 0; i < hl; i++) host[i] = (char)tolower((unsigned char)h[i]);
    host[hl] = 0;
    char *dp = strchr(host, ':'); if (dp) *dp = 0;
    const char *cam = barra ? barra : "/";
    /* YouTube */
    if (!strcmp(host, "youtu.be")) return id_yt(cam + 1, id, nid) ? D_YT : D_NADA;
    if (!strcmp(host, "youtube.com") || !strcmp(host, "www.youtube.com") || !strcmp(host, "m.youtube.com") || !strcmp(host, "music.youtube.com")) {
        if (!strncmp(cam, "/watch", 6)) {
            const char *v = strstr(cam, "?v="); if (!v) v = strstr(cam, "&v=");
            return v && id_yt(v + 3, id, nid) ? D_YT : D_NADA;
        }
        if (!strncmp(cam, "/shorts/", 8)) return id_yt(cam + 8, id, nid) ? D_YT : D_NADA;
        if (!strncmp(cam, "/live/", 6)) return id_yt(cam + 6, id, nid) ? D_YT : D_NADA;
        return D_NADA;
    }
    /* extensão do caminho (sem ?query e #âncora) */
    size_t cl = strcspn(cam, "?#");
    const char *fim = cam + cl, *ponto = NULL;
    for (const char *p = fim; p > cam; p--) { if (p[-1] == '/') break; if (p[-1] == '.') { ponto = p; break; } }
    if (!ponto || fim - ponto > 5 || fim == ponto) return D_NADA;
    char ext[8]; size_t el = (size_t)(fim - ponto);
    for (size_t i = 0; i < el; i++) ext[i] = (char)tolower((unsigned char)ponto[i]);
    ext[el] = 0;
    for (int i = 0; DOCS[i]; i++) if (!strcmp(ext, DOCS[i])) { snprintf(id, nid, "%s", ext); return D_DOC; }
    for (int i = 0; VIDS[i]; i++) if (!strcmp(ext, VIDS[i])) { snprintf(id, nid, "%s", ext); return D_VIDEO; }
    return D_NADA;
}
void desp_codifica(const char *s, char *o, size_t n) {
    static const char H[] = "0123456789ABCDEF"; size_t k = 0;
    for (; *s && k + 4 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o[k++] = (char)c;
        else { o[k++] = '%'; o[k++] = H[c >> 4]; o[k++] = H[c & 15]; }
    }
    if (n) o[k < n ? k : n - 1] = 0;
}
void desp_nome(const char *u, const char *ext, char *o, size_t n) {
    const char *cam = strstr(u, "://"); cam = cam ? strchr(cam + 3, '/') : NULL;
    char b[128] = ""; size_t k = 0;
    if (cam) {
        size_t cl = strcspn(cam, "?#"); const char *ini = cam + cl;
        while (ini > cam && ini[-1] != '/') ini--;
        for (const char *p = ini; p < cam + cl && k + 1 < sizeof b; p++) {
            unsigned char c = (unsigned char)*p;
            if (c == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {   /* %20 → espaço etc. */
                unsigned v; sscanf(p + 1, "%2x", &v); c = (unsigned char)v; p += 2;
            }
            b[k++] = (char)(c == '/' || c == '\\' || c == '\'' || c == '"' || c < 32 ? '_' : c);
        }
    }
    b[k] = 0;
    if (!b[0] || b[0] == '.') snprintf(b, sizeof b, "documento.%s", ext && *ext ? ext : "bin");
    snprintf(o, n, "%s", b);
}
