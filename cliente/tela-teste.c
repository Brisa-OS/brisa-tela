/*
 * tela-teste — teste automático do Brisa Navegador / Tela Remota (23/12/2026; DIRETRIZ BÁSICA de 20/12).
 * No tablet, por SSH, sem ninguém tocar:   DISPLAY=:0 tela-teste [r1]       (no PC: Xvfb + matchbox, TOQUE=xtest)
 * Usa o servidor de /mnt/sd/tela.conf (TELA_CONF troca) e as páginas de teste que o próprio servidor serve na porta
 * interna do contêiner (http://127.0.0.1:8096/teste/…, só o Firefox de lá alcança).
 * Fases: r1 = campo local por cima do campo da página (R1 do docs/24); r4 = modo página (R4); r2 = modo leitura;
 * r3 = despacho (YouTube/documento → app do tablet), instância única com endereço e "sem servidor". Padrão: todas.
 * Relatório: /tmp/tela-teste.txt e capturas em /tmp/tela-teste/. Variáveis: TELA_BIN (app), TELA_CPU_MAX (% em repouso).
 */
#pragma GCC diagnostic ignored "-Wunused-function"
#include "teste-toque.h"
#include "estacao.h"

#define PAG "http://127.0.0.1:8096/teste/"
static char BIN[300];
static pid_t app;

static int toca(int id) { int x, y; tt_est_le(); if (!tt_zona(id, &x, &y)) return 0; tt_toque(x, y); return 1; }
/* ponto (rx, ry) da tela REMOTA → tela do tablet, pelo mapa que o app publica (já com a barra e a origem) */
static int remoto_local(int rx, int ry, int *x, int *y) {
    double ox, oy, dw, dh; int qw, qh, gx = 0, gy = 0;
    if (sscanf(tt_est("mapa"), "%lf %lf %lf %lf %d %d", &ox, &oy, &dw, &dh, &qw, &qh) != 6 || qw <= 0 || qh <= 0) return 0;
    sscanf(tt_est("origem"), "%d %d", &gx, &gy);
    *x = gx + (int)(ox + rx * dw / qw); *y = gy + (int)(oy + ry * dh / qh); return 1;
}
static int toca_remoto(int rx, int ry) { int x, y; tt_est_le(); if (!remoto_local(rx, ry, &x, &y)) return 0; tt_toque(x, y); return 1; }
static int espera_pref(const char *k, const char *pref, int ms) {   /* valor começa com pref */
    double fim = tt_agora() + ms / 1000.0;
    do { tt_est_le_bruto(); if (!strncmp(tt_est(k), pref, strlen(pref))) { tt_est_le(); return 1; } tt_ms(100); } while (tt_agora() < fim);
    tt_est_le(); return 0;
}
static int espera_contem(const char *k, const char *sub, int ms) {
    double fim = tt_agora() + ms / 1000.0;
    do { tt_est_le_bruto(); if (strstr(tt_est(k), sub)) { tt_est_le(); return 1; } tt_ms(100); } while (tt_agora() < fim);
    tt_est_le(); return 0;
}
static int alvos_pequenos(char *det, size_t n) {
    int ruins = 0; det[0] = 0; int gx = 0, gy = 0; sscanf(tt_est("origem"), "%d %d", &gx, &gy);
    for (const char *l = tt_est_buf; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
        int id; double cx, cy, w, h;
        if (sscanf(l, "z %d %lf %lf %lf %lf", &id, &cx, &cy, &w, &h) != 5) continue;
        cx += gx; cy += gy;
        int fora = cx - w / 2 < -2 || cy - h / 2 < -2 || cx + w / 2 > tt_W + 2 || cy + h / 2 > tt_H + 2;
        if (w < 44 || h < 44 || fora) { ruins++; size_t k = strlen(det); snprintf(det + k, n - k, " z%d(%.0fx%.0f%s)", id, w, h, fora ? " fora" : ""); }
    }
    return ruins;
}
#define YT_TESTE "/tmp/tela-teste-yt.conf"
static const char *conf_tela = NULL;   /* NULL = TELA_CONF / /mnt/sd/tela.conf */
static pid_t abre(const char *url, const char *modo) {
    static char e1[400], e2[400], e3[64], e4[64] = "TELA_DESPACHO_SECO=1", e5[200];   /* despacho "seco": só registra */
    snprintf(e1, sizeof e1, "TELA_ESTADO=%s", tt_estado);
    snprintf(e2, sizeof e2, "TELA_CONF=%s", conf_tela ? conf_tela : getenv("TELA_CONF") ? getenv("TELA_CONF") : "/mnt/sd/tela.conf");
    snprintf(e3, sizeof e3, "TELA_MODO_INICIAL=%s", modo);
    snprintf(e5, sizeof e5, "YT_CONF=%s", YT_TESTE);
    char *env[] = {e1, e2, e3, e4, e5, NULL}; char *argv[] = {BIN, (char *)url, NULL};
    unlink(tt_estado);
    pid_t p = tt_lanca(argv, env); tt_app = p; tt_classe = "tela";
    double fim = tt_agora() + 10; do { tt_ms(150); tt_est_le_bruto(); } while (!tt_est("tela")[0] && tt_agora() < fim);
    return p;
}
static void tecla(KeySym ks, int n) { for (int i = 0; i < n; i++) { tt_tecla_ks(ks, 0); tt_ms(120); } }

/* foca o campo da página (toque) e abre o campo local pelo ⌨ */
static int abre_campo(int rx, int ry, const char *tipo) {
    toca_remoto(rx, ry);
    if (!tt_espera("foco", tipo, 4000)) return 0;
    tt_ms(300); toca(11);
    return tt_espera("editando", "2", 4000);
}
static void fase_r1(void) {
    char det[400];
    app = abre(PAG "form.html", "vivo");
    int ok = tt_espera("conectado", "1", 20000) && espera_pref("titulo", "nome=", 15000);
    tt_passo("R1-1", "conecta e abre a página do formulário pelo argumento (tela URL)", ok, "conectado=%s titulo=«%s»", tt_est("conectado"), tt_est("titulo"));
    tt_ms(1500); tt_est_le(); tt_png("form");
    int r = alvos_pequenos(det, sizeof det);
    tt_passo("R1-2", "alvos da barra ≥ 44 px e dentro da tela", r == 0, "%s", det);
    /* campo de uma linha com texto */
    ok = abre_campo(120, 80, "texto");
    tt_passo("R1-3", "tocar no campo + ⌨ abre o campo local com o texto que já existe", ok && !strcmp(tt_est("campo"), "valor inicial"),
             "editando=%s campo=«%s» foco=%s", tt_est("editando"), tt_est("campo"), tt_est("foco"));
    { int ix, iy, iw, ih, fx, fy, fx2, fy2, gx = 0, gy = 0; sscanf(tt_est("origem"), "%d %d", &gx, &gy);
      int tem = sscanf(tt_est("ime_rect"), "%d %d %d %d", &ix, &iy, &iw, &ih) == 4 && remoto_local(20, 60, &fx, &fy) && remoto_local(320, 100, &fx2, &fy2);
      int cy = (fy + fy2) / 2 - gy, icy = iy + ih / 2;
      tt_passo("R1-4", "campo local POR CIMA do campo da página (mesma posição, ≥ 44 px de altura)",
               tem && abs(ix - (fx - gx)) <= 8 && abs(icy - cy) <= 10 && ih >= 44 && iw >= fx2 - fx - 4,
               "local=%s página=%d,%d–%d,%d", tt_est("ime_rect"), fx - gx, fy - gy, fx2 - gx, fy2 - gy); }
    tt_png("campo-local");
    tt_digita(" mundo"); tt_ms(200);
    ok = espera_contem("rem_valor", "mundo", 4000);
    tt_passo("R1-5", "o texto chega à página a cada palavra/pausa (sem Enter)", ok && tt_est_int("editando") == 2 && tt_est_int("ime_envios") >= 1,
             "rem_valor=«%s» envios=%s", tt_est("rem_valor"), tt_est("ime_envios"));
    tt_digita(" ação"); ok = espera_contem("rem_valor", "ação", 4000);
    tt_passo("R1-6", "acentos chegam certos", ok, "rem_valor=«%s»", tt_est("rem_valor"));
    tecla(XK_BackSpace, 5); ok = espera_pref("campo", "valor inicial mundo", 3000) && tt_espera("campo", "valor inicial mundo", 3000);
    tt_ms(800); tt_est_le();
    tt_passo("R1-7", "apagar (⌫) também vai para a página", ok && !strcmp(tt_est("rem_valor"), "valor inicial mundo"), "campo=«%s» rem=«%s»", tt_est("campo"), tt_est("rem_valor"));
    tt_digita("\n");
    ok = espera_pref("titulo", "enviado:", 8000);
    tt_passo("R1-8", "Enter envia o formulário com o texto do campo local", ok && !strcmp(tt_est("titulo"), "enviado:valor inicial mundo") && tt_est_int("editando") == 0,
             "titulo=«%s» editando=%s", tt_est("titulo"), tt_est("editando"));
    tt_png("enviado");
    /* senha */
    toca(2); ok = espera_pref("titulo", "nome=", 8000); tt_ms(1200);
    ok = ok && abre_campo(120, 150, "senha");
    tt_passo("R1-9", "campo de senha: campo local mascarado e sem o valor vindo da página", ok && tt_est_int("campo_senha") == 1 && !tt_est("rem_valor")[0],
             "editando=%s senha=%s", tt_est("editando"), tt_est("campo_senha"));
    tt_digita("segredo"); tt_ms(300); tt_png("senha");
    tt_digita("\n");
    ok = espera_pref("titulo", "senha-enviada=", 6000);
    tt_passo("R1-10", "a senha chega inteira (Enter) e não aparece no estado nem no log", ok && !strcmp(tt_est("titulo"), "senha-enviada=7")
             && !strstr(tt_le_arq("/tmp/tela.log") ?: "", "segredo"), "titulo=«%s»", tt_est("titulo"));
    /* várias linhas */
    toca(4); espera_pref("titulo", "nome=", 8000); tt_ms(1500);
    ok = abre_campo(120, 240, "texto");
    tt_passo("R1-11", "campo de várias linhas abre com a altura de várias linhas", ok && tt_est_int("ime_multi") == 1 && !strcmp(tt_est("campo"), "linha um"),
             "multi=%s campo=«%s» rect=%s", tt_est("ime_multi"), tt_est("campo"), tt_est("ime_rect"));
    tt_digita("\nlinha dois"); tt_ms(300);
    ok = espera_contem("titulo", "linhas=2", 5000);
    tt_passo("R1-12", "Enter num campo de várias linhas = nova linha (e o texto vai para a página)", ok && tt_est_int("editando") == 2, "titulo=«%s»", tt_est("titulo"));
    tt_png("varias-linhas");
    toca(21); ok = tt_espera("editando", "0", 3000);
    tt_passo("R1-13", "Pronto fecha o campo local", ok, "editando=%s", tt_est("editando"));
    /* cancelar devolve o original */
    tt_ms(800); ok = abre_campo(120, 340, "texto");
    tt_digita("xyz"); espera_contem("titulo", "busca=xyz", 4000);
    int foi = strstr(tt_est("titulo"), "busca=xyz") != NULL;
    toca(9); tt_espera("editando", "0", 3000); tt_ms(1500); tt_est_le();
    tt_passo("R1-14", "Cancelar devolve o texto original do campo da página", ok && foi && strstr(tt_est("titulo"), "busca=") && !strstr(tt_est("titulo"), "busca=xyz"),
             "chegou=%d titulo=«%s»", foi, tt_est("titulo"));
    /* menu ⋮ */
    toca(18); ok = tt_espera("tela", "menu", 3000); tt_png("menu");
    r = alvos_pequenos(det, sizeof det);
    toca(951); ok = ok && tt_espera("tela", "principal", 3000);
    tt_passo("R1-15", "⋮ abre e fecha as outras opções (alvos ≥ 44 px)", ok && r == 0, "%s", det);
    /* custo em repouso (modo ao vivo: o vídeo da página parada ainda chega a 15 q/s) */
    tt_ms(2000); long c0 = tt_cpu_ticks(app); double t0 = tt_agora(); tt_ms(10000);
    double pct = (tt_cpu_ticks(app) - c0) * 100.0 / sysconf(_SC_CLK_TCK) / (tt_agora() - t0);
    double max = getenv("TELA_CPU_MAX") ? atof(getenv("TELA_CPU_MAX")) : 55;   /* ao vivo = vídeo decodificado (17/12: 43% com VPU a 24 q/s); o modo página é o leve */
    tt_passo("R1-16", "CPU parado (ao vivo)", pct <= max, "%.1f%% (máx %.0f%%), RSS %ld KB", pct, max, tt_rss_kb(app));
    toca(1);
    double fim = tt_agora() + 6; while (tt_vivo(app) && tt_agora() < fim) tt_ms(100);
    tt_passo("R1-17", "✕ fecha o app", !tt_vivo(app), "");
    if (tt_vivo(app)) tt_encerra(app);
}

/* ---------------- R4: modo página ---------------- */
static int pg_local(int X, int Y, int *x, int *y) {   /* ponto da PÁGINA → tela (com a rolagem local) */
    int ax, ay, aw, ah, gx = 0, gy = 0; double s = atof(tt_est("pg_escala")), py = atof(tt_est("pg_y"));
    if (sscanf(tt_est("area"), "%d %d %d %d", &ax, &ay, &aw, &ah) != 4 || s <= 0) return 0;
    sscanf(tt_est("origem"), "%d %d", &gx, &gy);
    *x = gx + ax + (int)(X * s); *y = gy + ay + (int)((Y - py) * s);
    return *y >= gy + ay + 10 && *y <= gy + ay + ah - 10;
}
static void rola_local(int dy) {   /* arrasta devagar (sem inércia): dy > 0 = a página desce */
    int ax, ay, aw, ah, gx = 0, gy = 0; sscanf(tt_est("area"), "%d %d %d %d", &ax, &ay, &aw, &ah); sscanf(tt_est("origem"), "%d %d", &gx, &gy);
    int cx = gx + aw * 3 / 4, y0 = gy + ay + ah / 2 + (dy > 0 ? dy / 2 : dy / 2);
    tt_arrasta(cx, y0, cx, y0 - dy, 900); tt_est_le();
}
static int rola_ate(int Y) {   /* deixa o ponto Y da página no meio da área */
    for (int i = 0; i < 25; i++) {
        tt_est_le(); int ax, ay, aw, ah; sscanf(tt_est("area"), "%d %d %d %d", &ax, &ay, &aw, &ah);
        double s = atof(tt_est("pg_escala")); if (s <= 0) return 0;
        double dif = (Y - atof(tt_est("pg_y"))) * s - ah / 2.0;
        if (fabs(dif) < ah / 4.0) return 1;
        int passo = (int)dif; int lim = ah / 2 - 20; if (passo > lim) passo = lim; if (passo < -lim) passo = -lim;
        rola_local(passo);
    }
    return 0;
}
static int toca_pagina(int X, int Y) { int x, y; if (!rola_ate(Y)) return 0; tt_est_le(); if (!pg_local(X, Y, &x, &y)) return 0; tt_toque(x, y); return 1; }
static int espera_pg_novo(int id_velho, int ms) {   /* mapa novo e o 1º pedaço na tela */
    double fim = tt_agora() + ms / 1000.0;
    do { tt_est_le_bruto(); if (tt_est_int("pg_id") > id_velho && tt_est_int("pg_ok") >= 1) { tt_est_le(); return 1; } tt_ms(100); } while (tt_agora() < fim);
    tt_est_le(); return 0;
}
static void fase_r4(void) {
    char det[400];
    app = abre(PAG "longa.html", "pagina");
    int ok = espera_pref("titulo", "Pagina longa", 20000) && espera_pg_novo(0, 15000);
    tt_ms(800); tt_est_le();
    tt_passo("R4-1", "abre no modo página: mapa + 1º pedaço da página inteira", ok && !strcmp(tt_est("modo"), "pagina") && tt_est_int("pg_h") >= 3900,
             "modo=%s id=%s h=%s pedaços=%s itens=%s", tt_est("modo"), tt_est("pg_id"), tt_est("pg_h"), tt_est("pg_n"), tt_est("pg_itens"));
    tt_passo("R4-2", "tempo até a 1ª tela", ok && tt_est_int("pg_ms_primeiro") > 0 && tt_est_int("pg_ms_primeiro") < 8000,
             "mapa %s ms, 1ª tela %s ms", tt_est("pg_ms_mapa"), tt_est("pg_ms_primeiro"));
    tt_png("pagina");
    int r = alvos_pequenos(det, sizeof det);
    tt_passo("R4-3", "alvos da barra ≥ 44 px (com o botão do modo)", r == 0, "%s", det);
    /* repouso: nada de vídeo nem rede */
    tt_ms(1500); long c0 = tt_cpu_ticks(app); double t0 = tt_agora(); tt_ms(10000);
    double pct = (tt_cpu_ticks(app) - c0) * 100.0 / sysconf(_SC_CLK_TCK) / (tt_agora() - t0);
    double max = getenv("TELA_CPU_PAG_MAX") ? atof(getenv("TELA_CPU_PAG_MAX")) : 3;
    tt_passo("R4-4", "CPU parado no modo página", pct <= max, "%.1f%% (máx %.0f%%), RSS %ld KB", pct, max, tt_rss_kb(app));
    /* rolar é local */
    tt_est_le(); int id0 = tt_est_int("pg_id"); double y0 = atof(tt_est("pg_y"));
    c0 = tt_cpu_ticks(app); t0 = tt_agora();
    rola_local(200); tt_ms(300); tt_est_le();
    double y1 = atof(tt_est("pg_y")), dy = (y1 - y0) * atof(tt_est("pg_escala"));
    double pr = (tt_cpu_ticks(app) - c0) * 100.0 / sysconf(_SC_CLK_TCK) / (tt_agora() - t0);
    tt_passo("R4-5", "arrastar rola a página no tablet (sem pedir nada ao servidor)", fabs(dy - 200) <= 40 && tt_est_int("pg_id") == id0,
             "andou %.0f px (esperado 200), id %d→%s, CPU rolando %.0f%%", dy, id0, tt_est("pg_id"), pr);
    ok = rola_ate(3500); tt_ms(1500); tt_est_le();
    tt_passo("R4-6", "rola até o fim e os pedaços de baixo chegam", ok && tt_est_int("pg_ok") >= 1 && !tt_est_int("pg_erro"), "pg_y=%s ok=%s", tt_est("pg_y"), tt_est("pg_ok"));
    tt_png("fim-da-pagina");
    /* link: clique de verdade no servidor */
    id0 = tt_est_int("pg_id");
    ok = toca_pagina(170, 3522) && espera_pref("titulo", "enviado:fim", 10000) && espera_pg_novo(id0, 10000);
    tt_passo("R4-7", "tocar num link abre a página nova (e ela chega no modo página)", ok, "titulo=«%s» id=%s", tt_est("titulo"), tt_est("pg_id"));
    toca(2); ok = espera_pref("titulo", "Pagina longa", 10000); tt_ms(1500); tt_est_le();
    tt_passo("R4-8", "◀ volta", ok, "titulo=«%s»", tt_est("titulo"));
    /* botão que muda o documento: página refeita sozinha */
    if (atof(tt_est("pg_y")) > 50) rola_ate(200);
    id0 = tt_est_int("pg_id");
    ok = toca_pagina(170, 182) && espera_pref("titulo", "clicado 1", 8000) && espera_pg_novo(id0, 8000);
    tt_passo("R4-9", "tocar num botão que muda a página: a página é refeita sozinha", ok, "titulo=«%s» id %d→%s", tt_est("titulo"), id0, tt_est("pg_id"));
    tt_png("clicado");
    /* campo: abre o campo local já com o texto */
    ok = toca_pagina(170, 260) && tt_espera("editando", "2", 3000);
    int cheio = ok && espera_pref("campo", "texto da longa", 4000);
    { int ix, iy, iw, ih, fx, fy; tt_est_le(); int tem = sscanf(tt_est("ime_rect"), "%d %d %d %d", &ix, &iy, &iw, &ih) == 4 && pg_local(20, 240, &fx, &fy);
      int gx = 0, gy = 0; sscanf(tt_est("origem"), "%d %d", &gx, &gy);
      tt_passo("R4-10", "tocar num campo abre o campo local por cima dele, com o texto da página", ok && cheio && tem && abs(ix - (fx - gx)) <= 8 && abs(iy - (fy - gy)) <= 12,
               "campo=«%s» local=%s página=%d,%d", tt_est("campo"), tt_est("ime_rect"), fx - gx, fy - gy); }
    tt_png("campo-pagina");
    tt_digita(" ok"); ok = espera_contem("rem_valor", "texto da longa ok", 5000);
    toca(21); tt_espera("editando", "0", 3000);
    tt_passo("R4-11", "o texto digitado chega ao campo da página", ok, "rem_valor=«%s»", tt_est("rem_valor"));
    /* ao vivo e volta */
    toca(19); ok = tt_espera("modo", "vivo", 3000) && tt_espera("conectado", "1", 15000);
    tt_ms(1500); tt_png("ao-vivo");
    tt_passo("R4-12", "botão do modo: ao vivo (vídeo da página) liga", ok, "modo=%s conectado=%s", tt_est("modo"), tt_est("conectado"));
    tt_est_le(); id0 = tt_est_int("pg_id");
    toca(19); ok = tt_espera("modo", "pagina", 3000) && espera_pg_novo(id0, 10000);
    tt_passo("R4-13", "e volta ao modo página (página refeita)", ok, "modo=%s id=%s", tt_est("modo"), tt_est("pg_id"));
    tt_est_le();
    tt_passo("R4-14", "peso da página de teste (KB dos pedaços na tela)", tt_est_int("pg_kb") < 200, "%s KB", tt_est("pg_kb"));
    toca(1);
    double fim = tt_agora() + 6; while (tt_vivo(app) && tt_agora() < fim) tt_ms(100);
    tt_passo("R4-15", "✕ fecha o app", !tt_vivo(app), "");
    if (tt_vivo(app)) tt_encerra(app);
}

/* ---------------- R2: modo leitura ---------------- */
static void fecha_app(const char *id) {
    toca(1); double fim = tt_agora() + 6; while (tt_vivo(app) && tt_agora() < fim) tt_ms(100);
    tt_passo(id, "✕ fecha o app", !tt_vivo(app), "");
    if (tt_vivo(app)) tt_encerra(app);
}
static void fase_r2(void) {
    app = abre(PAG "artigo.html", "pagina");
    int ok = espera_pref("titulo", "Artigo de teste", 20000) && espera_pg_novo(0, 15000);
    tt_est_le(); int id0 = tt_est_int("pg_id");
    toca(18); tt_ms(500); ok = ok && toca(24);
    int lt = tt_espera("leitura", "1", 3000);
    double fim = tt_agora() + 20; int pronto = 0;
    do { tt_est_le_bruto(); pronto = tt_est_int("pg_leitura") == 1 && tt_est_int("pg_ok") >= 1 && tt_est_int("pg_id") != id0; if (!pronto) tt_ms(150); } while (!pronto && tt_agora() < fim);
    tt_ms(500); tt_est_le();
    tt_passo("R2-1", "⋮ → Modo leitura: o artigo chega diagramado no tablet", ok && lt && pronto, "leitura=%s pg_leitura=%s altura=%s px, %s pedaços",
             tt_est("leitura"), tt_est("pg_leitura"), tt_est("pg_h"), tt_est("pg_n"));
    tt_passo("R2-2", "tempo até o artigo na tela", pronto && tt_est_int("pg_ms_primeiro") > 0 && tt_est_int("pg_ms_primeiro") < 10000, "%s ms", tt_est("pg_ms_primeiro"));
    const char *t = tt_est("leit_txt");
    tt_passo("R2-3", "só o artigo: título e texto, sem menu, propaganda e rodapé", (!strncmp(t, "Brisa lança o modo leitura", 26) || !strncmp(t, "Artigo de teste", 15)) && !strstr(t, "LIXO") && strstr(t, "O modo leitura"),
             "começo «%.90s»", t);
    tt_passo("R2-4", "o artigo vai até o fim e traz a imagem (reduzida pelo servidor)", strstr(tt_est("leit_fim"), "FIM-DO-ARTIGO") && tt_est_int("leit_img") >= 1,
             "fim «%s», imagens %s", tt_est("leit_fim"), tt_est("leit_img"));
    tt_png("leitura");
    int alvo = alvos_pequenos((char[400]){0}, 400);
    tt_passo("R2-5", "alvos da barra ≥ 44 px no modo leitura", alvo == 0, "%d pequenos", alvo);
    tt_est_le(); id0 = tt_est_int("pg_id"); double y0 = atof(tt_est("pg_y"));
    rola_local(250); tt_ms(300); tt_est_le();
    tt_passo("R2-6", "rolar o artigo é local", fabs((atof(tt_est("pg_y")) - y0) * atof(tt_est("pg_escala")) - 250) <= 40 && tt_est_int("pg_id") == id0,
             "andou %.0f px", (atof(tt_est("pg_y")) - y0) * atof(tt_est("pg_escala")));
    tt_ms(1500); long c0 = tt_cpu_ticks(app); double t0 = tt_agora(); tt_ms(8000);
    double pct = (tt_cpu_ticks(app) - c0) * 100.0 / sysconf(_SC_CLK_TCK) / (tt_agora() - t0);
    double max = getenv("TELA_CPU_PAG_MAX") ? atof(getenv("TELA_CPU_PAG_MAX")) : 3;
    tt_passo("R2-7", "CPU parado lendo", pct <= max, "%.1f%% (máx %.0f%%)", pct, max);
    int h0 = tt_est_int("pg_h");
    toca(18); tt_ms(500); toca(16);
    fim = tt_agora() + 15; int maior = 0;
    do { tt_est_le_bruto(); maior = tt_est_int("pg_leitura") && tt_est_int("pg_h") > h0 * 1.08; if (!maior) tt_ms(150); } while (!maior && tt_agora() < fim);
    tt_est_le();
    tt_passo("R2-8", "Texto maior no modo leitura: letra maior (artigo mais alto)", maior, "altura %d → %s px", h0, tt_est("pg_h"));
    tt_png("leitura-maior");
    toca(18); tt_ms(500); toca(15); tt_ms(1500);   /* volta o tamanho (fica gravado) */
    toca(2);
    fim = tt_agora() + 15; int saiu = 0;
    do { tt_est_le_bruto(); saiu = tt_est_int("leitura") == 0 && tt_est_int("pg_leitura") == 0 && tt_est_int("pg_ok") >= 1; if (!saiu) tt_ms(150); } while (!saiu && tt_agora() < fim);
    tt_est_le();
    tt_passo("R2-9", "◀ sai do modo leitura e a página volta (sem trocar de endereço)", saiu && !strncmp(tt_est("titulo"), "Artigo de teste", 15), "titulo=«%s»", tt_est("titulo"));
    fecha_app("R2-10");
}

/* ---------------- R3: despacho (vídeo/documento no app certo) + navegador padrão ---------------- */
static int espera_despacho(const char *sub, int ms) { return espera_contem("despacho", sub, ms); }
static void fase_r3(void) {
    FILE *f = fopen(YT_TESTE, "w"); if (f) { fputs("servidor=http://127.0.0.1:9/\ntoken=teste-falso\n", f); fclose(f); }
    app = abre(PAG "longa.html", "pagina");
    int ok = espera_pref("titulo", "Pagina longa", 20000) && espera_pg_novo(0, 15000);
    tt_ms(500);
    ok = ok && toca_pagina(170, 502) && espera_despacho("yt dQw4w9WgXcQ", 4000);
    tt_ms(1500); tt_est_le();
    tt_passo("R3-1", "link do YouTube vai para o Vídeos (Brisa YT), o navegador fica na página", ok && !strncmp(tt_est("titulo"), "Pagina longa", 12),
             "despacho=«%s» titulo=«%s»", tt_est("despacho"), tt_est("titulo"));
    unlink("/tmp/Downloads/documento.txt");
    ok = toca_pagina(170, 422) && espera_despacho("doc ok", 15000);
    char txt[200] = ""; f = fopen("/tmp/Downloads/documento.txt", "r"); if (!f) f = fopen("/mnt/cartao/Downloads/documento.txt", "r");
    if (f) { if (!fgets(txt, sizeof txt, f)) txt[0] = 0; fclose(f); }
    tt_passo("R3-2", "link de documento: baixado pelo servidor e aberto no app local (abrir)", ok && strstr(txt, "despacho (R3)"),
             "despacho=«%s» conteúdo «%.40s»", tt_est("despacho"), txt);
    /* outra instância com endereço: vai para a janela aberta (instância única) */
    char *a1[] = {BIN, "https://www.youtube.com/shorts/abcdefghij2", NULL};
    static char e1[400], e2[400]; snprintf(e1, sizeof e1, "TELA_CONF=%s", getenv("TELA_CONF") ? getenv("TELA_CONF") : "/mnt/sd/tela.conf");
    snprintf(e2, sizeof e2, "YT_CONF=%s", YT_TESTE);
    char *env[] = {e1, e2, "TELA_DESPACHO_SECO=1", NULL};
    pid_t p2 = tt_lanca(a1, env); double fim = tt_agora() + 5; while (tt_vivo(p2) && tt_agora() < fim) tt_ms(100);
    int saiu = !tt_vivo(p2); if (!saiu) tt_encerra(p2);
    ok = espera_despacho("yt abcdefghij2", 5000);
    tt_passo("R3-3", "abre-link com vídeo e o app já aberto: a 2ª cópia sai e a aberta despacha", saiu && ok, "2ª saiu=%d despacho=«%s»", saiu, tt_est("despacho"));
    char *a2[] = {BIN, PAG "ok.html?nome=encaminhado", NULL};
    p2 = tt_lanca(a2, env); fim = tt_agora() + 5; while (tt_vivo(p2) && tt_agora() < fim) tt_ms(100);
    saiu = !tt_vivo(p2); if (!saiu) tt_encerra(p2);
    ok = espera_pref("titulo", "enviado:encaminhado", 12000);
    tt_passo("R3-4", "abre-link com página e o app já aberto: a janela aberta navega", saiu && ok, "titulo=«%s»", tt_est("titulo"));
    fecha_app("R3-5");
    /* sem servidor: avisa e oferece outro navegador */
    f = fopen("/tmp/tela-teste-morto.conf", "w"); if (f) { fputs("servidor=http://127.0.0.1:9/tela\ntoken=x\n", f); fclose(f); }
    conf_tela = "/tmp/tela-teste-morto.conf";
    app = abre(PAG "longa.html", "pagina"); conf_tela = NULL;
    ok = tt_espera("sem_servidor", "1", 15000);
    tt_png("sem-servidor");
    double ox, oy, ow, oh; int gx = 0, gy = 0; sscanf(tt_est("origem"), "%d %d", &gx, &gy);
    int tem = sscanf(tt_est("off_rect"), "%lf %lf %lf %lf", &ox, &oy, &ow, &oh) == 4 && ow >= 44 && oh >= 44;
    tt_passo("R3-6", "sem servidor: aviso + botão \"Abrir em outro navegador\" (≥ 44 px)", ok && tem, "off_rect=%s", tt_est("off_rect"));
    if (tem) tt_toque(gx + (int)(ox + ow / 2), gy + (int)(oy + oh / 2));
    ok = tem && espera_despacho("offline", 4000);
    tt_passo("R3-7", "o botão chama o navegador que funciona sem servidor (navegador --offline)", ok, "despacho=«%s»", tt_est("despacho"));
    fecha_app("R3-8");
    unlink("/tmp/tela-teste-morto.conf"); unlink(YT_TESTE);
}

int main(int argc, char **argv) {
    snprintf(BIN, sizeof BIN, "%s", getenv("TELA_BIN") ? getenv("TELA_BIN") : "tela");
    if (!tt_inicia("tela")) return 1;
    const char *f = argc > 1 ? argv[1] : "r1,r4,r2,r3";
    if (strstr(f, "r1")) fase_r1();
    if (strstr(f, "r4")) fase_r4();
    if (strstr(f, "r2")) fase_r2();
    if (strstr(f, "r3")) fase_r3();
    return tt_resumo();
}
