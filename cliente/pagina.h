/* pagina.h — modo página (R4 do docs/24, 0.7): a página inteira chega como pedaços PNG (1024 px de altura, paleta) +
 * mapa de links/campos/botões; o tablet rola localmente. Uma thread busca (HTTP) e decodifica (PNG → cairo); a principal
 * só pega o que ficou pronto (pg_pega_*) e desenha. Ver pagina.c. */
#ifndef TELA_PAGINA_H
#define TELA_PAGINA_H
#include <cairo/cairo.h>
#include <stdint.h>
#include "rede.h"

typedef struct { char tipo; int x, y, w, h, multi; char *href; } PgItem;   /* tipo: a link, c campo, s senha, b botão */
typedef struct Pagina {
    int id, versao, w, h, h_total, lad, n, sy, ms_servidor;
    char url[600], titulo[160];
    PgItem *it; int nit;
    int64_t t_pedido;                 /* quando o tablet pediu (medição: 1ª página) */
    int leitura;                      /* R2: artigo do modo leitura (pedaços desenhados AQUI, sem servidor; sem itens) */
} Pagina;

void pg_inicia(const Servidor *s, void (*acorda)(void));
void pg_pede(int w, int h);                               /* mapa novo (descarta os pedaços pendentes) */
void pg_quer(int id, int k);                              /* pedaço k da página id (o último pedido vai primeiro) */
Pagina *pg_pega_mapa(int *erro);                          /* mapa novo pronto (o chamador libera com pg_libera) */
int  pg_pega_ladrilho(int *id, int *k, cairo_surface_t **img, long *bytes);   /* 1 = um pedaço decodificado */
int  pg_ocupado(void);                                    /* há pedido em andamento? */
void pg_libera(Pagina *p);
void pg_leitura_resumo(char *ini, size_t ni, char *fim, size_t nf, int *nimg);   /* testes: começo/fim do texto do artigo */
void pg_pede_leitura(int w, double fonte);                /* R2 (0.8): artigo da página atual (Readability no servidor),
                                                             diagramado no tablet; chega como um Pagina com leitura=1 */
const PgItem *pg_item_em(const Pagina *p, int x, int y);   /* menor item que contém o ponto (com folga de 6 px) */
#endif
