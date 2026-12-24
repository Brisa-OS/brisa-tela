/* despacho-teste — teste do classificador do despacho (R3), roda no PC e no tablet: despacho-teste → PASSOU/FALHOU */
#include <stdio.h>
#include <string.h>
#include "despacho.h"
int main(void) {
    struct { const char *u; int t; const char *id; } C[] = {
        {"https://www.youtube.com/watch?v=dQw4w9WgXcQ", D_YT, "dQw4w9WgXcQ"},
        {"https://m.youtube.com/watch?feature=x&v=dQw4w9WgXcQ&t=10", D_YT, "dQw4w9WgXcQ"},
        {"https://youtu.be/dQw4w9WgXcQ?si=abc", D_YT, "dQw4w9WgXcQ"},
        {"https://www.youtube.com/shorts/abcdefghijk", D_YT, "abcdefghijk"},
        {"https://www.youtube.com/@canal", D_NADA, ""},
        {"https://exemplo.org/livro.PDF?x=1", D_DOC, "pdf"},
        {"http://exemplo.org/a/b/c.epub#cap2", D_DOC, "epub"},
        {"https://exemplo.org/gibi.cbz", D_DOC, "cbz"},
        {"https://exemplo.org/video.mp4", D_VIDEO, "mp4"},
        {"https://exemplo.org/pagina.html", D_NADA, ""},
        {"https://exemplo.org/", D_NADA, ""},
        {"https://exemplo.org/pasta.pdf/", D_NADA, ""},
        {"file:///tmp/a.pdf", D_NADA, ""},
        {"https://exemplo.org/arquivo", D_NADA, ""},
    };
    int n = sizeof C / sizeof C[0], ok = 0;
    for (int i = 0; i < n; i++) {
        char id[32]; int t = desp_tipo(C[i].u, id, sizeof id);
        int p = t == C[i].t && !strcmp(id, C[i].id);
        printf("DS%-2d %s  %s → %d %s\n", i + 1, p ? "PASSOU" : "FALHOU", C[i].u, t, id); ok += p;
    }
    char nome[128]; desp_nome("https://x.org/docs/Meu%20Livro.pdf?a=1", "pdf", nome, sizeof nome);
    int p = !strcmp(nome, "Meu Livro.pdf"); ok += p; n++;
    printf("DS%-2d %s  nome do arquivo → «%s»\n", n, p ? "PASSOU" : "FALHOU", nome);
    char c[200]; desp_codifica("https://a.b/c?d=e&f", c, sizeof c);
    p = !strcmp(c, "https%3A%2F%2Fa.b%2Fc%3Fd%3De%26f"); ok += p; n++;
    printf("DS%-2d %s  codifica → %s\n", n, p ? "PASSOU" : "FALHOU", c);
    printf("\nRESUMO: %d de %d passaram (%d%%)\n", ok, n, ok * 100 / n);
    return ok == n ? 0 : 1;
}
