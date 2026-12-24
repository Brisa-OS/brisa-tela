/* despacho.h — R3 do docs/24 (0.8, 23/12/2026): o Navegador Brisa manda cada coisa para o app certo do tablet:
 *   YouTube → Vídeos pelo Brisa YT; vídeo direto (mp4/webm/...) → Vídeos pelo servidor da Tela (/video, H.264 leve);
 *   documento (PDF/EPUB/CBZ/TXT...) → baixado pelo servidor (/baixa) e aberto no app local (abrir → Livros, MuPDF, Editor).
 * Aqui só a parte pura (classificar endereço, codificar), testável no PC; quem abre é o tela.c. */
#ifndef TELA_DESPACHO_H
#define TELA_DESPACHO_H
#include <stddef.h>
enum { D_NADA = 0, D_YT, D_VIDEO, D_DOC };
int  desp_tipo(const char *url, char *id, size_t nid);       /* id: do vídeo (YT) ou extensão (doc/vídeo), minúscula */
void desp_codifica(const char *s, char *o, size_t n);       /* %-codifica para ir num parâmetro de URL */
void desp_nome(const char *url, const char *ext, char *o, size_t n);   /* nome de arquivo seguro a partir do endereço */
#endif
