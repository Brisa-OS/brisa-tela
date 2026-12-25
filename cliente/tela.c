/*
 * tela — "Brisa Tela Remota" (0.2, 16/12/2026; protótipo 0.1 em 15/12): navegador remoto com vídeo e som.
 * O servidor (brisa-tela-servidor) roda o navegador numa tela virtual, codifica H.264 Baseline + Opus e manda
 * por HTTP (nginx da 8088). Este app só decodifica, mostra (GPU) e devolve os toques.
 *
 * Arquitetura (3 threads + a principal, todas dormindo quando não há o que fazer):
 *   fluxo    : GET <servidor>/fluxo → pacotes BTL1 → vídeo: Decod (decod.h; software agora, VPU depois)
 *              → publica 1 quadro pendente e acorda a principal por um pipe; áudio: audio_poe()
 *   comandos : POST <servidor>/e (rede.c), toques/teclas/navegação + ping a cada 2 s
 *   audio    : Opus → ALSA (audio.c)
 *   principal: X11 + select(X, pipe) com prazo de 1 s; desenha o quadro na GPU (desenho-gl.c) e a barra (cairo)
 *
 * 0.2: a tela remota tem o tamanho EXATO da área do vídeo (pedido em /fluxo?w=&h=; sem ampliar nem faixas pretas);
 * zoom do conteúdo pelo Firefox (−/+ na barra); toque decidido ao soltar, com filtro de "repique" do touch (soltar
 * e apertar de novo em < 70 ms = o mesmo gesto) e rolagem com inércia. Diagnóstico em /tmp/tela.log.
 * Toque no vídeo: tocar = clique; arrastar = rolar (roda do mouse remota); segurar = clique direito (o
 * toque-longo manda o botão 3: "tela" precisa entrar na lista NATIVOS dele). Barra (alto, 56 px): Sair,
 * Voltar, Avançar, Recarregar, endereço (tocar = editar; Enter = abrir), Teclado (digita na página remota),
 * Tela cheia. Embaixo do endereço: latência, qps, banda e o decodificador.
 * Configuração: /mnt/sd/tela.conf (servidor=http://<servidor>:8095/tela  token=...), permissão 600.
 * Medição: TELA_MEDE=1 manda a MARCA ("x") a cada 1,5 s e mede toque→imagem (servidor em TELA_MODO=teste).
 * 0.6 (23/12, R1 do docs/24, "Navegador"): campo local "IME" POR CIMA do campo da página (janela filha iwin, posição e
 * texto atual vindos da extensão pela linha "F" do servidor); o texto vai a cada palavra ou pausa de 300 ms ("T", texto
 * inteiro, substitui); Enter = "E" (ou quebra de linha num campo de várias linhas); Cancelar devolve o texto original.
 * Barra que cabe no retrato (⋮ = Mais opções). Estado para o teste automático: TELA_ESTADO=arquivo (tela-teste).
 * `tela URL` abre o endereço.
 * 0.7 (23/12, R4 "modo página", padrão ao abrir): a página inteira chega como pedaços PNG de paleta + mapa de
 * links/campos (pagina.c); o tablet rola localmente (pixmaps do X, sem rede para rolar); tocar = clique de verdade no
 * servidor ("P x y" em pixels do documento); tocar num campo abre o campo local (R1). O vídeo ao vivo (fluxo BTL1) só
 * roda no modo ao vivo: botão na barra, ou sozinho quando a página toca vídeo com som. Página parada = zero CPU e rede.
 */
#define _GNU_SOURCE   /* pipe2 */
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <X11/Xutil.h>
#include <cairo/cairo-xlib.h>
#include <pthread.h>
#include <signal.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <math.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include "estacao.h"
#include "texto-util.h"
#include "decod.h"
#include "desenho-gl.h"
#include "audio.h"
#include "rede.h"
#include "pagina.h"
#include "despacho.h"

#define BARRA 56
static Display *d; static Window win, vwin; static int W = 800, H = 480, VW = 800, VH = 424, scr;
static cairo_surface_t *sup; static cairo_t *cr;
static void xflush(void) { if (d) XFlush(d); }   /* F6b: a prévia (TELA_PNG) desenha sem X */
static Servidor srv; static Decod *dec, *dec_sw, *dec_velho; static int sem_gl, usa_vpu;   /* dec_sw: reserva em software quando o VPU está em uso */

/* estado compartilhado (trava) */
static pthread_mutex_t trava = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t cond_vis = PTHREAD_COND_INITIALIZER;
static Quadro pendente; static int tem_pendente, pipe_acorda[2], visivel = 1, saindo;
static char estado[240] = "Conectando…", url[512], titulo[160], info_audio[32], perfil[16], foco_rem[8] = "-";
static int foco_mudou;   /* campo de texto da página ganhou/perdeu o foco (extensão do servidor, 0.4) */
static int64_t offset_us;   /* relógio do servidor - relógio daqui */
static double lat_ms, rtt_ms, kbps, qps, marca_ms; static int conectado;
static Mapa mapa;
static int fluxo_fd = -1, pedido_w, pedido_h, conectado_w, conectado_h;   /* tamanho pedido ao servidor */
/* 0.6 (R1): campo em foco na página (linha "F" do servidor; protegido pela trava) e o campo local por cima dele */
static struct { int ok, senha, multi, x, y, w, h; char dica[100], valor[4096]; } rem;
static struct { int senha, multi, x, y, w, h, tem_rect, pagina, aguarda; char dica[100], orig[4096], enviado[4096]; int64_t prazo; int envios; } ime;
static Window iwin; static cairo_surface_t *isup; static cairo_t *icr; static int iwin_vis, iw = 10, ih = 10;
static int menu_aberto;
/* 0.7 (R4): modo página */
static int modo_pagina, ao_vivo_auto, srv_ok; static int64_t srv_ok_t;
static Window pwin; static cairo_surface_t *psup; static cairo_t *pcr;
static Pagina *pg; static double pg_y; static int pg_versao_srv, pg_carregando_srv, pg_versao_pedida = -1, pg_erro;
enum { MAXL = 32 }; static cairo_surface_t *pg_lad[MAXL]; static int pg_est[MAXL];   /* 0 nada, 1 pedido, 2 ok, 3 velho, 4 erro, 5 velho pedido */
static int pg_ms_mapa, pg_ms_primeiro, pg_alt_pedida; static long pg_bytes; static int64_t pg_proximo;
static int video_srv; static char video_src[600];
static struct { int x, y, w, h; int64_t ate; } pg_realce;
static double pg_escala(void); static void pg_limita(void); static void desenha_pagina(void);

/* ---------------------------------------------------------------- configuração */
static int le_conf(void) {
    const char *arq = getenv("TELA_CONF") ? getenv("TELA_CONF") : "/mnt/sd/tela.conf";
    FILE *f = fopen(arq, "r"); if (!f) return -1;
    char l[600], url_s[400] = "";
    while (fgets(l, sizeof l, f)) {
        l[strcspn(l, "\r\n")] = 0;
        if (!strncmp(l, "servidor=", 9)) snprintf(url_s, sizeof url_s, "%s", l + 9);
        else if (!strncmp(l, "token=", 6)) snprintf(srv.token, sizeof srv.token, "%s", l + 6);
    }
    fclose(f); memset(l, 0, sizeof l);
    return url_s[0] && srv.token[0] ? rede_le_url(url_s, &srv) : -1;
}

static void acorda(void) { char c = 1; if (write(pipe_acorda[1], &c, 1) < 0) { /* pipe cheio: já vai acordar */ } }
static char desp_ult[600], desp_info[700]; static int64_t desp_t;            /* último despachado (não repetir) */
static double off_x, off_y, off_w, off_h;   /* botão "abrir sem servidor" na área da página */
static int leitura_on; static double leit_fonte = 1.0;   /* R2: modo leitura (artigo diagramado no tablet) */
static int despacha(const char *u);   /* R3: endereço que vai para outro app (YouTube, vídeo, documento) */
static volatile long baixa_feito; static long baixa_total; static volatile int baixando; static char baixa_nome[128], baixa_arq[400], baixa_cam[2200];


/* ---------------------------------------------------------------- respostas do canal de comandos */
static void resposta(const char *l) {
    pthread_mutex_lock(&trava);
    if (l[0] == 'p') {          /* p id t_cli t_srv */
        long long id, tc, ts;
        if (sscanf(l, "p %lld %lld %lld", &id, &tc, &ts) == 3) {
            int64_t ag = agora_us(); double r = (ag - tc) / 1000.0;
            rtt_ms = rtt_ms ? rtt_ms * 0.7 + r * 0.3 : r;
            if (r < rtt_ms * 1.5 || !offset_us) offset_us = ts - (tc + ag) / 2;   /* só pings rápidos acertam o relógio */
        }
    } else if (l[0] == 'g' && l[1] == ' ') {   /* 0.7: versão da página e "carregando" */
        int v = 0, c = 0; if (sscanf(l + 2, "%d %d", &v, &c) >= 1) { int mudou = v != pg_versao_srv || c != pg_carregando_srv; pg_versao_srv = v; pg_carregando_srv = c; if (mudou) { pthread_mutex_unlock(&trava); acorda(); return; } }
    } else if (l[0] == 'v' && (l[1] == ' ' || !l[1])) {   /* 0.7: vídeo tocando na página */
        int v = 0; char src[600] = ""; sscanf(l + 1, " %d %599s", &v, src);
        int mudou = v != video_srv; video_srv = v; snprintf(video_src, sizeof video_src, "%s", src);
        if (mudou) { pthread_mutex_unlock(&trava); acorda(); return; }
    } else if (l[0] == 'u' && l[1] == ' ') {
        srv_ok = 1; srv_ok_t = agora_us();
        const char *tab = strchr(l + 2, '\t');
        if (tab) { snprintf(url, sizeof url, "%.*s", (int)(tab - l - 2), l + 2); snprintf(titulo, sizeof titulo, "%s", tab + 1); }
    } else if (l[0] == 'e') snprintf(estado, sizeof estado, "%s", l + 2);
    else if (l[0] == 'm' && l[1] == ' ') snprintf(perfil, sizeof perfil, "%s", l + 2);
    else if (l[0] == 'f' && l[1] == ' ') { if (strcmp(foco_rem, l + 2)) { snprintf(foco_rem, sizeof foco_rem, "%s", l + 2); foco_mudou = 1; } if (l[2] == '-') rem.ok = 0; }
    else if (l[0] == 'F' && l[1] == ' ') {   /* F tipo x y w h multi\tdica\tvalor (0.6, R1) */
        char tp[8]; int x, y, w, h, m;
        if (sscanf(l + 2, "%7s %d %d %d %d %d", tp, &x, &y, &w, &h, &m) == 6) {
            rem.ok = 1; rem.senha = !strcmp(tp, "senha"); rem.multi = m; rem.x = x; rem.y = y; rem.w = w; rem.h = h;
            const char *t1 = strchr(l, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
            snprintf(rem.dica, sizeof rem.dica, "%.*s", t1 ? (int)(t2 ? t2 - t1 - 1 : (long)strlen(t1 + 1)) : 0, t1 ? t1 + 1 : "");
            snprintf(rem.valor, sizeof rem.valor, "%s", t2 ? t2 + 1 : "");
            for (char *c = rem.valor; *c; c++) if (*c == '\x1f') *c = '\n';
        }
    }
    pthread_mutex_unlock(&trava);
    if (l[0] != 'p' && l[0] != 'm' && l[0] != 'f' && l[0] != 'F' && l[0] != 'g' && l[0] != 'v') acorda();
    else if (l[0] == 'f' && foco_mudou) acorda();
}

/* ---------------------------------------------------------------- thread do fluxo */
static int64_t marca_env; static int marca_estado = -1;
static void confere_marca(const Quadro *q) {   /* TELA_MEDE: quadrado preto 24x24 no canto (só com o servidor em modo teste) */
    if (q->fmt != QF_I420 && q->fmt != QF_NV12) return;
    int y = q->p[0][12 * q->passo[0] + 12], ref = q->p[0][40 * q->passo[0] + 12];
    int e = y < 40 && ref - y > 50;
    if (marca_env && marca_estado >= 0 && e != marca_estado) { marca_ms = (agora_us() - marca_env) / 1000.0; marca_env = 0; }
    marca_estado = e;
}
/* troca de decodificador na thread do fluxo; o velho só é fechado pela principal, quando nenhum quadro dele está em uso */
static int falhas_vpu, n_info_total, mede_marca; static long quadros_total;
static void publica(Decod *de) {   /* tira os quadros prontos do decodificador e deixa o mais novo para a tela */
    Quadro q;
    while (de->pega(de, &q)) {
        falhas_vpu = 0;
        if (mede_marca) confere_marca(&q);
        pthread_mutex_lock(&trava);
        if (de != dec) { pthread_mutex_unlock(&trava); de->solta(de, &q); continue; }   /* decodificador já trocado */
        if (tem_pendente) pendente.de->solta(pendente.de, &pendente);   /* a tela não acompanhou: fica o mais novo */
        pendente = q; tem_pendente = 1; quadros_total++;
        pthread_mutex_unlock(&trava);
        acorda();
    }
}
static void troca_dec(Decod *novo) {
    pthread_mutex_lock(&trava);
    if (tem_pendente) { pendente.de->solta(pendente.de, &pendente); tem_pendente = 0; }
    if (dec_velho && dec_velho != dec) { /* ainda não fechado: fica de vez (raro) */ }
    dec_velho = dec; dec = novo;
    pthread_mutex_unlock(&trava);
}
static void troca_vpu(const char *motivo) {
    Decod *n = decod_vpu_abre();
    if (n) n->ao_quadro = publica;
    registra("decodificador: recriando o VPU (%s)%s", motivo, n ? "" : " — falhou");
    if (n) troca_dec(n);
}
static void *fluxo(void *u) {
    (void)u; uint8_t *buf = NULL; size_t cap = 0; int mede = getenv("TELA_MEDE") != NULL; mede_marca = mede;
    while (!saindo) {
        pthread_mutex_lock(&trava);
        while ((!visivel || modo_pagina) && !saindo) pthread_cond_wait(&cond_vis, &trava);   /* escondida ou modo página: sem rede, sem CPU */
        pthread_mutex_unlock(&trava);
        if (saindo) break;
        pthread_mutex_lock(&trava); int qw = pedido_w, qh = pedido_h; pthread_mutex_unlock(&trava);
        int fd = fluxo_abre(&srv, qw, qh);
        if (fd < 0) {
            pthread_mutex_lock(&trava);
            snprintf(estado, sizeof estado, fd == -2 ? "Token recusado pelo servidor (veja /mnt/sd/tela.conf)" : "Sem conexão com %s — tentando de novo…", srv.host);
            conectado = 0; pthread_mutex_unlock(&trava); acorda();
            sleep(fd == -2 ? 10 : 2);
            continue;
        }
        pthread_mutex_lock(&trava); fluxo_fd = fd; conectado_w = qw; conectado_h = qh; pthread_mutex_unlock(&trava);
        registra("fluxo: conectado, pedido %dx%d", qw, qh);
        int64_t t_con = agora_us();
        Cabec c; int64_t t_janela = agora_us(); int n_estat = 0; long bytes = 0; double dec_ms = 0; int rapido = 0, chave_ok = 0;
        while (!saindo && visivel && !modo_pagina && fluxo_le(fd, &c, &buf, &cap) == 0) {
            bytes += c.n + 16;
            if (c.tipo == 'I') {
                char *a = strstr((char *)buf, "audio=");
                char ad[32] = "nenhum"; if (a) sscanf(a + 6, "%31s", ad);
                if (strcmp(ad, info_audio)) { audio_para(); snprintf(info_audio, sizeof info_audio, "%s", ad); audio_inicia(ad); }
                pthread_mutex_lock(&trava); conectado = 1; estado[0] = 0; pthread_mutex_unlock(&trava);
                cmd_poe("i"); acorda();
                if (usa_vpu && n_info_total++ > 0) troca_vpu("sequência nova do servidor");   /* SPS novo (perfil, tamanho, reconexão): VPU novo */
                chave_ok = 0;
            } else if (c.tipo == 'V') {
                if (!chave_ok && !(c.flags & 1)) continue;   /* começa num quadro-chave */
                chave_ok = 1;
                int64_t t0 = agora_us();
                int re = dec->envia(dec, buf, c.n, c.ts_us, c.flags & 1);
                if (re == -2 && usa_vpu) {   /* VPU parou de entregar: recria (até 3x seguidas); depois, software */
                    if (dec_sw) { registra("decodificador: VPU parou de entregar quadros, usando o software nesta sessão"); troca_dec(dec_sw); dec_sw = NULL; usa_vpu = 0; }
                    rapido = 0; dec_ms = 0;
                }
                if (re < 0) { chave_ok = 0; cmd_poe("c"); continue; }
                if (!dec->ao_quadro) publica(dec);   /* software: o quadro sai na hora; VPU: chega pelo aviso */
                double dt = (agora_us() - t0) / 1000.0; dec_ms = dec_ms ? dec_ms * 0.9 + dt * 0.1 : dt;
                /* decodificar perto do intervalo entre quadros (~66 ms a 15 qps): corta o filtro de desblocagem */
                if (dec->rapido && !rapido && dec_ms > 50) { dec->rapido(dec, 1); rapido = 1; }
                else if (dec->rapido && rapido && dec_ms < 25) { dec->rapido(dec, 0); rapido = 0; }
            } else if (c.tipo == 'A') audio_poe(buf, c.n);
            int64_t ag = agora_us();
            if (ag - t_janela >= 1000000) {   /* estatística por segundo */
                double s = (ag - t_janela) / 1e6;
                pthread_mutex_lock(&trava); kbps = bytes * 8 / s / 1000; qps = quadros_total / s; pthread_mutex_unlock(&trava);
                if (++n_estat % 10 == 0) registra("estat: %.1f qps, %.0f kbit/s, decodificar %.1f ms (%s%s)", qps, kbps, dec_ms, dec->nome, rapido ? ", rápido" : "");
                bytes = 0; t_janela = ag; pthread_mutex_lock(&trava); quadros_total = 0; pthread_mutex_unlock(&trava);
                if (mede && !marca_env) { marca_env = agora_us(); cmd_poe("x"); }
                acorda();
            }
        }
        pthread_mutex_lock(&trava); fluxo_fd = -1; pthread_mutex_unlock(&trava);
        close(fd);
        registra("fluxo: fechado depois de %.0f s (saindo=%d visivel=%d)", (agora_us() - t_con) / 1e6, saindo, visivel);
        pthread_mutex_lock(&trava); conectado = 0; if (!saindo && visivel && !modo_pagina) snprintf(estado, sizeof estado, "Conexão caiu — reconectando…"); pthread_mutex_unlock(&trava);
        acorda();
        if (!saindo && visivel && !modo_pagina) sleep(1);
    }
    free(buf);
    return NULL;
}

/* ---------------------------------------------------------------- interface */
/* ⚙ Configurações (0.5, 18/12; estacao.conf tela_*): o Alan decide quando o teclado abre */
static struct { int teclado_auto, campo_local, inercia, estat, restaura, computador, pagina; } op;
static int conf_aberta;
static void op_carrega(void) {
    op.teclado_auto = conf_le_int("tela_teclado_auto", 0); op.campo_local = conf_le_int("tela_campo_local", 1);
    op.inercia = conf_le_int("tela_inercia", 1); op.estat = conf_le_int("tela_estat", 1);
    op.restaura = conf_le_int("tela_restaura", 1);   /* 18/12: 1 = volta à última página; 0 = começa no buscador */
    op.computador = conf_le_int("tela_computador", 0);   /* 19/12: 0 = sites na versão de celular (padrão); 1 = computador */
    op.pagina = conf_le_int("tela_pagina", 1);
    { int lf = conf_le_int("tela_leitura_pct", 100); leit_fonte = lf >= 70 && lf <= 220 ? lf / 100.0 : 1.0; }           /* 23/12 (R4): 1 = abre no modo página (padrão); 0 = ao vivo */
}
static void op_grava(const char *k, int v) { char t[8]; snprintf(t, sizeof t, "%d", v); conf_grava(k, t); }
static int editando, teclado_remoto, teclado_auto, tela_cheia, campo_senha; static char campo[4096];   /* editando: 1 = endereço, 2 = campo da página (local, 0.4) */

static int64_t t_tamanho;   /* prazo para pedir o tamanho novo (o teclado e o WM mexem várias vezes seguidas) */
static void layout(void) {
    VW = W; VH = H - BARRA; if (VH < 10) VH = 10;
    XMoveResizeWindow(d, vwin, 0, BARRA, VW, VH);
    if (pwin) { XMoveResizeWindow(d, pwin, 0, BARRA, VW, VH); cairo_xlib_surface_set_size(psup, VW, VH); }
    t_tamanho = agora_us() + 400000;
}
static int teclado_na_tela(void);
static void confere_tamanho(void) {   /* a área mudou: reconecta pedindo o tamanho novo */
    int w = VW & ~1, h = VH & ~1;
    /* teclado aberto (o dock encolhe a janela): NÃO recria a tela remota (era 1–2 s parado e a página pulando a
       cada vez, 17/12); o quadro só é mostrado menor até o teclado descer */
    if (teclado_na_tela() && pedido_w && h < pedido_h) return;
    pthread_mutex_lock(&trava);
    int muda = w != pedido_w || h != pedido_h;
    pedido_w = w; pedido_h = h;
    if (muda && fluxo_fd >= 0 && (w != conectado_w || h != conectado_h)) shutdown(fluxo_fd, SHUT_RDWR);
    pthread_mutex_unlock(&trava);
    if (muda) registra("tamanho: %dx%d", w, h);
}
static void botao_icone(double x, double y, double w, double h, const char *rot, const char *cor, int id) {
    est_botao(cr, x, y, w, h, rot, cor, 20); zona(x, y, w, h, id);
}
static void chave_lig(double x, double cy, int lig) {
    est_cor(cr, lig ? T.ok : T.texto2, lig ? 1 : 0.45); est_ret(cr, x, cy - 15, 54, 30, 15); cairo_fill(cr);
    est_cor(cr, "#ffffff", 1); cairo_arc(cr, lig ? x + 39 : x + 15, cy, 11, 0, 2 * M_PI); cairo_fill(cr);
}
static void desenha_conf(void) {   /* tela inteira (o vídeo fica escondido enquanto a tela de opções está aberta) */
    tema_carrega(); zonas_limpa();
    cairo_push_group(cr);
    est_fundo(cr, W, H);
    double mx = 8, py = 6, mw = W - 16, ph = H - 12;
    est_cartao(cr, mx, py, mw, ph, 0);
    est_cor(cr, T.texto, 1); est_texto(cr, "Configurações da Tela Remota", mx + 18, py + 32, 17, 1, 0, mw - 200);
    est_pilula(cr, mx + mw - 18 - 130, py + 10, 130, 40, "Pronto", T.destaque, 0, 14); zona(mx + mw - 18 - 130, py + 6, 130, 48, 950);
    static const char *ROT[7] = {"Voltar à última página", "Abrir o teclado sozinho", "Digitar num campo do tablet", "Rolagem com inércia", "Estatísticas na barra",
                                 "Sites na versão de computador", "Abrir no modo página"};
    static const char *SUB[7] = {"ao abrir, continua de onde parou (desligado: começa sempre no buscador)",
                                 "ao tocar num campo da página (desligado: você abre no ⌨)",
                                 "o ⌨ num campo da página abre um campo local; o texto vai inteiro (sem perder letras)",
                                 "a página continua rolando depois de soltar o dedo",
                                 "atraso, quadros por segundo e taxa embaixo do título",
                                 "desligado: versão de celular (mais leve); trocar reabre o navegador na mesma página",
                                 "a página chega como imagem e rola no tablet (leve); desligado: abre no vídeo ao vivo"};
    int val[7] = {op.restaura, op.teclado_auto, op.campo_local, op.inercia, op.estat, op.computador, op.pagina};
    double r0 = py + 62, rh = (ph - 72) / 7; if (rh > 76) rh = 76;
    /* F6b: subtítulo que não cabe numa linha vai para 2 linhas se a altura deixar (retrato); senão "…" como antes */
    double hb = 15 * EST_FONTE * 1.25 + 2 * est_entrelinha(12), disp = (ph - 72) / 7; int duas = 0;
    for (int k = 0; k < 7; k++) if (est_mede(cr, SUB[k], 12, 0) > mw - 140) duas = 1;
    if (duas && disp >= hb + 12) { rh = hb + 16 > 76 ? hb + 16 : 76; if (rh > disp) rh = disp; } else duas = 0;
    est_cor(cr, T.escuro ? "#0e151d" : "#eef3f8", T.escuro ? 0.6 : 0.8); est_ret(cr, mx + 18, r0, mw - 36, rh * 7, 12); cairo_fill(cr);
    for (int k = 0; k < 7; k++) {
        double ry = r0 + k * rh;
        if (k) { est_cor(cr, T.texto2, 0.18); cairo_rectangle(cr, mx + 32, ry, mw - 64, 1); cairo_fill(cr); }
        if (duas) {
            int ns = est_mede(cr, SUB[k], 12, 0) > mw - 140 ? 2 : 1; double top = ry + (rh - (15 * EST_FONTE * 1.25 + ns * est_entrelinha(12))) / 2;
            est_cor(cr, T.texto, 1); est_texto(cr, ROT[k], mx + 32, top + 15 * EST_FONTE * 0.95, 15, 1, 0, mw - 140);
            est_cor(cr, T.texto2, 1); est_texto_caixa(cr, SUB[k], mx + 32, top + 15 * EST_FONTE * 1.25, mw - 140, 12, 0, 2, 0);
        } else {
            est_cor(cr, T.texto, 1); est_texto(cr, ROT[k], mx + 32, ry + rh / 2 - 3, 15, 1, 0, mw - 140);
            est_cor(cr, T.texto2, 1); est_texto(cr, SUB[k], mx + 32, ry + rh / 2 + 17, 12, 0, 0, mw - 140);
        }
        chave_lig(mx + mw - 32 - 54, ry + rh / 2, val[k]); zona(mx + 18, ry + 4, mw - 36, rh - 8, k == 6 ? 966 : k == 5 ? 965 : k ? 959 + k : 964);
    }
    cairo_pop_group_to_source(cr); cairo_paint(cr);
    cairo_surface_flush(sup); xflush();
}
/* ---- estado para o teste automático (TELA_ESTADO=arquivo; tela-teste) ---- */
static void publica_estado(void);
static const char *modo_tela(void) { return conf_aberta ? "conf" : menu_aberto ? "menu" : "principal"; }
static void desenha_menu(void) {   /* ⋮ Mais opções (0.6): o que não cabe na barra, em botões grandes */
    tema_carrega(); zonas_limpa();
    cairo_push_group(cr);
    est_fundo(cr, W, H);
    double mx = 8, py = 6, mw = W - 16, ph = H - 12;
    est_cartao(cr, mx, py, mw, ph, 0);
    est_cor(cr, T.texto, 1); est_texto(cr, "Mais opções", mx + 18, py + 32, 17, 1, 0, mw - 200);
    est_pilula(cr, mx + mw - 18 - 130, py + 10, 130, 40, "Fechar", T.destaque, 0, 14); zona(mx + mw - 18 - 130, py + 6, 130, 48, 951);
    static const char *ROT[] = {"▶  Avançar", "⟳  Recarregar", "−  Texto menor", "+  Texto maior", "⤢  Tela cheia", "⚙  Configurações", "↗  Abrir em outro navegador", "☰  Modo leitura"};
    static const int ID[] = {3, 4, 15, 16, 12, 17, 23, 24};
    int n = 8, col = W >= 640 ? 2 : 1, lin = (n + col - 1) / col;
    double gx = mx + 18, gy = py + 64, gw = (mw - 36 - (col - 1) * 12) / col, gh = (ph - 76 - (lin - 1) * 10) / lin;
    if (gh > 64) gh = 64;
    for (int k = 0; k < n; k++) {
        double bx = gx + (k % col) * (gw + 12), by = gy + (k / col) * (gh + 10);
        const char *r = k == 4 && tela_cheia ? "⤡  Sair da tela cheia" : k == 7 && leitura_on ? "☰  Sair do modo leitura" : ROT[k];
        est_botao(cr, bx, by, gw, gh, r, "#5b7894", 16); zona(bx, by, gw, gh, ID[k]);
    }
    cairo_pop_group_to_source(cr); cairo_paint(cr);
    cairo_surface_flush(sup); xflush();
    publica_estado();
}
static void desenha_barra(void) {
    if (conf_aberta) { desenha_conf(); publica_estado(); return; }
    if (menu_aberto) { desenha_menu(); return; }
    tema_carrega();
    cairo_push_group(cr); zonas_limpa();
    est_cor(cr, T.barra, 1); cairo_rectangle(cr, 0, 0, W, BARRA); cairo_fill(cr);
    double y = 4, h = 48, x = 6;
    pthread_mutex_lock(&trava);
    /* F6b: os botões de texto (Cancelar, Ir/Enviar/Pronto) crescem com a fonte acima de 100% (o campo encolhe) */
    double fz = EST_FONTE > 1 ? EST_FONTE : 1, bwc = 104 * fz, bwi = 84 * fz;
    if (editando == 1) {   /* endereço */
        botao_icone(x, y, bwc, h, "Cancelar", "#5b7894", 9); x += bwc + 6;
        double cw = W - x - bwi - 12;
        est_cor(cr, T.cartao, 1); est_ret(cr, x, y, cw, h, 10); cairo_fill(cr);
        if (est_mt.tudo) est_mt_realce(cr, x + 8, y + 10, cw - 16, 28);
        const char *mostra = campo; size_t l = strlen(mostra); if (l > 60) mostra += l - 60;   /* fim do texto visível */
        est_cor(cr, T.texto, 1); est_texto(cr, mostra, x + 10, y + 31, 16, 0, 0, cw - 30);
        est_cor(cr, T.destaque, 1); cairo_rectangle(cr, x + cw - 14, y + 12, 2, 24); cairo_fill(cr);
        zona(x, y, cw, h, 20);
        botao_icone(W - 6 - bwi, y, bwi, h, "Ir", T.ok, 21);
    } else if (editando == 2) {   /* campo da página: o texto aparece POR CIMA do campo (iwin); aqui ficam os botões */
        botao_icone(x, y, bwc, h, "Cancelar", "#5b7894", 9); x += bwc + 6;
        double cw = W - x - bwi - 12 - (ime.senha ? 54 : 0);
        est_cor(cr, T.barra_txt, 1);
        est_texto(cr, ime.senha ? "Senha da página (não é gravada)" : ime.dica[0] ? ime.dica : "Campo da página", x + 6, y + 20, 14, 1, 0, cw - 12);
        est_cor(cr, T.barra_txt, 0.7);
        est_texto(cr, ime.multi ? "o texto vai a cada palavra · Enter = nova linha" : "o texto vai a cada palavra · Enter envia", x + 6, y + 40, 11, 0, 0, cw - 12);
        zona(x, y, cw, h, 20);
        if (ime.senha) { est_olho(cr, x + cw + 4, y, h); zona(x + cw + 4, y, h, h, 22); }
        botao_icone(W - 6 - bwi, y, bwi, h, ime.multi ? "Pronto" : "Enviar", T.ok, 21);
    } else {
        int largo = W >= 640;
        botao_icone(x, y, 52, h, "✕", T.perigo, 1); x += 58;
        botao_icone(x, y, 52, h, "◀", "#5b7894", 2); x += 58;
        if (largo) { botao_icone(x, y, 52, h, "▶", "#5b7894", 3); x += 58; botao_icone(x, y, 52, h, "⟳", "#5b7894", 4); x += 60; }
        double cw = W - x - 58 - 52 - 52 - 24;
        est_cor(cr, T.cartao, 1); est_ret(cr, x, y, cw, h, 10); cairo_fill(cr);
        est_cor(cr, T.texto, 1);
        est_texto(cr, titulo[0] ? titulo : url[0] ? url : "Toque para digitar um endereço", x + 10, y + 20, 14, 1, 0, cw - 20);
        char st[220];
        if (baixando > 0) snprintf(st, sizeof st, "Baixando %s · %ld KB%s", baixa_nome, baixa_feito / 1024, baixa_total > 0 ? "" : "");
        else if (baixando < 0) snprintf(st, sizeof st, "Não deu para baixar %s", baixa_nome);
        else if (modo_pagina) {
            if (!srv_ok && estado[0] && strncmp(estado, "Conectando", 10)) snprintf(st, sizeof st, "%s", estado);
            else if (leitura_on) snprintf(st, sizeof st, pg_ocupado() ? "Modo leitura · preparando o artigo…" : "Modo leitura · ◀ volta à página");
            else if (pg_ocupado() || pg_carregando_srv) snprintf(st, sizeof st, "Carregando…");
            else if (pg && op.estat) snprintf(st, sizeof st, "Página · %ld KB · 1ª tela %d ms · %s", pg_bytes / 1024, pg_ms_primeiro ? pg_ms_primeiro : pg_ms_mapa, url);
            else snprintf(st, sizeof st, "%s", url);
        }
        else if (!conectado) snprintf(st, sizeof st, "%s", estado);
        else if (!op.estat) snprintf(st, sizeof st, "%s", url);
        else if (marca_ms > 0) snprintf(st, sizeof st, "%.0f ms · toque→tela %.0f ms · %.0f qps · %.0f kbit/s · %s", lat_ms, marca_ms, qps, kbps, dec->nome);
        else snprintf(st, sizeof st, "%.0f ms · RTT %.0f ms · %.0f qps · %.0f kbit/s · %s%s", lat_ms, rtt_ms, qps, kbps, dec->nome, strcmp(perfil, "video") ? "" : " · vídeo");
        est_cor(cr, T.texto2, 1); est_texto(cr, st, x + 10, y + 40, 11, 0, 0, cw - 20);
        zona(x, y, cw, h, 10); x += cw + 6;
        est_botao(cr, x, y, 52, h, "", ao_vivo_auto ? T.destaque : "#5b7894", 14);   /* 0.7: modo página ↔ ao vivo */
        est_glifo(cr, modo_pagina ? "play" : "documento", x + 26, y + 24, 26, "#ffffff", 1); zona(x, y, 52, h, 19); x += 58;
        est_botao(cr, x, y, 58, h, "", teclado_remoto ? T.destaque : "#5b7894", 14);
        est_glifo(cr, "teclado", x + 29, y + 24, 30, "#ffffff", 1); zona(x, y, 58, h, 11); x += 64;
        est_botao(cr, x, y, 52, h, "", "#5b7894", 14); est_glifo(cr, "pontos", x + 26, y + 24, 24, "#ffffff", 1); zona(x, y, 52, h, 18);
    }
    pthread_mutex_unlock(&trava);
    est_mt_desenha(cr, W, H);
    cairo_pop_group_to_source(cr); cairo_rectangle(cr, 0, 0, W, BARRA); cairo_fill(cr);
    cairo_surface_flush(sup); xflush();
    publica_estado();
}

/* ---- campo local por cima do campo da página (0.6, R1) ---- */
static void ime_local(double *x, double *y, double *w, double *h) {   /* retângulo do campo local na janela */
    double mh = ime.multi ? 96 : 48;
    if (ime.pagina && pg) {   /* modo página: o campo está no documento; rolagem local */
        double s = pg_escala(), lx = ime.x * s - 3, ly = BARRA + (ime.y - pg_y) * s - 3, lw = ime.w * s + 6, lh = ime.h * s + 6;
        if (lw < 220) lw = 220;
        if (lh < mh) { ly -= (mh - lh) / 2; lh = mh; }
        if (lh > H - BARRA - 8) lh = H - BARRA - 8;
        if (lw > W - 4) lw = W - 4;
        if (lx + lw > W - 2) lx = W - 2 - lw;
        if (lx < 2) lx = 2;
        *x = lx; *y = ly; *w = lw; *h = lh; return;
    }
    if (!ime.tem_rect || mapa.qw <= 0 || mapa.dw <= 0 || ime.w <= 0 || ime.h <= 0) { *x = 4; *y = BARRA + 4; *w = W - 8; *h = mh; return; }
    double sx = mapa.dw / mapa.qw, sy = mapa.dh / mapa.qh;
    double lx = mapa.ox + ime.x * sx - 3, ly = BARRA + mapa.oy + ime.y * sy - 3, lw = ime.w * sx + 6, lh = ime.h * sy + 6;
    if (lw < 220) lw = 220;
    if (lh < mh) { ly -= (mh - lh) / 2; lh = mh; }
    if (lh > H - BARRA - 8) lh = H - BARRA - 8;
    if (lw > W - 4) lw = W - 4;
    if (lx + lw > W - 2) lx = W - 2 - lw;
    if (lx < 2) lx = 2;
    if (ly + lh > H - 2) ly = H - 2 - lh;
    if (ly < BARRA + 2) ly = BARRA + 2;
    *x = lx; *y = ly; *w = lw; *h = lh;
}
static void desenha_ime(void) {
    if (editando != 2 || !iwin_vis) return;
    tema_carrega();
    cairo_t *c = icr; cairo_push_group(c);
    est_cor(c, "#ffffff", 1); cairo_paint(c);
    est_cor(c, T.destaque, 1); cairo_set_line_width(c, 3); est_ret(c, 1.5, 1.5, iw - 3, ih - 3, 6); cairo_stroke(c);
    double fs = ime.multi ? 17 : ih > 70 ? 22 : ih * 0.42; if (fs < 15) fs = 15; if (fs > 22) fs = 22; fs *= EST_FONTE;
    cairo_select_font_face(c, "DejaVu Sans", 0, 0); cairo_set_font_size(c, fs);
    double maxw = iw - 24 - (ime.senha ? 0 : 0);
    char vis[4096 * 3 / 2]; const char *t = campo;
    if (ime.senha && !est_ver_senha) {   /* bolinhas, uma por caractere UTF-8 */
        size_t k = 0; for (const unsigned char *p = (const unsigned char *)campo; *p && k + 4 < sizeof vis; p++) if ((*p & 0xC0) != 0x80) { memcpy(vis + k, "\xe2\x80\xa2", 3); k += 3; }
        vis[k] = 0; t = vis;
    }
    cairo_text_extents_t te; cairo_font_extents_t fe; cairo_font_extents(c, &fe);
    if (!t[0]) {
        est_cor(c, "#8a96a3", 1); cairo_move_to(c, 12, ime.multi ? 10 + fe.ascent : ih / 2.0 + fs * 0.36);
        cairo_show_text(c, ime.senha ? "Senha" : ime.dica[0] ? ime.dica : "Digite aqui"); cairo_new_path(c);
        est_cor(c, T.destaque, 1); cairo_rectangle(c, 11, ime.multi ? 10 : ih / 2.0 - fs * 0.6, 2, fs * 1.2); cairo_fill(c);
    } else if (!ime.multi) {   /* uma linha: mostra o fim (onde está o cursor) */
        const char *m = t; cairo_text_extents(c, m, &te);
        while (*m && te.x_advance > maxw) { m++; while ((*m & 0xC0) == 0x80) m++; cairo_text_extents(c, m, &te); }
        est_cor(c, "#111111", 1); cairo_move_to(c, 12, ih / 2.0 + fs * 0.36); cairo_show_text(c, m); cairo_new_path(c);
        est_cor(c, T.destaque, 1); cairo_rectangle(c, 13 + te.x_advance, ih / 2.0 - fs * 0.6, 2, fs * 1.2); cairo_fill(c);
    } else {   /* várias linhas: quebra por palavra e mostra as últimas que cabem */
        enum { ML = 200 }; static int ini[ML], fim[ML]; int nl = 0; size_t L = strlen(t), a = 0;
        while (a <= L && nl < ML) {
            size_t b = a, ult_esp = 0; int achou_esp = 0;
            for (;;) {
                if (b >= L || t[b] == '\n') break;
                size_t nb = b + 1; while (nb < L && (t[nb] & 0xC0) == 0x80) nb++;
                char tmp[1024]; size_t n = nb - a < sizeof tmp - 1 ? nb - a : sizeof tmp - 1; memcpy(tmp, t + a, n); tmp[n] = 0;
                cairo_text_extents(c, tmp, &te);
                if (te.x_advance > maxw && b > a) { if (achou_esp) b = ult_esp + 1; break; }
                if (t[b] == ' ') { ult_esp = b; achou_esp = 1; }
                b = nb;
            }
            ini[nl] = (int)a; fim[nl] = (int)b; nl++;
            if (b >= L) break;
            a = t[b] == '\n' ? b + 1 : b;
            if (a == L && t[L - 1] == '\n') { ini[nl] = fim[nl] = (int)L; nl++; break; }
        }
        double lh = fe.height; int cabe = (int)((ih - 16) / lh); if (cabe < 1) cabe = 1;
        int p0 = nl > cabe ? nl - cabe : 0; double yb = 8 + fe.ascent;
        est_cor(c, "#111111", 1);
        for (int i = p0; i < nl; i++, yb += lh) {
            char tmp[1024]; int n = fim[i] - ini[i]; if (n > (int)sizeof tmp - 1) n = sizeof tmp - 1; memcpy(tmp, t + ini[i], n); tmp[n] = 0;
            cairo_move_to(c, 12, yb); cairo_show_text(c, tmp); cairo_new_path(c);
            if (i == nl - 1) { cairo_text_extents(c, tmp, &te); est_cor(c, T.destaque, 1); cairo_rectangle(c, 13 + te.x_advance, yb - fe.ascent, 2, fs * 1.2); cairo_fill(c); est_cor(c, "#111111", 1); }
        }
    }
    cairo_pop_group_to_source(c); cairo_paint(c);
    cairo_surface_flush(isup); xflush();
}
static void ime_posiciona(void) {
    if (editando != 2 || conf_aberta || menu_aberto) { if (iwin_vis) { XUnmapWindow(d, iwin); iwin_vis = 0; } return; }
    double x, y, w, h; ime_local(&x, &y, &w, &h);
    if (ime.pagina && pg && (y < BARRA || y + h > H - 2)) {   /* o teclado tapou o campo: rola a página (local) até ele */
        pg_y = ime.y - (H - BARRA - h) / 3.0 / pg_escala(); pg_limita(); desenha_pagina(); ime_local(&x, &y, &w, &h);
    }
    int nw = (int)w, nh = (int)h;
    XMoveResizeWindow(d, iwin, (int)x, (int)y, nw, nh);
    if (nw != iw || nh != ih) { iw = nw; ih = nh; cairo_xlib_surface_set_size(isup, iw, ih); }
    if (!iwin_vis) { XMapRaised(d, iwin); iwin_vis = 1; } else XRaiseWindow(d, iwin);
    desenha_ime();
}
static void ime_codifica(const char *t, char *o, size_t n) {   /* quebra de linha → \x1f (o protocolo é por linha) */
    size_t k = 0; for (; *t && k + 1 < n; t++) o[k++] = *t == '\n' ? '\x1f' : *t; o[k] = 0;
}
static void ime_envia(void) {   /* texto inteiro, substitui o do campo da página (só se mudou) */
    ime.prazo = 0;
    if (!strcmp(campo, ime.enviado)) return;
    char e[4100]; ime_codifica(campo, e, sizeof e);
    cmd_poe("T %s", e); snprintf(ime.enviado, sizeof ime.enviado, "%s", campo); ime.envios++;
}
static void mostra_quadro(void) {
    char lixo[64]; while (read(pipe_acorda[0], lixo, sizeof lixo) > 0) {}
    Quadro q; int tem = 0;
    pthread_mutex_lock(&trava);
    if (tem_pendente) { q = pendente; tem_pendente = 0; tem = 1; }
    pthread_mutex_unlock(&trava);
    if (!tem) return;
    if (!sem_gl) gl_quadro(&q);
    int64_t lat = agora_us() + offset_us - q.ts_us;
    q.de->solta(q.de, &q);
    if (!sem_gl) gl_desenha(VW, VH, &mapa);
    pthread_mutex_lock(&trava);
    Decod *v = dec_velho; if (v && !(tem_pendente && pendente.de == v)) dec_velho = NULL; else v = NULL;
    pthread_mutex_unlock(&trava);
    if (v) v->fecha(v);   /* nenhum quadro dele em uso */
    double l = lat / 1000.0; if (l > 0 && l < 10000) lat_ms = lat_ms ? lat_ms * 0.9 + l * 0.1 : l;
}
static void alterna_tela_cheia(void) {
    tela_cheia = !tela_cheia;
    XEvent e = {0}; e.xclient.type = ClientMessage; e.xclient.window = win;
    e.xclient.message_type = XInternAtom(d, "_NET_WM_STATE", False); e.xclient.format = 32;
    e.xclient.data.l[0] = tela_cheia ? 1 : 0; e.xclient.data.l[1] = XInternAtom(d, "_NET_WM_STATE_FULLSCREEN", False);
    XSendEvent(d, DefaultRootWindow(d), False, SubstructureRedirectMask | SubstructureNotifyMask, &e);
}
static int teclado_na_tela(void) { return editando || teclado_remoto; }
static void teclado(int mostrar) { if (mostrar) est_foca(d, win); est_executa(mostrar ? "teclado mostrar" : "teclado esconder"); }
static void abre_edicao(void) {
    pthread_mutex_lock(&trava); snprintf(campo, sizeof campo, "%s", url); pthread_mutex_unlock(&trava);
    editando = 1; est_mt.tudo = campo[0] != 0; teclado_remoto = 0; teclado(1);
}
static void abre_campo_remoto(int senha) {   /* 0.6 (R1): campo local por cima do campo da página, com o texto que já existe */
    pthread_mutex_lock(&trava);
    memset(&ime, 0, sizeof ime);
    ime.senha = senha || (rem.ok && rem.senha);
    if (rem.ok) {
        ime.multi = rem.multi; ime.x = rem.x; ime.y = rem.y; ime.w = rem.w; ime.h = rem.h; ime.tem_rect = rem.w > 0 && rem.h > 0;
        snprintf(ime.dica, sizeof ime.dica, "%s", rem.dica);
        if (!ime.senha) snprintf(ime.orig, sizeof ime.orig, "%s", rem.valor);
    }
    pthread_mutex_unlock(&trava);
    snprintf(campo, sizeof campo, "%s", ime.orig); snprintf(ime.enviado, sizeof ime.enviado, "%s", ime.orig);
    campo_senha = ime.senha; est_ver_senha = 0; est_mt.tudo = 0;
    editando = 2; teclado_remoto = 0; teclado_auto = 0; teclado(1);
    registra("campo local: %s%s, retângulo %dx%d+%d+%d", ime.senha ? "senha" : "texto", ime.multi ? " (várias linhas)" : "", ime.w, ime.h, ime.x, ime.y);
    ime_posiciona();
}
static void fecha_edicao(int ir) {
    if (editando == 2) {   /* ir: 1 = Enviar/Pronto ou toque fora (manda o que faltar); 2 = Enter (texto + Enter); 0 = Cancelar */
        if (ir == 2) { char e[4100]; ime_codifica(campo, e, sizeof e); cmd_poe("E %s", e); ime.envios++; }
        else if (ir == 1) ime_envia();
        else if (strcmp(ime.enviado, ime.orig)) { char e[4100]; ime_codifica(ime.orig, e, sizeof e); cmd_poe("T %s", e); }   /* devolve o original */
        memset(campo, 0, sizeof campo); memset(ime.enviado, 0, sizeof ime.enviado); memset(ime.orig, 0, sizeof ime.orig);   /* senha não fica na memória */
        campo_senha = 0; est_ver_senha = 0; ime.prazo = 0;
        editando = 0; est_mt.aberto = 0; est_mt.tudo = 0; teclado(0);
        ime_posiciona();
        return;
    }
    if (ir && campo[0] && despacha(campo)) { memset(campo, 0, sizeof campo); editando = 0; est_mt.aberto = 0; est_mt.tudo = 0; teclado(0); return; }
    if (ir && campo[0]) leitura_on = 0;
    if (ir && campo[0]) { cmd_poe("n %s", campo); pthread_mutex_lock(&trava); snprintf(url, sizeof url, "%s", campo); titulo[0] = 0; pthread_mutex_unlock(&trava); }
    editando = 0; est_mt.aberto = 0; est_mt.tudo = 0; teclado(0);
}
/* Latin-1 (XLookupString) → UTF-8 */
static void latin1_utf8(const char *s, int n, char *o, size_t on) {
    size_t k = 0;
    for (int i = 0; i < n && k + 3 < on; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) o[k++] = (char)c; else { o[k++] = (char)(0xC0 | c >> 6); o[k++] = (char)(0x80 | (c & 0x3F)); }
    }
    o[k] = 0;
}
static void ime_mudou(const char *u) {   /* 0.6: manda a cada palavra (espaço/pontuação) ou depois de 300 ms parado */
    if (editando != 2) return;
    if (u && u[0] && !u[1] && strchr(" .,;:!?\n", u[0])) ime_envia();
    else ime.prazo = agora_us() + 300000;
    desenha_ime();
}
static void tecla_campo(XKeyEvent *ke) {
    char b[16]; KeySym ks = 0; int n = XLookupString(ke, b, sizeof b, &ks, NULL);
    if (est_tecla_colar(ke)) {
        if (est_mt.tudo) campo[0] = 0;
        est_mt.tudo = 0;
        if (editando == 2 && ime.multi) { size_t l = strlen(campo); tu_cola_bruto(d, win, campo + l, sizeof campo - l); }
        else est_cola(d, win, campo, sizeof campo);
        ime_mudou(NULL); return;
    }
    if (ks == XK_Return || ks == XK_KP_Enter) {
        if (editando == 2 && ime.multi) { size_t l = strlen(campo); if (l + 1 < sizeof campo) { campo[l] = '\n'; campo[l + 1] = 0; } ime_mudou("\n"); return; }
        fecha_edicao(editando == 2 ? 2 : 1); return;
    }
    if (ks == XK_Escape) { fecha_edicao(0); return; }
    if (ks == XK_BackSpace) {
        if (!est_mt_substitui(campo)) {
            size_t l = strlen(campo); while (l > 0 && ((unsigned char)campo[l - 1] & 0xC0) == 0x80) l--;   /* apaga o caractere UTF-8 inteiro */
            if (l > 0) l--;
            campo[l] = 0;
        }
        ime_mudou(NULL); return;
    }
    char u[16]; int nu = 0;
    if (!(ke->state & ControlMask)) nu = tu_utf8_de_keysym(ks, u);
    if (nu <= 0 && n > 0 && (unsigned char)b[0] >= 0x20 && b[0] != 0x7f && !(ke->state & ControlMask)) { latin1_utf8(b, n, u, sizeof u); nu = (int)strlen(u); }
    if (nu > 0) {
        u[nu] = 0;
        est_mt_substitui(campo);
        if (strlen(campo) + strlen(u) < sizeof campo) strcat(campo, u);
        ime_mudou(u);
    }
}
static void tecla_remota(XKeyEvent *ke) {
    char b[16]; KeySym ks = 0; int n = XLookupString(ke, b, sizeof b, &ks, NULL);
    if (est_tecla_colar(ke)) {   /* "Colar" do teclado virtual: cola o texto daqui na página remota */
        char t[600] = ""; est_cola(d, win, t, sizeof t); if (t[0]) cmd_poe("s %s", t); return;
    }
    if (n > 0 && (unsigned char)b[0] >= 0x20 && b[0] != 0x7f && !(ke->state & (ControlMask | Mod1Mask))) {
        char u[40]; latin1_utf8(b, n, u, sizeof u); cmd_poe("s %s", u); return;
    }
    const char *nome = XKeysymToString(ks); if (!nome) return;
    if (ks >= XK_Shift_L && ks <= XK_Hyper_R) return;   /* modificador sozinho */
    cmd_poe("k %s%s%s", ke->state & ControlMask ? "ctrl+" : "", ke->state & Mod1Mask ? "alt+" : "", nome);
}

/* toque no vídeo → coordenada remota */
static int remoto(int x, int y, int *rx, int *ry) {
    if (mapa.qw <= 0 || mapa.dw <= 0) return 0;
    *rx = (int)((x - mapa.ox) * mapa.qw / mapa.dw); *ry = (int)((y - mapa.oy) * mapa.qh / mapa.dh);
    return *rx >= 0 && *ry >= 0 && *rx < mapa.qw && *ry < mapa.qh;
}

/* ---------------------------------------------------------------- modo página (0.7, R4) */
static double pg_escala(void) { return pg && pg->w > 0 ? (double)VW / pg->w : 1.0; }
/* sem servidor (23/12, Alan): avisa e oferece um navegador que funciona sem ele (navegador --offline) */
static void abre_offline(void) {
    char u[600], q[1300]; size_t k = 0;
    pthread_mutex_lock(&trava); snprintf(u, sizeof u, "%s", url); pthread_mutex_unlock(&trava);
    for (const char *p = u; *p && k + 5 < sizeof q; p++) { if (*p == '\'') { memcpy(q + k, "'\\''", 4); k += 4; } else q[k++] = *p; }
    q[k] = 0;
    char c[1400];
    if (strncmp(u, "http", 4)) snprintf(c, sizeof c, "navegador --offline");
    else snprintf(c, sizeof c, "navegador --offline '%s'", q);
    registra("abrindo em outro navegador (sem servidor)");
    if (getenv("TELA_DESPACHO_SECO")) { pthread_mutex_lock(&trava); snprintf(desp_info, sizeof desp_info, "offline %s", u); pthread_mutex_unlock(&trava); publica_estado(); return; }
    est_executa(c);
}

/* ---- R3 (0.8): despacho — cada coisa no app certo do tablet ---- */
static int tem_prog(const char *p) { char c[200]; snprintf(c, sizeof c, "/usr/bin/%s", p); if (access(c, X_OK) == 0) return 1; snprintf(c, sizeof c, "/usr/local/bin/%s", p); return access(c, X_OK) == 0; }
static int seco(void) { return getenv("TELA_DESPACHO_SECO") != NULL; }   /* testes: só registra o que abriria */
static void abre_videos(const char *u, const char *tit, const char *tok) {   /* token pelo ambiente, nunca na linha de comando */
    if (seco()) return;
    pid_t p = fork();
    if (p == 0) { if (fork() == 0) { setsid(); setenv("BRISA_YT_TOKEN", tok, 1); execlp("videos", "videos", "--rede", u, tit, "0", (char *)NULL); _exit(127); } _exit(0); }
    if (p > 0) waitpid(p, NULL, 0);
}
static int le_yt_conf(char *base, size_t nb, char *tok, size_t nt) {
    FILE *f = fopen(getenv("YT_CONF") ? getenv("YT_CONF") : "/mnt/sd/yt.conf", "r"); if (!f) return -1;
    char l[400]; base[0] = tok[0] = 0;
    while (fgets(l, sizeof l, f)) { l[strcspn(l, "\r\n")] = 0;
        if (!strncmp(l, "servidor=", 9)) snprintf(base, nb, "%s", l + 9); else if (!strncmp(l, "token=", 6)) snprintf(tok, nt, "%s", l + 6); }
    fclose(f); while (*base && base[strlen(base) - 1] == '/') base[strlen(base) - 1] = 0;
    return base[0] && tok[0] ? 0 : -1;
}
static void *baixa_thread(void *u) {
    (void)u;
    int cod = http_baixa(&srv, baixa_cam, baixa_arq, 60, &baixa_feito, &baixa_total);
    registra("despacho: documento baixado (HTTP %d, %ld KB)", cod, baixa_feito / 1024);
    if (cod == 200 && !seco()) { char c[600]; snprintf(c, sizeof c, "abrir '%s'", baixa_arq); est_executa(c); }
    pthread_mutex_lock(&trava);
    snprintf(desp_info, sizeof desp_info, cod == 200 ? "doc ok %s" : "doc falhou %s", baixa_arq);
    pthread_mutex_unlock(&trava);
    baixando = cod == 200 ? 0 : -1; acorda();
    return NULL;
}
static int despacha(const char *u) {
    char id[32]; int t = desp_tipo(u, id, sizeof id);
    if (t == D_NADA) return 0;
    int64_t ag = agora_us();
    if (!strcmp(u, desp_ult) && ag - desp_t < 5000000) return 1;   /* o mesmo endereço de novo em 5 s: já foi */
    if (t == D_YT) {
        char base[300], tok[200], v[500];
        if (!tem_prog("videos") && !seco()) return 0;
        if (le_yt_conf(base, sizeof base, tok, sizeof tok)) { registra("despacho: YouTube sem /mnt/sd/yt.conf: fica no navegador"); return 0; }
        int q = conf_le_int("yt_qualidade", 360); if (q != 180 && q != 240 && q != 360 && q != 480 && q != 720) q = 360;
        snprintf(v, sizeof v, "%s/yt/video/%s?q=%d", base, id, q);
        abre_videos(v, "YouTube", tok); memset(tok, 0, sizeof tok);
        snprintf(desp_info, sizeof desp_info, "yt %s", id);
    } else if (t == D_VIDEO) {
        if (!tem_prog("videos") && !seco()) return 0;
        char e[1800], v[2200]; desp_codifica(u, e, sizeof e);
        snprintf(v, sizeof v, "http://%s:%d%s/video?u=%s", srv.host, srv.porta, srv.pref, e);
        char nome[128]; desp_nome(u, id, nome, sizeof nome);
        abre_videos(v, nome, srv.token);
        snprintf(desp_info, sizeof desp_info, "video %s", nome);
    } else {
        if (baixando > 0) return 1;
        const char *dir = access("/mnt/cartao/lost+found", F_OK) == 0 ? "/mnt/cartao/Downloads" : "/tmp/Downloads";
        mkdir(dir, 0755);
        desp_nome(u, id, baixa_nome, sizeof baixa_nome);
        snprintf(baixa_arq, sizeof baixa_arq, "%s/%s", dir, baixa_nome);
        char e[1800]; desp_codifica(u, e, sizeof e); snprintf(baixa_cam, sizeof baixa_cam, "/baixa?u=%s", e);
        baixa_feito = 0; baixa_total = -1; baixando = 1;
        snprintf(desp_info, sizeof desp_info, "doc baixando %s", baixa_arq);
        pthread_t th; if (pthread_create(&th, NULL, baixa_thread, NULL) == 0) pthread_detach(th); else baixando = -1;
    }
    snprintf(desp_ult, sizeof desp_ult, "%s", u); desp_t = ag;
    registra("despacho: %s", desp_info);
    return 1;
}
static int pg_vis_alt(void) { return VH; }
static void pg_limita(void) {
    if (!pg) { pg_y = 0; return; }
    double mx = pg->h - pg_vis_alt() / pg_escala(); if (mx < 0) mx = 0;
    if (pg_y > mx) pg_y = mx;
    if (pg_y < 0) pg_y = 0;
}
static void pg_solta_ladrilhos(int todos) {
    for (int k = 0; k < MAXL; k++) {
        if (!todos && pg_lad[k]) { pg_est[k] = 3; continue; }   /* conteúdo velho fica na tela até o novo chegar */
        if (pg_lad[k]) cairo_surface_destroy(pg_lad[k]);
        pg_lad[k] = NULL; pg_est[k] = 0;
    }
}
static void desenha_pagina(void) {
    if (!modo_pagina || conf_aberta || menu_aberto) return;
    tema_carrega();
    cairo_t *c = pcr; int vh = pg_vis_alt();
    if (!pg) {
        est_fundo(c, VW, vh);
        est_cor(c, T.texto2, 1);
        const char *m = pg_erro == -2 ? "Servidor não configurado (/mnt/sd/tela.conf)" : pg_erro == -1 ? "Sem conexão com o servidor" :
                        pg_erro ? "A página não respondeu — toque em ⟳" : "Carregando a página…";
        {   /* F6b: quebra em até 2 linhas (cabendo numa, sai igual ao est_texto centrado); a 2ª sobe o bloco */
            char L2[2][160]; int nl = est_quebra(c, m, VW - 40, 16, 1, L2, 2); double px = 16 * EST_FONTE;
            double base = vh / 2.0 - (pg_erro < 0 ? 50 : 0) - (nl - 1) * est_entrelinha(16);
            est_texto_caixa(c, m, 20, base - px * 0.95, VW - 40, 16, 1, 2, 1);
        }
        off_w = 0;
        if (pg_erro < 0) {   /* sem servidor: oferece um navegador que funciona sem ele */
            off_w = VW - 60 > 360 ? 360 : VW - 60; off_h = 56; off_x = (VW - off_w) / 2; off_y = vh / 2.0 - 10;
            est_botao(c, off_x, off_y, off_w, off_h, "Abrir em outro navegador", T.destaque, 16);
            est_cor(c, T.texto2, 1); est_texto(c, "o NetSurf e os outros funcionam sem o servidor", VW / 2.0, off_y + off_h + 26, 12, 0, 1, VW - 40);
        }
        cairo_surface_flush(psup); xflush(); return;
    }
    pg_limita();
    double s = pg_escala(); int k0 = (int)(pg_y / pg->lad), k1 = (int)((pg_y + vh / s) / pg->lad);
    if (k1 >= pg->n) k1 = pg->n - 1;
    if (k1 + 1 < pg->n && k1 + 1 < MAXL && (pg_est[k1 + 1] == 0 || pg_est[k1 + 1] == 3)) { pg_quer(pg->id, k1 + 1); pg_est[k1 + 1] = pg_est[k1 + 1] == 3 ? 5 : 1; }   /* o próximo, antes (a pilha atende o último pedido primeiro) */
    for (int k = k1; k >= k0 && k < MAXL; k--) if (pg_est[k] == 0 || pg_est[k] == 3) { pg_quer(pg->id, k); pg_est[k] = pg_est[k] == 3 ? 5 : 1; }
    for (int k = k0; k <= k1 && k < MAXL; k++) {
        double y0 = (k * pg->lad - pg_y) * s, alt = (double)(pg->h - k * pg->lad < pg->lad ? pg->h - k * pg->lad : pg->lad) * s;
        if (pg_lad[k]) {
            cairo_save(c); cairo_rectangle(c, 0, y0, VW, alt); cairo_clip(c); cairo_translate(c, 0, y0);
            if (s != 1.0) cairo_scale(c, s, s);
            cairo_set_source_surface(c, pg_lad[k], 0, 0); cairo_paint(c); cairo_restore(c);
        } else {
            est_cor(c, T.escuro ? "#1b2430" : "#eceff3", 1); cairo_rectangle(c, 0, y0, VW, alt); cairo_fill(c);
            double ya = y0 < 0 ? 0 : y0, yb = y0 + alt > vh ? vh : y0 + alt;
            est_cor(c, T.texto2, 1); est_texto(c, pg_est[k] == 4 ? "Não deu para carregar este pedaço" : "Carregando…", VW / 2.0, (ya + yb) / 2, 14, 0, 1, VW - 40);
        }
    }
    double fim = (pg->h - pg_y) * s;
    if (fim < vh) {
        est_cor(c, T.escuro ? "#0e151d" : "#dde3ea", 1); cairo_rectangle(c, 0, fim, VW, vh - fim); cairo_fill(c);
        if (pg->h_total > pg->h) { est_cor(c, T.texto2, 1); est_texto(c, "Página muito longa: o resto só no modo ao vivo", VW / 2.0, fim + 30, 13, 0, 1, VW - 40); }
    }
    if (pg->h * s > vh) {   /* barra de rolagem fina */
        double bh = vh * vh / (pg->h * s); if (bh < 30) bh = 30;
        double by = pg_y * s / (pg->h * s - vh) * (vh - bh);
        est_cor(c, "#000000", 0.35); est_ret(c, VW - 6, by, 4, bh, 2); cairo_fill(c);
    }
    if (pg_realce.ate > agora_us()) {
        est_cor(c, T.destaque, 0.9); cairo_set_line_width(c, 3);
        est_ret(c, pg_realce.x * s - 2, (pg_realce.y - pg_y) * s - 2, pg_realce.w * s + 4, pg_realce.h * s + 4, 6); cairo_stroke(c);
    }
    cairo_surface_flush(psup); xflush();
    for (int k = 0; k < MAXL; k++)   /* guarda só os pedaços perto da tela (memória do X) */
        if ((k < k0 - 3 || k > k1 + 3) && pg_lad[k] && pg_est[k] == 2) { cairo_surface_destroy(pg_lad[k]); pg_lad[k] = NULL; pg_est[k] = 0; }
}
static void pg_recebe(void) {   /* mapas e pedaços que a thread terminou */
    int err = 0; Pagina *n = pg_pega_mapa(&err);
    if (n) {
        int mesma = pg && !strcmp(pg->url, n->url) && pg->lad == n->lad && pg->w == n->w && pg->leitura == n->leitura;
        pg_solta_ladrilhos(!mesma);
        for (int k = n->n; k < MAXL; k++) if (pg_lad[k]) { cairo_surface_destroy(pg_lad[k]); pg_lad[k] = NULL; pg_est[k] = 0; }
        if (!mesma) pg_y = n->sy > 0 ? n->sy : 0;
        pg_ms_mapa = (int)((agora_us() - n->t_pedido) / 1000); pg_ms_primeiro = 0; pg_bytes = 0; pg_erro = 0;
        pg_libera(pg); pg = n;
        pthread_mutex_lock(&trava); snprintf(url, sizeof url, "%s", pg->url); snprintf(titulo, sizeof titulo, "%s", pg->titulo); pthread_mutex_unlock(&trava);
        registra("modo página: id %d, %dx%d (%d pedaços), %d itens, %d ms (servidor %d ms)", pg->id, pg->w, pg->h, pg->n, pg->nit, pg_ms_mapa, pg->ms_servidor);
        desenha_pagina(); desenha_barra();
        if (editando == 2) ime_posiciona();
    } else if (err) { pg_erro = err; if (!pg) desenha_pagina(); }
    int id, k; cairo_surface_t *img; long b; int novo = 0;
    while (pg_pega_ladrilho(&id, &k, &img, &b)) {
        if (!pg || id != pg->id || k < 0 || k >= MAXL) { if (img) cairo_surface_destroy(img); continue; }
        if (!img) { if (!pg_lad[k]) pg_est[k] = 4; else pg_est[k] = 3; continue; }
        int w = cairo_image_surface_get_width(img), h = cairo_image_surface_get_height(img);
        cairo_surface_t *x = cairo_surface_create_similar(psup, CAIRO_CONTENT_COLOR, w, h);   /* pixmap do X: rolar não sobe pixels */
        cairo_t *t = cairo_create(x); cairo_set_source_surface(t, img, 0, 0); cairo_paint(t); cairo_destroy(t);
        cairo_surface_destroy(img);
        if (pg_lad[k]) cairo_surface_destroy(pg_lad[k]);
        pg_lad[k] = x; pg_est[k] = 2; pg_bytes += b; novo = 1;
        if (!pg_ms_primeiro && k == (int)(pg_y / pg->lad)) pg_ms_primeiro = (int)((agora_us() - pg->t_pedido) / 1000);
    }
    if (novo) { desenha_pagina(); publica_estado(); }
}
static void mostra_area(void) {   /* mostra a área certa (página ou vídeo) e esconde a outra */
    if (conf_aberta || menu_aberto) { XUnmapWindow(d, vwin); XUnmapWindow(d, pwin); return; }
    if (modo_pagina) { XUnmapWindow(d, vwin); XMapWindow(d, pwin); } else { XUnmapWindow(d, pwin); XMapWindow(d, vwin); }
}
static void troca_modo(int pagina, int automatico) {
    if (editando == 2) fecha_edicao(1);
    pthread_mutex_lock(&trava);
    modo_pagina = pagina; ao_vivo_auto = automatico;
    if (pagina && fluxo_fd >= 0) shutdown(fluxo_fd, SHUT_RDWR);
    pthread_cond_signal(&cond_vis);
    pthread_mutex_unlock(&trava);
    if (pagina) pg_versao_pedida = -1;   /* página nova (o que mudou enquanto estava ao vivo) */
    registra("modo: %s%s", pagina ? "página" : "ao vivo", automatico ? " (vídeo na página)" : "");
    mostra_area(); desenha_barra();
}
static void pg_rola_por(double dy) { if (!pg) return; pg_y += dy / pg_escala(); pg_limita(); desenha_pagina(); }
static void abre_campo_pagina(const PgItem *it) {   /* toque num campo no modo página: campo local na posição dele */
    pthread_mutex_lock(&trava); rem.ok = 0; pthread_mutex_unlock(&trava);
    memset(&ime, 0, sizeof ime);
    ime.pagina = 1; ime.aguarda = 1; ime.senha = it->tipo == 's'; ime.multi = it->multi;
    ime.x = it->x; ime.y = it->y; ime.w = it->w; ime.h = it->h; ime.tem_rect = 1;
    campo[0] = 0; campo_senha = ime.senha; est_ver_senha = 0; est_mt.tudo = 0;
    editando = 2; teclado_remoto = 0; teclado_auto = 0; teclado(1);
    registra("campo local (modo página): %s %dx%d+%d+%d", ime.senha ? "senha" : "texto", it->w, it->h, it->x, it->y);
    ime_posiciona(); desenha_barra();
}
static void pg_toque(int x, int y) {
    if (pg && pg->leitura) return;   /* modo leitura: só rolar (sair pelo ⋮, ◀ ou ⟳) */
    if (!pg) { if (off_w > 0 && x >= off_x - 6 && x <= off_x + off_w + 6 && y >= off_y - 6 && y <= off_y + off_h + 6) abre_offline(); return; }
    double s = pg_escala(); int X = (int)(x / s), Y = (int)(pg_y + y / s);
    const PgItem *it = pg_item_em(pg, X, Y);
    if (it) { pg_realce.x = it->x; pg_realce.y = it->y; pg_realce.w = it->w; pg_realce.h = it->h; pg_realce.ate = agora_us() + 350000; }
    registra("modo página: toque %d,%d → %c%s%s", X, Y, it ? it->tipo : '-', it && it->href ? " " : "", it && it->href ? it->href : "");
    if (it && it->tipo == 'a' && it->href && despacha(it->href)) { desenha_pagina(); desenha_barra(); return; }   /* R3 */
    if (it && (it->tipo == 'c' || it->tipo == 's')) { cmd_poe("P %d %d", it->x + it->w / 2, it->y + it->h / 2); abre_campo_pagina(it); }
    else cmd_poe("P %d %d", X, Y);
    desenha_pagina();
}
static void pg_longo(int x, int y) {   /* segurar num link: copia o endereço */
    if (!pg) return;
    double s = pg_escala(); const PgItem *it = pg_item_em(pg, (int)(x / s), (int)(pg_y + y / s));
    if (it && it->tipo == 'a' && it->href) { est_copia_dp(d, it->href); registra("modo página: endereço do link copiado"); }
}

/* estado para o teste automático: chave=valor + zonas (tu_estado_*), só com TELA_ESTADO */
static void est_linha(const char *k, const char *v) {   /* quebra de linha vira \n literal */
    fprintf(tu_est_f, "%s=", k); for (; *v; v++) { if (*v == '\n') fputs("\\n", tu_est_f); else fputc(*v, tu_est_f); } fputc('\n', tu_est_f);
}
static void publica_estado(void) {
    if (!getenv("TELA_ESTADO") || !tu_estado_abre("TELA_ESTADO")) return;
    int ox = 0, oy = 0; Window filho; XTranslateCoordinates(d, win, DefaultRootWindow(d), 0, 0, &ox, &oy, &filho);
    pthread_mutex_lock(&trava);
    fprintf(tu_est_f, "tela=%s\norigem=%d %d\njanela=%d %d\nconectado=%d\neditando=%d\nfoco=%s\nime_envios=%d\nteclado=%d\n",
            modo_tela(), ox, oy, W, H, conectado, editando, foco_rem, ime.envios, editando || teclado_remoto);
    est_linha("url", url); est_linha("titulo", titulo);
    if (desp_info[0]) est_linha("despacho", desp_info);
    if (!pg && pg_erro < 0) fprintf(tu_est_f, "sem_servidor=1\noff_rect=%.0f %.0f %.0f %.0f\n", off_x, off_y + BARRA, off_w, off_h);
    if (pg && pg->leitura) { char a[600], b[300]; int ni; pg_leitura_resumo(a, sizeof a, b, sizeof b, &ni); est_linha("leit_txt", a); est_linha("leit_fim", b); fprintf(tu_est_f, "leit_img=%d\n", ni); }
    fprintf(tu_est_f, "mapa=%.0f %.0f %.0f %.0f %d %d\n", mapa.ox, mapa.oy + BARRA, mapa.dw, mapa.dh, mapa.qw, mapa.qh);
    if (editando == 2) {
        if (ime.senha) fprintf(tu_est_f, "campo_senha=1\ncampo_len=%zu\n", strlen(campo)); else est_linha("campo", campo);
        if (iwin_vis) { int x = 0, y = 0; XWindowAttributes a; XGetWindowAttributes(d, iwin, &a); x = a.x; y = a.y; fprintf(tu_est_f, "ime_rect=%d %d %d %d\n", x, y, iw, ih); }
        fprintf(tu_est_f, "ime_multi=%d\n", ime.multi);
    }
    fprintf(tu_est_f, "leitura=%d\npg_leitura=%d\n", leitura_on, pg ? pg->leitura : 0);
    fprintf(tu_est_f, "modo=%s\nvideo=%d\nao_vivo_auto=%d\narea=0 %d %d %d\n", modo_pagina ? "pagina" : "vivo", video_srv, ao_vivo_auto, BARRA, VW, VH);
    if (pg) fprintf(tu_est_f, "pg_id=%d\npg_w=%d\npg_h=%d\npg_n=%d\npg_y=%.0f\npg_escala=%.3f\npg_itens=%d\npg_ms_mapa=%d\npg_ms_primeiro=%d\npg_kb=%ld\n",
                    pg->id, pg->w, pg->h, pg->n, pg_y, pg_escala(), pg->nit, pg_ms_mapa, pg_ms_primeiro, pg_bytes / 1024);
    { int nok = 0; for (int k = 0; k < MAXL; k++) nok += pg_est[k] == 2; fprintf(tu_est_f, "pg_ok=%d\npg_erro=%d\nsrv_ok=%d\n", nok, pg_erro, srv_ok); }
    if (rem.ok) { fprintf(tu_est_f, "rem_tipo=%s\nrem_rect=%d %d %d %d\n", rem.senha ? "senha" : "texto", rem.x, rem.y, rem.w, rem.h); if (!rem.senha) est_linha("rem_valor", rem.valor); }
    pthread_mutex_unlock(&trava);
    tu_estado_fecha();
}
static void avisa_standby(void) {   /* conectado e visível: a tela não apaga (vídeo sem toque) */
    FILE *f = fopen("/tmp/standby-tela.pid", "r"); int pid = 0;
    if (f) { if (fscanf(f, "%d", &pid) != 1) pid = 0; fclose(f); }
    if (pid > 1) kill(pid, SIGUSR1);
}

#define VID(w_) ((w_) == vwin || (w_) == pwin)
/* ---- prévia sem X nem rede (F6b, 24/12; scripts/testes/texto-apps): TELA_PNG=arq TELA_W/_H, TELA_TELA =
   principal | semservidor | semconexao | estat | endereco | campo | senha | conf | menu. Não lê o tela.conf nem conecta. */
static int previa(void) {
    const char *t = getenv("TELA_TELA") ? getenv("TELA_TELA") : "principal";
    W = getenv("TELA_W") ? atoi(getenv("TELA_W")) : 800; H = getenv("TELA_H") ? atoi(getenv("TELA_H")) : 480;
    tema_carrega(); op_carrega(); VW = W; VH = H - BARRA;
    sup = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H); cr = cairo_create(sup);
    psup = sup; pcr = cairo_create(sup); cairo_translate(pcr, 0, BARRA); cairo_rectangle(pcr, 0, 0, VW, VH); cairo_clip(pcr);
    static Decod falso = {.nome = "VPU"}; dec = &falso;
    modo_pagina = 1;
    snprintf(url, sizeof url, "https://pt.wikipedia.org/wiki/Allwinner_Technology");
    snprintf(titulo, sizeof titulo, "Allwinner Technology – Wikipédia, a enciclopédia livre");
    if (!strcmp(t, "semservidor")) { pg_erro = -2; url[0] = titulo[0] = 0; snprintf(estado, sizeof estado, "Configure o servidor em /mnt/sd/tela.conf (servidor= e token=)"); }
    else if (!strcmp(t, "semconexao")) { pg_erro = -1; snprintf(estado, sizeof estado, "Sem conexão com o servidor"); }
    else if (!strcmp(t, "estat")) { modo_pagina = 0; conectado = 1; op.estat = 1; lat_ms = 84; rtt_ms = 12; qps = 24; kbps = 1830; snprintf(perfil, sizeof perfil, "video"); }
    else if (!strcmp(t, "endereco")) { editando = 1; snprintf(campo, sizeof campo, "%s", url); }
    else if (!strcmp(t, "campo") || !strcmp(t, "senha")) {
        editando = 2; ime.senha = !strcmp(t, "senha"); ime.pagina = 0; ime.tem_rect = 0;
        snprintf(ime.dica, sizeof ime.dica, "Pesquisar na Wikipédia em português");
        snprintf(campo, sizeof campo, "%s", ime.senha ? "segredo" : "Allwinner A13");
    }
    else if (!strcmp(t, "conf")) conf_aberta = 1;
    else if (!strcmp(t, "menu")) menu_aberto = 1;
    est_fundo(cr, W, H);
    if (!modo_pagina && !conf_aberta && !menu_aberto) { cairo_set_source_rgb(cr, 0, 0, 0); cairo_rectangle(cr, 0, BARRA, W, VH); cairo_fill(cr); }
    desenha_pagina(); desenha_barra();
    if (editando == 2) {   /* campo local (iwin) no lugar dele */
        double x, y, w, h; ime_local(&x, &y, &w, &h); iw = (int)w; ih = (int)h; iwin_vis = 1;
        isup = sup; icr = cairo_create(sup); cairo_translate(icr, (int)x, (int)y); cairo_rectangle(icr, 0, 0, iw, ih); cairo_clip(icr);
        desenha_ime();
    }
    cairo_surface_write_to_png(sup, getenv("TELA_PNG"));
    return 0;
}
int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    EST_TEXTO_RESPONSIVO = 1;   /* F6b (24/12): rótulos com limite abreviam / "…" em vez de encolher sem fim */
    if (getenv("TELA_PNG")) return previa();
    if (!(d = XOpenDisplay(NULL))) return 1;
    tema_carrega();
    Atom a_abrir = XInternAtom(d, "_TELA_ABRIR", False), a_utf8 = XInternAtom(d, "UTF8_STRING", False);
    if (est_ja_aberto(d, "tela")) {   /* já aberto: manda o endereço para ele (navegador/abre-link URL) */
        if (argc > 1 && argv[1][0]) { XChangeProperty(d, DefaultRootWindow(d), a_abrir, a_utf8, 8, PropModeReplace, (unsigned char *)argv[1], (int)strlen(argv[1])); XSync(d, False); }
        return 0;
    }
    XSelectInput(d, DefaultRootWindow(d), PropertyChangeMask);
    op_carrega();
    cmd_poe(op.computador ? "A computador" : "A celular");   /* 19/12: versão dos sites (o servidor só reabre se mudou) */
    if (argc > 1 && argv[1][0] && desp_tipo(argv[1], (char[32]){0}, 32) != D_NADA) { /* R3: abre no app certo depois que a conexão subir */ }
    else if (argc > 1 && argv[1][0]) cmd_poe("n %s", argv[1]);   /* 0.6: tela URL */
    else if (!op.restaura) cmd_poe("n https://html.duckduckgo.com/html/");   /* 18/12: começar sempre no buscador */
    scr = DefaultScreen(d); W = DisplayWidth(d, scr); H = DisplayHeight(d, scr);
    win = XCreateSimpleWindow(d, RootWindow(d, scr), 0, 0, W, H, 0, 0, BlackPixel(d, scr));
    est_janela_app(d, win, "Navegador Brisa", "tela");
    XSelectInput(d, win, ExposureMask | ButtonPressMask | ButtonReleaseMask | StructureNotifyMask | KeyPressMask | VisibilityChangeMask);
    vwin = XCreateSimpleWindow(d, win, 0, BARRA, W, H - BARRA, 0, 0, BlackPixel(d, scr));
    XSelectInput(d, vwin, ExposureMask | ButtonPressMask | ButtonReleaseMask | ButtonMotionMask);
    iwin = XCreateSimpleWindow(d, win, 0, BARRA, 10, 10, 0, 0, WhitePixel(d, scr));   /* 0.6: campo local por cima da página */
    XSelectInput(d, iwin, ExposureMask | ButtonPressMask | ButtonReleaseMask);
    pwin = XCreateSimpleWindow(d, win, 0, BARRA, W, H - BARRA, 0, 0, WhitePixel(d, scr));   /* 0.7: modo página */
    XSelectInput(d, pwin, ExposureMask | ButtonPressMask | ButtonReleaseMask | ButtonMotionMask);
    modo_pagina = op.pagina;
    if (getenv("TELA_MODO_INICIAL")) modo_pagina = !strcmp(getenv("TELA_MODO_INICIAL"), "pagina");   /* testes */
    XMapWindow(d, modo_pagina ? pwin : vwin); XMapRaised(d, win); XSync(d, False);
    isup = cairo_xlib_surface_create(d, iwin, DefaultVisual(d, scr), 10, 10); icr = cairo_create(isup);
    psup = cairo_xlib_surface_create(d, pwin, DefaultVisual(d, scr), W, H - BARRA); pcr = cairo_create(psup);
    sup = cairo_xlib_surface_create(d, win, DefaultVisual(d, scr), W, H); cr = cairo_create(sup);
    sem_gl = gl_inicia(d, vwin) != 0;
    if (pipe2(pipe_acorda, O_NONBLOCK | O_CLOEXEC)) return 1;

    if ((dec = decod_vpu_abre())) { dec->ao_quadro = publica; dec_sw = decod_lavc_abre(); usa_vpu = 1; } else dec = decod_lavc_abre();
    registra("decodificador: %s", dec ? dec->nome : "nenhum");
    if (!dec) { fprintf(stderr, "tela: sem decodificador H.264\n"); return 1; }
    int configurado = le_conf() == 0;
    if (configurado && argc > 1 && argv[1][0] && desp_tipo(argv[1], (char[32]){0}, 32) != D_NADA && !despacha(argv[1])) cmd_poe("n %s", argv[1]);
    pthread_t tf = 0; int inicia_fluxo = 0;
    if (!configurado) snprintf(estado, sizeof estado, "Configure o servidor em /mnt/sd/tela.conf (servidor= e token=)");
    else if (sem_gl) snprintf(estado, sizeof estado, "Sem OpenGL ES: não dá para exibir");
    else { cmd_inicia(&srv, resposta); pg_inicia(&srv, acorda); inicia_fluxo = 1; }   /* o fluxo começa quando o tamanho da janela assentar */
    registra("início: %s", configurado ? "configurado" : "sem configuração");
    if (!configurado) pg_erro = -2;
    int64_t t_inicio = agora_us();
    const int tem_estado = getenv("TELA_ESTADO") != NULL;
    layout();

    /* ---- gesto no vídeo (0.2) ---- */
    int dedo = 0, px = 0, py = 0, ux = 0, uy = 0, arrasta = 0, longo = 0, alvo = -1;
    double acc_x = 0, acc_y = 0;                       /* pixels ainda não convertidos em "dentes" de roda */
    int64_t t_solta = 0; int ultimo_arrasto = 0;        /* repique: soltar+apertar em < REPIQUE = mesmo gesto */
    int toque_pend = 0; int64_t toque_prazo = 0;        /* o clique sai REPIQUE depois de soltar (se não repicar) */
    int inercia = 0; double vx = 0, vy = 0; int64_t t_inercia = 0;
    enum { NAM = 8 }; int64_t am_t[NAM]; int am_x[NAM], am_y[NAM], nam = 0;   /* amostras para a velocidade */
    const int64_t REPIQUE = 70000;
    const int LIMIAR = conf_le_int("tela_limiar_arrasto", 16);
    double passo = conf_le_int("tela_passo_rolagem", 24);   /* pixels por dente (Firefox com delta_multiplier 34: medido 24,6 px em 16/12) */
    time_t ult_barra = 0, ult_standby = 0;
    desenha_barra();

#define ROLA(dx_, dy_) do { \
        int ddx = (int)((dx_) / passo), ddy = (int)((dy_) / passo); \
        if (ddx || ddy) { int rx_, ry_; if (remoto(px, py, &rx_, &ry_)) cmd_poe("w %d %d %d %d", ddx, ddy, rx_, ry_); else cmd_poe("w %d %d", ddx, ddy); \
                          acc_x -= ddx * passo; acc_y -= ddy * passo; } } while (0)

    for (;;) {
        while (!XPending(d)) {
            int64_t ag = agora_us();
            if (inicia_fluxo && ag >= t_tamanho) {   /* tamanho assentou: pede ao servidor e (1ª vez) abre o fluxo */
                confere_tamanho();
                if (!tf) pthread_create(&tf, NULL, fluxo, NULL);
                t_tamanho = INT64_MAX;
            }
            if (editando == 2 && ime.prazo && ag >= ime.prazo) ime_envia();
            if (toque_pend && ag >= toque_prazo) {
                toque_pend = 0; int rx, ry;
                if (modo_pagina) pg_toque(px, py);
                else if (remoto(px, py, &rx, &ry)) cmd_poe("t %d %d", rx, ry);   /* posição do APERTAR: o dedo deriva ao soltar */
            }
            if (inercia) {   /* rolagem continua depois de soltar e desacelera (~0,33 s de constante) */
                double dt = (ag - t_inercia) / 1e6; t_inercia = ag;
                if (modo_pagina) { double y0 = pg_y; pg_rola_por(vy * dt); if (pg_y == y0) vx = vy = 0; }
                else { acc_x += vx * dt; acc_y += vy * dt; ROLA(acc_x, acc_y); }
                double k = exp(-dt / 0.33); vx *= k; vy *= k;
                if (fabs(vx) < 60 && fabs(vy) < 60) { inercia = 0; if (modo_pagina) publica_estado(); }
            }
            int64_t prazo = 1000000;
            if (inercia) prazo = 33000;
            if (toque_pend && toque_prazo - ag < prazo) prazo = toque_prazo - ag;
            if (editando == 2 && ime.prazo && ime.prazo - ag < prazo) prazo = ime.prazo - ag;
            if (inicia_fluxo && t_tamanho != INT64_MAX && t_tamanho - ag < prazo) prazo = t_tamanho - ag;
            if (prazo < 1000) prazo = 1000;
            fd_set fs; FD_ZERO(&fs); FD_SET(ConnectionNumber(d), &fs); FD_SET(pipe_acorda[0], &fs);
            int mx = ConnectionNumber(d) > pipe_acorda[0] ? ConnectionNumber(d) : pipe_acorda[0];
            struct timeval tv = {prazo / 1000000, prazo % 1000000};
            int r = select(mx + 1, &fs, NULL, NULL, &tv);
            if (r > 0 && FD_ISSET(pipe_acorda[0], &fs)) { mostra_quadro(); if (modo_pagina) pg_recebe(); else if (editando == 2) ime_posiciona(); }
            ag = agora_us();
            if (srv_ok && ag - srv_ok_t > 4000000) { srv_ok = 0; desenha_barra(); }
            if (modo_pagina && !pg && configurado && !srv_ok && !pg_erro && ag - t_inicio > 6000000) { pg_erro = -1; desenha_pagina(); }   /* servidor não responde */
            if (pg_erro == -1 && srv_ok && !pg) { pg_erro = 0; pg_versao_pedida = -1; desenha_pagina(); }
            pthread_mutex_lock(&trava); int pv = pg_versao_srv, pc = pg_carregando_srv, vs = video_srv; pthread_mutex_unlock(&trava);
            /* modo página: página nova quando o servidor avisa que mudou (endereço, fim do carregamento, resposta a um toque) */
            if (modo_pagina && !leitura_on && inicia_fluxo && visivel && !conf_aberta && !menu_aberto && pv && pv != pg_versao_pedida && !pc && ag >= pg_proximo && t_tamanho == INT64_MAX) {
                pg_versao_pedida = pv; pg_proximo = ag + 800000;
                int ph = teclado_na_tela() && pg_alt_pedida ? pg_alt_pedida : VH & ~1; pg_alt_pedida = ph;
                pg_pede(VW & ~1, ph); desenha_barra();
            }
            if (editando == 2 && ime.aguarda) {   /* modo página: o texto do campo chega depois do toque (linha F) */
                pthread_mutex_lock(&trava);
                if (rem.ok && abs(rem.w - ime.w) <= 3 && abs(rem.h - ime.h) <= 3) {
                    ime.aguarda = 0; ime.multi = rem.multi; snprintf(ime.dica, sizeof ime.dica, "%s", rem.dica);
                    if (!ime.senha) { snprintf(ime.orig, sizeof ime.orig, "%s", rem.valor); if (!strcmp(campo, ime.enviado) && !campo[0]) { snprintf(campo, sizeof campo, "%s", rem.valor); snprintf(ime.enviado, sizeof ime.enviado, "%s", rem.valor); } }
                }
                pthread_mutex_unlock(&trava);
                if (!ime.aguarda) { ime_posiciona(); desenha_barra(); }
            }
            /* R3: a página foi para um vídeo do YouTube / documento / vídeo direto (link no modo ao vivo, redirecionamento) →
               abre no app certo e volta à página anterior no navegador */
            { static char u_ant[600]; char u_ag[600];
              pthread_mutex_lock(&trava); snprintf(u_ag, sizeof u_ag, "%s", url); pthread_mutex_unlock(&trava);
              if (strcmp(u_ag, u_ant)) { snprintf(u_ant, sizeof u_ant, "%s", u_ag);
                  char id_[32]; if (desp_tipo(u_ag, id_, sizeof id_) != D_NADA && despacha(u_ag)) { cmd_poe("v"); registra("despacho: voltando a página no navegador"); } } }
            if (baixando) { static int64_t ult_bx; if (ag - ult_bx > 1000000) { ult_bx = ag; desenha_barra(); if (baixando < 0) baixando = 0; } }
            /* vídeo com som na página → ao vivo (sozinho); acabou o vídeo → volta ao modo página */
            static int64_t sem_video_desde;
            if (modo_pagina && vs == 2 && !editando) troca_modo(0, 1);
            if (!modo_pagina && ao_vivo_auto) { if (vs) sem_video_desde = 0; else if (!sem_video_desde) sem_video_desde = ag; else if (ag - sem_video_desde > 6000000) { sem_video_desde = 0; troca_modo(1, 0); } }
            pthread_mutex_lock(&trava); int fm = foco_mudou; foco_mudou = 0; int em_campo = strcmp(foco_rem, "-") != 0; pthread_mutex_unlock(&trava);
            static int64_t sem_foco_desde;
            if (editando == 2 && !em_campo) { if (!sem_foco_desde) sem_foco_desde = ag; else if (ag - sem_foco_desde > 1500000) { registra("campo local: a página tirou o foco do campo"); fecha_edicao(1); desenha_barra(); } }
            else sem_foco_desde = 0;
            if (fm && !editando && op.teclado_auto) {   /* 0.4: campo de texto da página em foco → teclado sobe sozinho; saiu → desce (se fomos nós) */
                pthread_mutex_lock(&trava); int senha = !strcmp(foco_rem, "senha"); pthread_mutex_unlock(&trava);
                if (em_campo && !teclado_remoto) { abre_campo_remoto(senha); desenha_barra(); }
                else if (!em_campo && teclado_auto) { teclado_remoto = 0; teclado_auto = 0; teclado(0); desenha_barra(); }
            }
            time_t agt = time(NULL);
            if (agt != ult_barra) { ult_barra = agt; if (!modo_pagina) desenha_barra(); else { static int oc_ant = -1; int oc = pg_ocupado() || pc; if (oc != oc_ant) { oc_ant = oc; desenha_barra(); } else if (tem_estado) publica_estado(); } }   /* estatística: no máximo 1x por segundo (só ao vivo) */
            if (conectado && visivel && !modo_pagina && agt - ult_standby >= 20) { ult_standby = agt; avisa_standby(); }
        }
        XEvent e; XNextEvent(d, &e);
        if (est_pediu_fechar(&e)) break;
        if (e.type == PropertyNotify && e.xproperty.atom == a_abrir && e.xproperty.state == PropertyNewValue) {
            Atom t; int f; unsigned long n, r; unsigned char *v = NULL;
            if (XGetWindowProperty(d, DefaultRootWindow(d), a_abrir, 0, 1024, True, a_utf8, &t, &f, &n, &r, &v) == Success && v && n) {
                if (editando) fecha_edicao(editando == 2 ? 1 : 0);
                if (despacha((char *)v)) { XFree(v); continue; }
                cmd_poe("n %s", (char *)v); registra("endereço vindo de outro app"); pthread_mutex_lock(&trava); snprintf(url, sizeof url, "%s", (char *)v); titulo[0] = 0; pthread_mutex_unlock(&trava); desenha_barra();
            }
            if (v) XFree(v);
            continue;
        }
        if (e.xany.window == iwin) { if (e.type == Expose && e.xexpose.count == 0) desenha_ime(); continue; }   /* toque no campo local: nada (o texto já está nele) */
        if (e.type == Expose && e.xexpose.count == 0) { if (e.xany.window == win) desenha_barra(); else if (e.xany.window == pwin) desenha_pagina(); else if (!sem_gl) gl_desenha(VW, VH, &mapa); }
        else if (e.type == ConfigureNotify && e.xany.window == win && (e.xconfigure.width != W || e.xconfigure.height != H)) {
            W = e.xconfigure.width; H = e.xconfigure.height; cairo_xlib_surface_set_size(sup, W, H); layout(); desenha_barra();
            if (!sem_gl && !modo_pagina) gl_desenha(VW, VH, &mapa);
            if (modo_pagina) desenha_pagina();
            ime_posiciona();
        } else if (e.type == VisibilityNotify) {
            pthread_mutex_lock(&trava); visivel = e.xvisibility.state != VisibilityFullyObscured; pthread_cond_signal(&cond_vis); int v = visivel; pthread_mutex_unlock(&trava);
            if (configurado && !sem_gl) cmd_ritmo(v ? 500 : 5000);   /* escondido: quase sem rede */
        } else if (e.type == KeyPress) {
            if (editando) { tecla_campo(&e.xkey); desenha_barra(); }
            else tecla_remota(&e.xkey);
        } else if (VID(e.xany.window) && e.type == ButtonPress && e.xbutton.button == 1) {
            int64_t ag = agora_us(); int x = e.xbutton.x, y = e.xbutton.y;
            inercia = 0;   /* dedo na tela para a rolagem (como no celular) */
            if (ag - t_solta < REPIQUE && (toque_pend || ultimo_arrasto)) {
                /* repique do touch no meio do gesto: continua o mesmo (sem clique extra, sem recomeçar) */
                toque_pend = 0; ux = x; uy = y;
                registra("toque: repique %lld ms", (long long)((ag - t_solta) / 1000));
            } else {
                toque_pend = 0;
                px = ux = x; py = uy = y; arrasta = 0; longo = 0; acc_x = acc_y = 0;
            }
            dedo = 1; nam = 0; am_t[0] = ag; am_x[0] = x; am_y[0] = y; nam = 1;
            if (editando == 1) { fecha_edicao(0); desenha_barra(); longo = 1; }   /* tocar no vídeo fecha a edição do endereço */
            else if (editando == 2) { fecha_edicao(1); desenha_barra(); }   /* campo da página: manda o que falta e o toque segue */
        } else if (VID(e.xany.window) && e.type == MotionNotify) {
            while (XCheckTypedWindowEvent(d, e.xany.window, MotionNotify, &e)) {}   /* só o último movimento */
            if (!dedo) continue;
            int x = e.xmotion.x, y = e.xmotion.y; int64_t ag = agora_us();
            if (!arrasta && (abs(x - px) > LIMIAR || abs(y - py) > LIMIAR)) arrasta = 1;
            if (arrasta && !longo) {
                if (modo_pagina) { pg_rola_por(uy - y); ux = x; uy = y; }   /* 0.7: rolagem local, sem rede */
                else { acc_y += uy - y; acc_x += ux - x; ux = x; uy = y;   /* dedo sobe = página desce */
                ROLA(acc_x, acc_y); }
            }
            if (nam == NAM) { memmove(am_t, am_t + 1, sizeof am_t[0] * (NAM - 1)); memmove(am_x, am_x + 1, sizeof am_x[0] * (NAM - 1)); memmove(am_y, am_y + 1, sizeof am_y[0] * (NAM - 1)); nam--; }
            am_t[nam] = ag; am_x[nam] = x; am_y[nam] = y; nam++;
        } else if (VID(e.xany.window) && e.type == ButtonPress && e.xbutton.button == 3) {   /* toque longo */
            int rx, ry;
            if (modo_pagina) { if (dedo && !arrasta) pg_longo(px, py); }
            else if (dedo && !arrasta && remoto(px, py, &rx, &ry)) cmd_poe("r %d %d", rx, ry);
            longo = 1; toque_pend = 0;
        } else if (VID(e.xany.window) && e.type == ButtonRelease && e.xbutton.button == 1) {
            int64_t ag = agora_us(); dedo = 0; t_solta = ag; ultimo_arrasto = arrasta;
            if (modo_pagina) publica_estado();   /* rolagem local: o teste lê a posição */
            if (arrasta && !longo) {
                int i = 0; while (i < nam - 1 && ag - am_t[i] > 100000) i++;   /* velocidade dos últimos ~100 ms */
                double dt = (am_t[nam - 1] - am_t[i]) / 1e6;
                if (dt > 0.01 && ag - am_t[nam - 1] < 80000) {
                    vx = (am_x[i] - am_x[nam - 1]) / dt; vy = (am_y[i] - am_y[nam - 1]) / dt;
                    if (op.inercia && (fabs(vy) > 250 || fabs(vx) > 250)) { inercia = 1; t_inercia = ag; }
                    vy = fmax(-4000, fmin(4000, vy)); vx = fmax(-4000, fmin(4000, vx));
                }
            } else if (!arrasta && !longo) { toque_pend = 1; toque_prazo = ag + REPIQUE; }
        } else if (e.xany.window == win && e.type == ButtonPress && e.xbutton.button == 3 && editando) {
            est_mt_abre(e.xbutton.x, e.xbutton.y, editando == 2 && campo_senha); desenha_barra(); alvo = -2;
        } else if (e.xany.window == win && e.type == ButtonPress && e.xbutton.button == 1) {
            alvo = zona_em(e.xbutton.x, e.xbutton.y); est_realca(cr, sup, e.xbutton.x, e.xbutton.y); xflush();
        } else if (e.xany.window == win && e.type == ButtonRelease && e.xbutton.button == 1) {
            int z = zona_em(e.xbutton.x, e.xbutton.y);
            if (menu_aberto && z == alvo && z > 0) {   /* ⋮: fecha o painel e faz a ação escolhida */
                menu_aberto = 0; mostra_area();
                if (z == 951) z = alvo = -1;
            }
            if (conf_aberta) {
                if (z == alvo) switch (z) {
                    case 950: conf_aberta = 0; mostra_area(); break;
                    case 960: op.teclado_auto = !op.teclado_auto; op_grava("tela_teclado_auto", op.teclado_auto); break;
                    case 961: op.campo_local = !op.campo_local; op_grava("tela_campo_local", op.campo_local); break;
                    case 962: op.inercia = !op.inercia; op_grava("tela_inercia", op.inercia); break;
                    case 963: op.estat = !op.estat; op_grava("tela_estat", op.estat); break;
                    case 964: op.restaura = !op.restaura; op_grava("tela_restaura", op.restaura); break;
                    case 966: op.pagina = !op.pagina; op_grava("tela_pagina", op.pagina); break;
                    case 965: op.computador = !op.computador; op_grava("tela_computador", op.computador);
                              cmd_poe(op.computador ? "A computador" : "A celular"); break;
                }
            }
            else if (est_mt.aberto) { if (alvo != -2) est_mt_toque(z, d, win, campo, sizeof campo); }
            else if (z == alvo) switch (z) {
                case 1: goto fim;
                case 2: if (leitura_on) { leitura_on = 0; pg_versao_pedida = -1; desenha_barra(); break; } cmd_poe("v"); break;
                case 3: cmd_poe("a"); break;
                case 4: cmd_poe("f"); leitura_on = 0; pg_versao_pedida = -1; break;
                case 19: leitura_on = 0; troca_modo(!modo_pagina, 0); break;
                case 23: abre_offline(); break;
                case 15: if (leitura_on) { leit_fonte /= 1.15; if (leit_fonte < 0.7) leit_fonte = 0.7; pg_pede_leitura(VW & ~1, EST_FONTE * leit_fonte); op_grava("tela_leitura_pct", (int)(leit_fonte * 100)); break; } cmd_poe("k ctrl+minus"); break;
                case 16: if (leitura_on) { leit_fonte *= 1.15; if (leit_fonte > 2.2) leit_fonte = 2.2; pg_pede_leitura(VW & ~1, EST_FONTE * leit_fonte); op_grava("tela_leitura_pct", (int)(leit_fonte * 100)); break; } cmd_poe("k ctrl+equal"); break;
                case 24: if (leitura_on) { leitura_on = 0; pg_versao_pedida = -1; }
                         else { if (!modo_pagina) troca_modo(1, 0); leitura_on = 1; pg_pede_leitura(VW & ~1, EST_FONTE * leit_fonte); registra("modo leitura: pedido"); }
                         desenha_barra(); break;
                case 10: abre_edicao(); break;
                case 11: {
                    pthread_mutex_lock(&trava); int no_campo = strcmp(foco_rem, "-") && foco_rem[0]; int senha = !strcmp(foco_rem, "senha"); pthread_mutex_unlock(&trava);
                    if (!teclado_remoto && op.campo_local && no_campo) abre_campo_remoto(senha);   /* campo da página em foco: campo local */
                    else { teclado_remoto = !teclado_remoto; teclado_auto = 0; teclado(teclado_remoto); }
                    break;
                }
                case 17: conf_aberta = 1; mostra_area(); ime_posiciona(); break;
                case 18: menu_aberto = 1; mostra_area(); ime_posiciona(); break;
                case 12: alterna_tela_cheia(); break;
                case 20: est_mt.tudo = 0; break;
                case 22: est_ver_senha = !est_ver_senha; break;
                case 21: fecha_edicao(1); break;
                case 9: fecha_edicao(0); break;
            }
            alvo = -1; desenha_barra(); ime_posiciona();
        }
    }
fim:
    if (editando || teclado_remoto) teclado(0);
    pthread_mutex_lock(&trava); saindo = 1; pthread_cond_signal(&cond_vis); pthread_mutex_unlock(&trava);
    /* a thread do fluxo pode estar presa num read (até 5 s de SO_RCVTIMEO): o processo sai sem esperar por ela */
    audio_para();
    if (configurado && !sem_gl) cmd_para();
    gl_fecha();
    memset(srv.token, 0, sizeof srv.token);
    (void)tf;
    return 0;
}
