/*
 * pagina.c — trabalhador do modo página (0.7, 23/12/2026). Uma thread, dormindo numa condição quando não há pedido:
 *   - mapa:  GET <pref>/pagina?w=&h=  → texto (id, tamanho, pedaços, url, título e uma linha "l" por item);
 *   - pedaço: GET <pref>/pagina/<id>/<k>.png → PNG de paleta → cairo_image_surface (decodificado AQUI, fora da
 *     thread do X). A principal converte em pixmap do X (rolar = cópia no servidor X, sem subir pixels a cada quadro).
 * Pedido de mapa novo cancela os pedaços que ainda não saíram. Pedaços: pilha (o último pedido = o que está na tela).
 * R2 (0.8): modo leitura — GET <pref>/leitura (texto do artigo, Readability no servidor) + imagens reduzidas
 *   (/leitura/img?u=); a diagramação e os pedaços do artigo são feitos aqui (cairo), sem pedir nada ao servidor ao rolar.
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pagina.h"

static Servidor srv; static void (*acorda_fn)(void);
static pthread_mutex_t tr = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t cd = PTHREAD_COND_INITIALIZER;
static int quer_mapa, mapa_w, mapa_h; static int64_t mapa_t;
enum { MAXP = 16 }; static int pilha_id[MAXP], pilha_k[MAXP], npilha;
static Pagina *mapa_pronto; static int mapa_erro;
typedef struct { int id, k; cairo_surface_t *img; long bytes; } Pronto;
static Pronto prontos[8]; static int nprontos;
static int ocupado;
static int quer_leitura, leit_w; static double leit_fonte = 1.0;
/* artigo diagramado (só a thread mexe; o id identifica os pedaços) */
typedef struct { int y, h; char tipo; char *txt; int img; double tam; } Linha;
static struct { int id, w, h; Linha *l; int nl, cap; cairo_surface_t *img[12]; int nimg; } art;
static int leit_seq;

static void *trabalha(void *u);
void pg_inicia(const Servidor *s, void (*acorda)(void)) {
    srv = *s; acorda_fn = acorda;
    pthread_t t; pthread_create(&t, NULL, trabalha, NULL); pthread_detach(t);
}
void pg_pede(int w, int h) {
    pthread_mutex_lock(&tr); quer_mapa = 1; mapa_w = w; mapa_h = h; mapa_t = agora_us(); npilha = 0; pthread_cond_signal(&cd); pthread_mutex_unlock(&tr);
}
void pg_pede_leitura(int w, double fonte) {
    pthread_mutex_lock(&tr); quer_leitura = 1; leit_w = w; leit_fonte = fonte > 0.5 ? fonte : 1.0; mapa_t = agora_us(); npilha = 0; pthread_cond_signal(&cd); pthread_mutex_unlock(&tr);
}
void pg_quer(int id, int k) {
    pthread_mutex_lock(&tr);
    for (int i = 0; i < npilha; i++) if (pilha_id[i] == id && pilha_k[i] == k) {   /* já pedido: sobe para o topo */
        memmove(pilha_id + i, pilha_id + i + 1, sizeof(int) * (npilha - i - 1)); memmove(pilha_k + i, pilha_k + i + 1, sizeof(int) * (npilha - i - 1)); npilha--; break; }
    if (npilha == MAXP) { memmove(pilha_id, pilha_id + 1, sizeof(int) * (MAXP - 1)); memmove(pilha_k, pilha_k + 1, sizeof(int) * (MAXP - 1)); npilha--; }
    pilha_id[npilha] = id; pilha_k[npilha] = k; npilha++;
    pthread_cond_signal(&cd); pthread_mutex_unlock(&tr);
}
int pg_ocupado(void) { pthread_mutex_lock(&tr); int o = ocupado || quer_mapa || quer_leitura || npilha; pthread_mutex_unlock(&tr); return o; }
Pagina *pg_pega_mapa(int *erro) {
    pthread_mutex_lock(&tr); Pagina *p = mapa_pronto; mapa_pronto = NULL; *erro = mapa_erro; mapa_erro = 0; pthread_mutex_unlock(&tr);
    return p;
}
int pg_pega_ladrilho(int *id, int *k, cairo_surface_t **img, long *bytes) {
    pthread_mutex_lock(&tr); int ok = nprontos > 0;
    if (ok) { Pronto p = prontos[0]; memmove(prontos, prontos + 1, sizeof(Pronto) * (nprontos - 1)); nprontos--; *id = p.id; *k = p.k; *img = p.img; *bytes = p.bytes; }
    pthread_mutex_unlock(&tr); return ok;
}
void pg_libera(Pagina *p) {
    if (!p) return;
    for (int i = 0; i < p->nit; i++) free(p->it[i].href);
    free(p->it); free(p);
}
const PgItem *pg_item_em(const Pagina *p, int x, int y) {
    const PgItem *m = NULL; long am = 0;
    for (int f = 0; f <= 6 && !m; f += 6)   /* primeiro exato; senão com 6 px de folga (o dedo não é preciso) */
        for (int i = 0; i < p->nit; i++) {
            const PgItem *it = p->it + i;
            if (x < it->x - f || y < it->y - f || x > it->x + it->w + f || y > it->y + it->h + f) continue;
            long a = (long)it->w * it->h; if (!m || a < am) { m = it; am = a; }
        }
    return m;
}

/* ---- decodificação ---- */
typedef struct { const uint8_t *b; size_t n, p; } Leitor;
static cairo_status_t le_png(void *u, unsigned char *o, unsigned int n) {
    Leitor *l = u; if (l->p + n > l->n) return CAIRO_STATUS_READ_ERROR;
    memcpy(o, l->b + l->p, n); l->p += n; return CAIRO_STATUS_SUCCESS;
}
static Pagina *le_mapa(char *t) {
    Pagina *p = calloc(1, sizeof *p); if (!p) return NULL;
    int cap = 0;
    char *sv = NULL;
    for (char *l = strtok_r(t, "\n", &sv); l; l = strtok_r(NULL, "\n", &sv)) {
        if (l[0] == 'l' && l[1] == '\t') {
            char tipo; int x, y, w, h, m; int n = 0;
            if (sscanf(l + 2, "%c\t%d\t%d\t%d\t%d\t%d\t%n", &tipo, &x, &y, &w, &h, &m, &n) < 6) continue;
            if (p->nit == cap) { cap = cap ? cap * 2 : 128; PgItem *ni = realloc(p->it, sizeof(PgItem) * cap); if (!ni) break; p->it = ni; }
            PgItem *it = p->it + p->nit++; it->tipo = tipo; it->x = x; it->y = y; it->w = w; it->h = h; it->multi = m;
            it->href = n > 0 && l[2 + n] ? strdup(l + 2 + n) : NULL;
        }
        else if (!strncmp(l, "id=", 3)) p->id = atoi(l + 3);
        else if (!strncmp(l, "versao=", 7)) p->versao = atoi(l + 7);
        else if (!strncmp(l, "w=", 2)) p->w = atoi(l + 2);
        else if (!strncmp(l, "h=", 2)) p->h = atoi(l + 2);
        else if (!strncmp(l, "h_total=", 8)) p->h_total = atoi(l + 8);
        else if (!strncmp(l, "ladrilho=", 9)) p->lad = atoi(l + 9);
        else if (!strncmp(l, "n=", 2)) p->n = atoi(l + 2);
        else if (!strncmp(l, "sy=", 3)) p->sy = atoi(l + 3);
        else if (!strncmp(l, "tempo_ms=", 9)) p->ms_servidor = atoi(l + 9);
        else if (!strncmp(l, "url=", 4)) snprintf(p->url, sizeof p->url, "%s", l + 4);
        else if (!strncmp(l, "titulo=", 7)) snprintf(p->titulo, sizeof p->titulo, "%s", l + 7);
    }
    if (p->id <= 0 || p->w <= 0 || p->h <= 0 || p->lad <= 0 || p->n <= 0) { pg_libera(p); return NULL; }
    return p;
}
/* ---- R2: modo leitura ---- */
enum { LAD_LEIT = 1024 };
static void art_solta(void) {
    for (int i = 0; i < art.nl; i++) free(art.l[i].txt);
    free(art.l); art.l = NULL; art.nl = art.cap = 0;
    for (int i = 0; i < art.nimg; i++) cairo_surface_destroy(art.img[i]);
    art.nimg = 0; art.id = 0;
}
static void art_poe(int y, int h, char tipo, const char *t, size_t n, int img, double tam) {
    if (art.nl == art.cap) { int c = art.cap ? art.cap * 2 : 256; Linha *nl = realloc(art.l, sizeof(Linha) * c); if (!nl) return; art.l = nl; art.cap = c; }
    Linha *l = art.l + art.nl++; l->y = y; l->h = h; l->tipo = tipo; l->img = img; l->tam = tam;
    l->txt = t ? strndup(t, n) : NULL;
}
static void fonte(cairo_t *c, char tipo, double tam) {
    cairo_select_font_face(c, "DejaVu Sans", 0, tipo == 'h' || tipo == 'T' ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(c, tam);
}
/* quebra o parágrafo em linhas que cabem em larg (por palavras; palavra maior que a linha vai sozinha) */
static int diagrama(cairo_t *c, int y, char tipo, const char *t, double tam, int larg) {
    fonte(c, tipo, tam); int lh = (int)(tam * 1.45 + 0.5);
    const char *ini = t;
    while (*ini) {
        while (*ini == ' ') ini++;
        if (!*ini) break;
        const char *fim = ini, *bom = NULL;
        for (;;) {
            const char *p = fim; while (*p && *p != ' ') p++;
            char tmp[2048]; size_t n = (size_t)(p - ini); if (n >= sizeof tmp) n = sizeof tmp - 1;
            memcpy(tmp, ini, n); tmp[n] = 0;
            cairo_text_extents_t te; cairo_text_extents(c, tmp, &te);
            if (te.x_advance > larg && bom) break;
            bom = p; fim = p;
            if (!*p || te.x_advance > larg) break;
            fim = p + 1;
        }
        art_poe(y, lh, tipo, ini, (size_t)(bom - ini), -1, tam); y += lh;
        ini = bom;
    }
    return y;
}
static Pagina *faz_leitura(int w, double f, int *erro) {
    uint8_t *b; size_t n; int cod = http_get(&srv, "/leitura", &b, &n, 20);
    registra("modo leitura: artigo HTTP %d, %zu bytes", cod, n);
    if (cod != 200 || !b) { free(b); *erro = cod == -1 ? -1 : cod ? cod : -1; return NULL; }
    pthread_mutex_lock(&tr); art_solta(); pthread_mutex_unlock(&tr);
    Pagina *p = calloc(1, sizeof *p); if (!p) { free(b); return NULL; }
    cairo_surface_t *s1 = cairo_image_surface_create(CAIRO_FORMAT_RGB24, 4, 4); cairo_t *c = cairo_create(s1);
    int marg = w > 600 ? 36 : 18, larg = w - 2 * marg, y = 24;
    char *sv = NULL;
    for (char *l = strtok_r((char *)b, "\n", &sv); l; l = strtok_r(NULL, "\n", &sv)) {
        if (!strncmp(l, "titulo=", 7)) { snprintf(p->titulo, sizeof p->titulo, "%s", l + 7); if (l[7]) y = diagrama(c, y, 'T', l + 7, 25 * f, larg) + 14; }
        else if (!strncmp(l, "url=", 4)) snprintf(p->url, sizeof p->url, "%s", l + 4);
        else if (l[0] == 'h' && l[1] == ' ') y = diagrama(c, y + 12, 'h', l + 2, 21 * f, larg) + 6;
        else if (l[0] == 'p' && l[1] == ' ') y = diagrama(c, y, 'p', l + 2, 18 * f, larg) + (int)(10 * f);
        else if (l[0] == 'l' && l[1] == ' ') { char t[4100]; snprintf(t, sizeof t, "•  %s", l + 2); y = diagrama(c, y, 'l', t, 18 * f, larg) + 4; }
        else if (l[0] == 'i' && l[1] == ' ' && art.nimg < 12 && y < 30 * LAD_LEIT) {
            char e[1600], cam[1700]; size_t k = 0;
            for (const char *q = l + 2; *q && k + 4 < sizeof e; q++) {   /* %-codifica o endereço da imagem */
                unsigned char ch = (unsigned char)*q;
                if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || strchr("-_.~", ch)) e[k++] = (char)ch;
                else { static const char H[] = "0123456789ABCDEF"; e[k++] = '%'; e[k++] = H[ch >> 4]; e[k++] = H[ch & 15]; }
            }
            e[k] = 0; snprintf(cam, sizeof cam, "/leitura/img?u=%s", e);
            uint8_t *ib; size_t in; int ic = http_get(&srv, cam, &ib, &in, 15);
            if (ic == 200 && in > 8) {
                Leitor lr = {ib, in, 0}; cairo_surface_t *im = cairo_image_surface_create_from_png_stream(le_png, &lr);
                if (cairo_surface_status(im) == CAIRO_STATUS_SUCCESS && cairo_image_surface_get_width(im) >= 40 && cairo_image_surface_get_height(im) >= 30) {
                    double iw = cairo_image_surface_get_width(im), ih = cairo_image_surface_get_height(im), e2 = iw > larg ? larg / iw : 1.0;
                    int h = (int)(ih * e2);
                    art.img[art.nimg] = im; art_poe(y + 6, h, 'i', NULL, 0, art.nimg++, e2); y += h + 18;
                } else cairo_surface_destroy(im);
            }
            free(ib);
        }
        if (y > 30 * LAD_LEIT) break;   /* artigo enorme: corta em ~30 mil px */
    }
    cairo_destroy(c); cairo_surface_destroy(s1); free(b);
    if (art.nl == 0) { art_poe(y, 30, 'p', "(a página não tem um artigo para ler)", 38, -1, 18 * f); y += 40; }
    y += 40;
    p->id = art.id = 1000000 + ++leit_seq; art.w = w; art.h = y;
    p->versao = 0; p->w = w; p->h = p->h_total = y; p->lad = LAD_LEIT; p->n = (y + LAD_LEIT - 1) / LAD_LEIT; p->leitura = 1;
    registra("modo leitura: %d linhas, %d imagens, %d px", art.nl, art.nimg, y);
    return p;
}
static cairo_surface_t *desenha_artigo(int k) {
    int y0 = k * LAD_LEIT, h = art.h - y0 < LAD_LEIT ? art.h - y0 : LAD_LEIT;
    if (h <= 0) return NULL;
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, art.w, h); cairo_t *c = cairo_create(s);
    cairo_set_source_rgb(c, 0.984, 0.973, 0.945); cairo_paint(c);   /* papel */
    int marg = art.w > 600 ? 36 : 18;
    for (int i = 0; i < art.nl; i++) {
        Linha *l = art.l + i;
        if (l->y + l->h < y0 || l->y > y0 + h) continue;
        if (l->tipo == 'i') {
            cairo_surface_t *im = art.img[l->img]; double e = l->tam, iw = cairo_image_surface_get_width(im) * e;
            cairo_save(c); cairo_translate(c, (art.w - iw) / 2, l->y - y0); cairo_scale(c, e, e);
            cairo_set_source_surface(c, im, 0, 0); cairo_paint(c); cairo_restore(c);
            continue;
        }
        fonte(c, l->tipo, l->tam);
        if (l->tipo == 'T' || l->tipo == 'h') cairo_set_source_rgb(c, 0.05, 0.08, 0.12); else cairo_set_source_rgb(c, 0.13, 0.13, 0.13);
        cairo_move_to(c, marg, l->y - y0 + l->h * 0.78); cairo_show_text(c, l->txt); cairo_new_path(c);
    }
    cairo_destroy(c); cairo_surface_flush(s);
    return s;
}
void pg_leitura_resumo(char *ini, size_t ni, char *fim, size_t nf, int *nimg) {
    pthread_mutex_lock(&tr);
    size_t k = 0; ini[0] = fim[0] = 0; *nimg = art.nimg;
    for (int i = 0; i < art.nl && k + 2 < ni; i++) if (art.l[i].txt) k += (size_t)snprintf(ini + k, ni - k, "%s ", art.l[i].txt);
    if (k >= ni) ini[ni - 1] = 0;
    for (int i = art.nl - 1; i >= 0; i--) if (art.l[i].txt) { snprintf(fim, nf, "%s", art.l[i].txt); break; }
    pthread_mutex_unlock(&tr);
}
static void *trabalha(void *u) {
    (void)u;
    for (;;) {
        pthread_mutex_lock(&tr);
        while (!quer_mapa && !quer_leitura && !npilha) { ocupado = 0; pthread_cond_wait(&cd, &tr); }
        ocupado = 1;
        if (quer_mapa) {
            int w = mapa_w, h = mapa_h; int64_t t0 = mapa_t; quer_mapa = 0;
            pthread_mutex_unlock(&tr);
            char cam[64]; snprintf(cam, sizeof cam, "/pagina?w=%d&h=%d", w, h);
            uint8_t *b; size_t n; int cod = http_get(&srv, cam, &b, &n, 8);
            Pagina *p = cod == 200 ? le_mapa((char *)b) : NULL; free(b);
            if (p) p->t_pedido = t0;
            registra("modo página: mapa %s (HTTP %d, %d itens)", p ? "ok" : "falhou", cod, p ? p->nit : 0);
            pthread_mutex_lock(&tr);
            if (quer_mapa) { pg_libera(p); pthread_mutex_unlock(&tr); continue; }   /* já pediram outro */
            pg_libera(mapa_pronto); mapa_pronto = p; mapa_erro = p ? 0 : cod == -1 ? -1 : cod ? cod : -1;
            pthread_mutex_unlock(&tr);
            acorda_fn();
            continue;
        }
        if (quer_leitura) {
            int w = leit_w; double f = leit_fonte; int64_t t0 = mapa_t; quer_leitura = 0;
            pthread_mutex_unlock(&tr);
            Pagina *p = faz_leitura(w, f, &mapa_erro);
            if (p) p->t_pedido = t0;
            pthread_mutex_lock(&tr);
            if (quer_mapa || quer_leitura) { pg_libera(p); pthread_mutex_unlock(&tr); continue; }
            pg_libera(mapa_pronto); mapa_pronto = p;
            pthread_mutex_unlock(&tr);
            acorda_fn();
            continue;
        }
        int id = pilha_id[npilha - 1], k = pilha_k[npilha - 1]; npilha--;
        pthread_mutex_unlock(&tr);
        if (art.id && id == art.id) {   /* pedaço do artigo: desenhado aqui */
            cairo_surface_t *img = desenha_artigo(k);
            pthread_mutex_lock(&tr);
            if (nprontos < 8) prontos[nprontos++] = (Pronto){id, k, img, 0}; else if (img) cairo_surface_destroy(img);
            pthread_mutex_unlock(&tr);
            acorda_fn();
            continue;
        }
        char cam[64]; snprintf(cam, sizeof cam, "/pagina/%d/%d.png", id, k);
        uint8_t *b; size_t n; int cod = http_get(&srv, cam, &b, &n, 15);
        cairo_surface_t *img = NULL;
        if (cod == 200 && n > 8) {
            Leitor l = {b, n, 0}; img = cairo_image_surface_create_from_png_stream(le_png, &l);
            if (cairo_surface_status(img) != CAIRO_STATUS_SUCCESS) { cairo_surface_destroy(img); img = NULL; }
        }
        free(b);
        if (!img) registra("modo página: pedaço %d/%d falhou (HTTP %d)", id, k, cod);
        pthread_mutex_lock(&tr);
        if (nprontos < 8) prontos[nprontos++] = (Pronto){id, k, img, (long)n};
        else if (img) cairo_surface_destroy(img);
        pthread_mutex_unlock(&tr);
        acorda_fn();
    }
    return NULL;
}
