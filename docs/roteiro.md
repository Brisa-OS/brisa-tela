# Roteiro do Brisa Tela Remota

## Alfa 0.1 (16/12/2026): funciona, falta amadurecer

Primeiro teste do Alan no tablet: "é incrível, quase inacreditável [...] para uma alpha 0.1 está OK, mas temos muito a
melhorar". Medido: 13 qps, toque→tela 161 ms, 326 kbit/s, app ~19% de CPU; servidor 17% de CPU, 734 MB.

| Problema relatado / visto | Causa provável | Onde |
|---|---|---|
| Rolar a tela "saiu clicando por tudo" | o app decide toque × arrasto cedo demais; o touch do tablet deriva 10–36 px (mesma lição do Arquivos 2.3); rolagem por "dentes" de roda | cliente |
| "Muito zoom" | a página é desenhada em 640x344 e ampliada para ~670x360 no tablet (e sobram faixas pretas) | servidor + cliente |
| Vídeo deu erro e pediu para reabrir | a sessão caiu e reconectou várias vezes ("Broken pipe" a cada ~1 min no log) + "Can't record audio fast enough" (o áudio atrasa) | servidor + cliente |
| Decodificação na CPU ("software (CPU)") | o `decod-vpu.c` ainda é um esqueleto; o VPU foi consertado (`docs/23` do Brisa) | cliente |
| "Não sabe quando um vídeo está rodando" | o servidor só vê pixels: texto parado e vídeo recebem o mesmo tratamento (15 qps, mesma taxa) | servidor |
| Letras japonesas/chinesas em quadradinhos | faltam fontes CJK no contêiner | servidor |
| Barra de título do Matchbox ocupa altura | janela comum | cliente |

## Ideia central da 0.2: deixar de ser só um espelho

Hoje: servidor → **pixels** → tablet. A 0.2 acrescenta um **canal de significado**: uma **extensão do Brisa dentro do
Firefox** (instalada pela política `policies.json` do Firefox ESR, sem WebDriver) que conta ao servidor o que está
acontecendo na página, e o app reage a isso.

| O que a extensão informa | O que o sistema faz com isso |
|---|---|
| **vídeo tocando** (elemento `<video>`, posição e tamanho na tela) | servidor muda sozinho para o **perfil vídeo** (24–30 qps, mais taxa); fora do vídeo volta ao **perfil leitura** (15 qps, texto nítido). Botão "assistir em tela cheia": o servidor codifica só a área do vídeo e o tablet mostra em tela cheia |
| **campo de texto em foco** (e se é senha) | o tablet abre o teclado sozinho; o texto vai como texto (não tecla a tecla) |
| **posição da rolagem** e altura da página | rolagem em pixels, com inércia (`scrollBy` suave), em vez de "dentes" de roda |
| URL, título, carregando/pronto | barra de endereço e indicador de carregamento confiáveis (substitui a leitura do arquivo de sessão) |
| links sob o dedo | toque "magnético": acerta o link mais próximo quando o dedo cai entre dois |

## 0.2 (16/12, em teste)

- **Toque:** clique sai só ao soltar sem arrastar (limiar 16 px, `tela_limiar_arrasto`), 70 ms depois, e é cancelado
  se o dedo "repicar" (soltar e apertar de novo em < 70 ms = o mesmo gesto; hipótese para o "clicou em tudo");
  arrasto = roda na posição do dedo, 1 dente = 24 px (Firefox `delta_multiplier 34`); **inércia** ao soltar
  (constante 0,33 s, para com o dedo na tela).
- **Tela 1:1:** o app pede `?w=&h=` do tamanho da área do vídeo; o servidor muda o modo RandR do Xvfb e remonta o
  pipeline; mudar de tamanho (tela cheia, teclado) reconecta 400 ms depois de assentar. Zoom **−/+** na barra
  (Ctrl+−/Ctrl+=, lembrado por site).
- **Estabilidade:** `/tmp/tela.log` no tablet (motivo de cada queda), log do servidor com fila/descartes, áudio com
  folga de 200 ms, contêiner 3 GB. A causa das quedas a cada ~75 s ainda será confirmada com esse log.

## Plano em etapas

| Etapa | O quê | Resultado esperado |
|---|---|---|
| **0.2a — toque** | toque só vale ao soltar sem ter andado > ~15 px (como o Arquivos 2.3); arrasto = rolagem contínua em pixels; inércia; segurar = menu | fim do "clicar em tudo" |
| **0.2b — tela** | tela remota do **tamanho exato da área do app** (1:1, sem ampliação nem faixas); zoom do conteúdo pelo Firefox (−/+ na barra, 80–150%); tela cheia sem a barra de título | texto nítido, sem "zoom" |
| **0.2c — estabilidade** | achar a causa das quedas (~1/min): `keep-alive`, tamanho de fila, reconexão sem perder estado; áudio com folga maior; fontes CJK | vídeo sem "reabrir" |
| **0.3 — VPU** | `decod-vpu.c` (cedrus, já consertado no K0) + desenho pela GPU | CPU do app cai; permite 800x480 a 25–30 qps |
| **0.4 — extensão do Brisa** | extensão + perfis automáticos leitura/vídeo; teclado automático; rolagem por pixels | o app "entende" a página |
| **0.5 — vídeo em tela cheia** | região do vídeo codificada à parte, em tela cheia no tablet | vídeo com cara de app de vídeo |
