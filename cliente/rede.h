/* rede.h — HTTP mínimo do Brisa Tela: fluxo BTL1 (GET) e canal de comandos (POST mantido). Ver rede.c. */
#ifndef TELA_REDE_H
#define TELA_REDE_H
#include <stddef.h>
#include <stdint.h>

typedef struct { char host[128]; int porta; char pref[160]; char token[128]; } Servidor;
typedef struct { char tipo; int flags; uint32_t n; int64_t ts_us; } Cabec;   /* cabeçalho BTL1 (16 bytes) */

int  rede_le_url(const char *url, Servidor *s);      /* "http://host[:porta]/prefixo" → 0 = ok */
int  fluxo_abre(const Servidor *s, int w, int h);    /* fd do fluxo (tela remota w x h; 0 = a do servidor); -1 sem conexão, -2 token recusado */
int  fluxo_le(int fd, Cabec *c, uint8_t **buf, size_t *cap);   /* lê um pacote inteiro; 0 = ok */

/* canal de comandos: thread própria; resp() é chamada nela, uma vez por linha de resposta */
void cmd_inicia(const Servidor *s, void (*resp)(const char *linha));
void cmd_poe(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   /* enfileira uma linha (sem \n) */
void cmd_para(void);
void cmd_ritmo(int ms);                               /* intervalo do pedido de estado ("i"): 500 ms visível, 5 s escondido */
int  http_get(const Servidor *s, const char *caminho, uint8_t **buf, size_t *n, int prazo_s);   /* código HTTP, -1 = sem conexão */
int  http_baixa(const Servidor *s, const char *caminho, const char *arq, int prazo_s, volatile long *feito, long *total);   /* direto para arquivo */
int64_t agora_us(void);
void registra(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   /* /tmp/tela.log (diagnóstico) */
#endif
