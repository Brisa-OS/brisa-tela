# Protocolo BTL1 (Brisa Tela, versão 1)

Transporte: HTTP/1.0 sobre TCP, sempre atrás do nginx (porta 8088 no Brisa). Autenticação: cabeçalho `X-Tela-Token`
(ou `?t=`). Prefixo das rotas: `/tela`.

| Rota | Método | O que é |
|---|---|---|
| `/tela/fluxo` | GET | fluxo contínuo BTL1 (vídeo + som); um espectador por vez (o novo derruba o velho) |
| `/tela/e` | POST (keep-alive) | comandos de entrada, uma linha por comando; resposta em texto |
| `/tela/estado` | GET | texto: resolução, qps, taxa média, espectador, descartes, URL e título |
| `/tela/ts` | GET | MPEG-TS para depuração (`ffplay`/`mpv`), só com `TELA_TS=1` |

**Formato BTL1** (big-endian): `tipo(1) flags(1) reservado(2) tamanho(4) carimbo_us(8)` + dados.
Tipos: `I` informação (`w=640 h=344 qps=15 ... audio=opus/48000/2`), `V` uma unidade de acesso H.264 Annex-B
(`flags&1` = quadro-chave; SPS/PPS repetidos em cada IDR), `A` um pacote Opus (ou MP2), `K` "vivo" (a cada 1 s sem
dados). O carimbo é o relógio MONOTONIC do servidor no instante da **captura**; o app acerta o relógio pelo ping.

**Por que dá certo em TCP:**
- `GET .../fluxo HTTP/1.0`: o nginx não usa *chunked* e os bytes chegam crus;
- `proxy_buffering off` + `X-Accel-Buffering: no`: o nginx não segura o fluxo;
- `TCP_NODELAY` dos dois lados. Sem ele o Nagle somava 40 ms em cada POST (medido: RTT de 41 → 1 ms);
- **descarte no servidor:** `SO_SNDBUF` de 64 KB, e a fila fica no Python, onde dá para medir. Se o pacote mais velho
  passa de 300 ms (`TELA_ATRASO_MAX_MS`), o vídeo da fila vai fora, o servidor espera o próximo quadro-chave e pede um
  ao codificador (`GstForceKeyUnit`). O áudio velho também é descartado. Testado com um cliente limitado a 40 kB/s:
  23 descartes em 6 s, sem a fila crescer;
- o app reconecta sozinho (5 s sem bytes = conexão morta; o servidor manda `K` todo segundo).

**Canal de entrada:** `POST /tela/e`, conexão mantida (keep-alive), uma linha por comando. Coordenadas em pixels da tela
**remota** (o app converte).

| Comando | Faz | Comando | Faz |
|---|---|---|---|
| `t x y` | toque = clique esquerdo | `r x y` | toque longo = clique direito |
| `d/m/u x y` | aperta/move/solta (arrastar de verdade; fase 4) | `w dx dy` | rolar (dentes da roda; o app manda 1 a cada 40 px de arraste) |
| `k tecla` | tecla X (`Return`, `BackSpace`, `ctrl+l`) | `s texto` | digita texto UTF-8 |
| `n endereço` | abre o endereço (ou busca no DuckDuckGo HTML) | `v` / `a` / `f` | voltar / avançar / recarregar |
| `i` | responde `u <url>\t<título>` | `p id t` | ping: responde `p id t <relógio do servidor>` |
| `c` | pede quadro-chave | `x` | **MARCA**: inverte um quadrado preto de 24x24 no canto (medição) |

## 5. Compatibilidade (regras para evoluir)

1. **Campos novos são opcionais:** chave nova no pacote `I` ou comando novo em `/tela/e`. Cliente ignora chave
   desconhecida; servidor responde `?` a comando desconhecido, sem derrubar a conexão.
2. **Tipo de pacote novo** só é enviado se o cliente pedir (`?recursos=...` no GET ou cabeçalho `X-Tela-Cliente`).
3. Mudança incompatível = **BTL2** em rota nova (`/tela/fluxo2`); a BTL1 continua por pelo menos uma versão do Brisa.
4. O cabeçalho de 16 bytes não muda dentro da BTL1.
