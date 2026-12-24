/*
 * rede.c — HTTP mínimo do Brisa Tela (sem bibliotecas: o tablet já tem o curl, mas aqui é só socket).
 *  - FLUXO: "GET <pref>/fluxo HTTP/1.0" (HTTP/1.0 para o nginx não usar "chunked": os bytes chegam crus) e
 *    leitura bloqueante dos pacotes BTL1. SO_RCVTIMEO de 5 s: o servidor manda pelo menos um 'K' por segundo,
 *    então 5 s de silêncio = conexão morta → o app reconecta.
 *  - COMANDOS: POST <pref>/e numa conexão mantida (keep-alive), TCP_NODELAY, cabeçalho e corpo num write só
 *    (senão o Nagle segura 40 ms). A thread dorme na condição; sem comando por 2 s, manda um ping ("p") e
 *    pede a página ("i").
 */
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "rede.h"

int64_t agora_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000; }

void registra(const char *fmt, ...) {   /* diagnóstico em RAM (/tmp), no máximo ~64 KB */
    static FILE *f; if (!f) { f = fopen("/tmp/tela.log", "a"); if (!f) return; setvbuf(f, NULL, _IOLBF, 0); }
    if (ftell(f) > 65536) { if (!freopen("/tmp/tela.log", "w", f)) return; }
    time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
    fprintf(f, "%02d:%02d:%02d ", tm.tm_hour, tm.tm_min, tm.tm_sec);
    va_list a; va_start(a, fmt); vfprintf(f, fmt, a); va_end(a); fputc('\n', f);
}

int rede_le_url(const char *url, Servidor *s) {
    char tok[128]; snprintf(tok, sizeof tok, "%s", s->token);   /* o token vem da configuração, não da URL */
    memset(s, 0, sizeof *s); snprintf(s->token, sizeof s->token, "%s", tok);
    if (strncmp(url, "http://", 7)) return -1;
    const char *h = url + 7, *barra = strchr(h, '/'), *dp = strchr(h, ':');
    size_t nh = barra ? (size_t)(barra - h) : strlen(h);
    s->porta = 80;
    if (dp && (!barra || dp < barra)) { s->porta = atoi(dp + 1); nh = (size_t)(dp - h); }
    if (nh == 0 || nh >= sizeof s->host) return -1;
    memcpy(s->host, h, nh); s->host[nh] = 0;
    snprintf(s->pref, sizeof s->pref, "%s", barra ? barra : "/tela");
    size_t l = strlen(s->pref); while (l > 1 && s->pref[l - 1] == '/') s->pref[--l] = 0;
    return 0;
}

/* conecta com prazo (o Wi-Fi do tablet pode estar caído: nada de connect() pendurado por minutos) */
static int conecta(const char *host, int porta, int prazo_ms) {
    struct addrinfo dica = {0}, *r = NULL; dica.ai_family = AF_INET; dica.ai_socktype = SOCK_STREAM;
    char ps[8]; snprintf(ps, sizeof ps, "%d", porta);
    if (getaddrinfo(host, ps, &dica, &r) || !r) return -1;
    int fd = socket(r->ai_family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) { freeaddrinfo(r); return -1; }
    int fl = fcntl(fd, F_GETFL); fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    int ok = connect(fd, r->ai_addr, r->ai_addrlen) == 0;
    freeaddrinfo(r);
    if (!ok && errno == EINPROGRESS) {
        struct pollfd p = {fd, POLLOUT, 0}; int e = 0; socklen_t el = sizeof e;
        ok = poll(&p, 1, prazo_ms) == 1 && !getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el) && e == 0;
    }
    if (!ok) { close(fd); return -1; }
    fcntl(fd, F_SETFL, fl);
    int um = 1; setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &um, sizeof um);
    struct timeval tv = {5, 0}; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv); setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    return fd;
}
static int le_tudo(int fd, void *b, size_t n) {
    size_t t = 0;
    while (t < n) { ssize_t r = read(fd, (char *)b + t, n - t); if (r <= 0) { if (r < 0 && errno == EINTR) continue; if (r == 0) errno = 0; return -1; } t += (size_t)r; }
    return 0;
}
static int escreve_tudo(int fd, const void *b, size_t n) {
    size_t t = 0;
    while (t < n) { ssize_t r = write(fd, (const char *)b + t, n - t); if (r <= 0) { if (r < 0 && errno == EINTR) continue; return -1; } t += (size_t)r; }
    return 0;
}
/* lê o cabeçalho HTTP até a linha vazia; devolve o código e o Content-Length (-1 se não houver) */
static int le_cabecalho(int fd, long *clen) {
    char l[512]; size_t n = 0; int cod = -1, linha = 0; *clen = -1;
    for (;;) {
        char c; if (read(fd, &c, 1) != 1) return -1;
        if (c != '\n') { if (n < sizeof l - 1) l[n++] = c; continue; }
        if (n && l[n - 1] == '\r') n--;
        l[n] = 0;
        if (n == 0) return cod;
        if (linha++ == 0) { const char *e = strchr(l, ' '); cod = e ? atoi(e + 1) : -1; }
        else if (!strncasecmp(l, "content-length:", 15)) *clen = atol(l + 15);
        n = 0;
    }
}

int fluxo_abre(const Servidor *s, int w, int h) {
    int fd = conecta(s->host, s->porta, 4000); if (fd < 0) return -1;
    char req[600], tam[40] = "";
    if (w > 0 && h > 0) snprintf(tam, sizeof tam, "?w=%d&h=%d", w, h);
    int n = snprintf(req, sizeof req, "GET %s/fluxo%s HTTP/1.0\r\nHost: %s\r\nX-Tela-Token: %s\r\nUser-Agent: brisa-tela/0.2\r\n\r\n",
                     s->pref, tam, s->host, s->token);
    long cl; int cod = -1;
    if (escreve_tudo(fd, req, (size_t)n) || (cod = le_cabecalho(fd, &cl)) != 200) { close(fd); return cod == 403 ? -2 : -1; }
    int buf = 256 * 1024; setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buf, sizeof buf);
    return fd;
}

int fluxo_le(int fd, Cabec *c, uint8_t **buf, size_t *cap) {
    uint8_t h[16];
    if (le_tudo(fd, h, 16)) { registra("fluxo: leitura do cabeçalho falhou (errno %d %s)", errno, strerror(errno)); return -1; }
    c->tipo = (char)h[0]; c->flags = h[1];
    c->n = (uint32_t)h[4] << 24 | (uint32_t)h[5] << 16 | (uint32_t)h[6] << 8 | h[7];
    uint64_t t = 0; for (int i = 8; i < 16; i++) t = t << 8 | h[i];
    c->ts_us = (int64_t)t;
    if (c->n > 4 * 1024 * 1024) { registra("fluxo: pacote inválido tipo=%d n=%u", h[0], c->n); return -1; }   /* lixo: reconecta */
    if (c->n + 64 > *cap) { size_t nc = c->n + 64 + 65536; uint8_t *nb = realloc(*buf, nc); if (!nb) return -1; *buf = nb; *cap = nc; }
    if (c->n && le_tudo(fd, *buf, c->n)) { registra("fluxo: leitura do corpo falhou (errno %d %s, n=%u)", errno, strerror(errno), c->n); return -1; }
    memset(*buf + c->n, 0, 64);   /* o libavcodec quer folga (AV_INPUT_BUFFER_PADDING_SIZE) */
    return 0;
}

/* GET simples (modo página, 0.7): corpo inteiro em *buf (malloc, terminado em \0); devolve o código HTTP ou -1.
   prazo_s: tempo máximo sem bytes (a captura de um pedaço da página leva até ~2 s no servidor). */
int http_get(const Servidor *s, const char *caminho, uint8_t **buf, size_t *n, int prazo_s) {
    *buf = NULL; *n = 0;
    int fd = conecta(s->host, s->porta, 4000); if (fd < 0) return -1;
    struct timeval tv = {prazo_s, 0}; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char req[1400];
    int k = snprintf(req, sizeof req, "GET %s%s HTTP/1.0\r\nHost: %s\r\nX-Tela-Token: %s\r\nUser-Agent: brisa-tela/0.7\r\n\r\n",
                     s->pref, caminho, s->host, s->token);
    long cl; int cod = -1;
    if (k >= (int)sizeof req || escreve_tudo(fd, req, (size_t)k) || (cod = le_cabecalho(fd, &cl)) < 0) { close(fd); return -1; }
    size_t cap = cl > 0 && cl < 32 * 1024 * 1024 ? (size_t)cl + 1 : 65536, t = 0; uint8_t *b = malloc(cap);
    while (b) {
        if (t + 1 >= cap) { uint8_t *nb = realloc(b, cap * 2); if (!nb) { free(b); b = NULL; break; } b = nb; cap *= 2; }
        ssize_t r = read(fd, b + t, cap - 1 - t);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { if (r < 0) { free(b); b = NULL; cod = -1; } break; }
        t += (size_t)r; if (cl >= 0 && (long)t >= cl) break;
    }
    close(fd);
    if (!b) return -1;
    b[t] = 0; *buf = b; *n = t;
    return cod;
}

/* R3 (0.8): baixa direto para um arquivo (documentos grandes não passam pela RAM); progresso em *feito (bytes).
   Devolve o código HTTP (200 = ok e arquivo completo), -1 sem conexão / erro de escrita. */
int http_baixa(const Servidor *s, const char *caminho, const char *arq, int prazo_s, volatile long *feito, long *total) {
    int fd = conecta(s->host, s->porta, 4000); if (fd < 0) return -1;
    struct timeval tv = {prazo_s, 0}; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char req[3000];
    int k = snprintf(req, sizeof req, "GET %s%s HTTP/1.0\r\nHost: %s\r\nX-Tela-Token: %s\r\nUser-Agent: brisa-tela/0.8\r\n\r\n",
                     s->pref, caminho, s->host, s->token);
    long cl; int cod = -1;
    if (k >= (int)sizeof req || escreve_tudo(fd, req, (size_t)k) || (cod = le_cabecalho(fd, &cl)) < 0) { close(fd); return -1; }
    if (total) *total = cl;
    if (cod != 200) { close(fd); return cod; }
    int o = open(arq, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644); if (o < 0) { close(fd); return -1; }
    char b[32768]; long t = 0; int ok = 1;
    for (;;) {
        ssize_t r = read(fd, b, sizeof b);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) { ok = 0; break; }
        if (r == 0) break;
        if (write(o, b, (size_t)r) != r) { ok = 0; break; }
        t += r; if (feito) *feito = t;
        if (cl >= 0 && t >= cl) break;
    }
    if (cl >= 0 && t < cl) ok = 0;
    close(o); close(fd);
    if (!ok) { unlink(arq); return -1; }
    return 200;
}

/* ---- canal de comandos ---- */
static Servidor srv; static void (*resposta)(const char *);
static char fila[32768]; static size_t nfila; static int vivo;
static pthread_mutex_t trava = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static pthread_t th; static int sock = -1; static int64_t info_us = 500000;
void cmd_ritmo(int ms) { pthread_mutex_lock(&trava); info_us = (int64_t)ms * 1000; pthread_cond_signal(&cond); pthread_mutex_unlock(&trava); }

void cmd_poe(const char *fmt, ...) {
    char l[9000]; va_list a; va_start(a, fmt); int n = vsnprintf(l, sizeof l - 1, fmt, a); va_end(a);
    if (n < 0) return;
    if (n > (int)sizeof l - 2) n = sizeof l - 2;
    for (int i = 0; i < n; i++) if (l[i] == '\n' || l[i] == '\r') l[i] = ' ';
    l[n++] = '\n';
    pthread_mutex_lock(&trava);
    if (nfila + (size_t)n < sizeof fila) { memcpy(fila + nfila, l, (size_t)n); nfila += (size_t)n; }
    pthread_cond_signal(&cond);
    pthread_mutex_unlock(&trava);
}

static int posta(const char *corpo, size_t n) {
    for (int tent = 0; tent < 2; tent++) {   /* keep-alive pode ter caído: 1 nova tentativa */
        if (sock < 0 && (sock = conecta(srv.host, srv.porta, 3000)) < 0) return -1;
        char req[sizeof fila + 512];
        int h = snprintf(req, sizeof req, "POST %s/e HTTP/1.1\r\nHost: %s\r\nX-Tela-Token: %s\r\nContent-Type: text/plain\r\n"
                         "Content-Length: %zu\r\n\r\n", srv.pref, srv.host, srv.token, n);
        if ((size_t)h + n > sizeof req) return -1;
        memcpy(req + h, corpo, n);
        long cl; int cod;
        if (escreve_tudo(sock, req, (size_t)h + n) == 0 && (cod = le_cabecalho(sock, &cl)) > 0) {
            if (cl < 0 || cl > 65536) { close(sock); sock = -1; return -1; }
            char *r = malloc((size_t)cl + 1);
            if (r && le_tudo(sock, r, (size_t)cl) == 0) {
                r[cl] = 0;
                if (cod == 200) { char *sv = NULL; for (char *p = strtok_r(r, "\n", &sv); p; p = strtok_r(NULL, "\n", &sv)) resposta(p); }
                else if (cod == 403) resposta("e token recusado pelo servidor");
            }
            free(r);
            return 0;
        }
        close(sock); sock = -1;
    }
    return -1;
}

static void *laco(void *u) {
    (void)u; char lote[sizeof fila]; int64_t ult_ping = 0, ult_info = 0;
    pthread_mutex_lock(&trava);
    while (vivo) {
        if (nfila == 0) {
            struct timespec t; clock_gettime(CLOCK_REALTIME, &t); t.tv_nsec += 500000000; if (t.tv_nsec >= 1000000000) { t.tv_sec++; t.tv_nsec -= 1000000000; }
            pthread_cond_timedwait(&cond, &trava, &t);
            if (!vivo) break;
        }
        size_t n = nfila; memcpy(lote, fila, n); nfila = 0;
        pthread_mutex_unlock(&trava);
        int64_t ag = agora_us();
        if (ag - ult_ping > (info_us > 2000000 ? info_us : 2000000) && n + 64 < sizeof lote) {   /* a cada ~2 s: relógio */
            n += (size_t)snprintf(lote + n, sizeof lote - n, "p 0 %lld\n", (long long)ag); ult_ping = ag;
        }
        if (ag - ult_info > info_us && n + 8 < sizeof lote) {     /* a cada ~0,5 s (escondido: 5 s): página, campo em foco, perfil */
            n += (size_t)snprintf(lote + n, sizeof lote - n, "i\n"); ult_info = ag;
        }
        if (n && posta(lote, n) < 0) resposta("e sem conexão com o servidor");
        pthread_mutex_lock(&trava);
    }
    pthread_mutex_unlock(&trava);
    return NULL;
}

void cmd_inicia(const Servidor *s, void (*resp)(const char *)) {
    srv = *s; resposta = resp; vivo = 1;
    pthread_create(&th, NULL, laco, NULL);
}
void cmd_para(void) {
    pthread_mutex_lock(&trava); vivo = 0; pthread_cond_signal(&cond); pthread_mutex_unlock(&trava);
    pthread_join(th, NULL);
    if (sock >= 0) close(sock);
}
