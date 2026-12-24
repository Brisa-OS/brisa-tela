🇧🇷 Português · [🇺🇸 English](README.en.md)

# Navegador Brisa

<p align="center"><img src="docs/tela.png" width="80%" alt="Captura de tela no tablet"></p>

Um **navegador completo rodando num servidor de casa**, mostrado num tablet fraco demais para a web moderna. O servidor
roda o Firefox; o tablet (Allwinner A13, 1 núcleo, 512 MB de RAM) só mostra o resultado e devolve toques e teclas.
Antes se chamava *Brisa Tela Remota*.

Faz parte do **[Brisa OS](https://github.com/Brisa-OS/brisa-os)**, um sistema Linux leve e feito para toque para tablets
antigos, que usa o cliente como app da loja ("Navegador Brisa"). O desenho serve para qualquer aparelho fraco: outro
tablet, uma Raspberry Pi, um notebook antigo.

## Como funciona (versão 0.8)

| Modo | O que o tablet recebe |
|---|---|
| **Modo página** (padrão) | a página inteira como imagens (PNG de paleta) + o mapa de links e campos; a rolagem é local, sem rede, e com a página parada a CPU e a rede ficam em zero. Tocar num link = clique de verdade no Firefox |
| **Modo leitura** | só o texto do artigo (Readability no servidor), diagramado pelo próprio tablet, com letra ajustável |
| **Campo local** | ao tocar num campo da página, um campo do tablet abre exatamente por cima dele, com o teclado do Brisa; o texto vai a cada palavra |
| **Despacho** | vídeos (YouTube ou arquivo direto) e documentos (PDF, EPUB, CBZ…) abrem nos apps do próprio tablet (Vídeos, com o decodificador de hardware; Livros; leitor de PDF) |
| **Ao vivo** | quando a página toca vídeo com som (ou pelo botão ▶): a tela como vídeo H.264 + som Opus (protocolo BTL1). Sem ninguém assistindo, o servidor pausa a captura e fica com ~1–3% de CPU |

Outros detalhes: barra que cabe no retrato (⋮ = mais opções), versão de celular dos sites por padrão (mais leve),
bloqueador de anúncios (uBlock Origin) no Firefox do servidor, instância única (`tela URL` abre um endereço) e, sem
servidor, oferece abrir o link num navegador local.

## Partes

| Pasta | O que é |
|---|---|
| `servidor/` | contêiner Debian (Xvfb + **Firefox ESR** com extensão própria + PulseAudio + GStreamer/x264/Opus + `tela-servidor.py`), instalador para Ubuntu 24.04 e firewall do Docker |
| `cliente/` | app nativo em C: rede (BTL1 e modo página), decodificação (VPU do A13 ou libavcodec), desenho GLES2, som ALSA, interface de toque do Brisa; teste automático `tela-teste` |
| `docs/` | instalação, rede e portas, protocolo e cliente multiarquitetura |

## Documentação

1. [`docs/instalacao-ubuntu-24.04.md`](docs/instalacao-ubuntu-24.04.md): criar a VM, instalar o Ubuntu, rodar o
   instalador, nginx opcional, testes e operação (logs, atualizar, backup, trocar o token, problemas).
2. [`docs/rede-e-portas.md`](docs/rede-e-portas.md): papéis, fluxos de rede e o que liberar em cada firewall
   (acesso direto ou por um nginx).
3. [`docs/protocolo-btl1.md`](docs/protocolo-btl1.md): formato do fluxo e comandos de entrada, com a política de
   compatibilidade.
4. [`docs/cliente-multiarquitetura.md`](docs/cliente-multiarquitetura.md): como o cliente é dividido para compilar
   em várias arquiteturas, e a matriz de alvos.
5. [`docs/roteiro.md`](docs/roteiro.md): roteiro e histórico das versões.

O estudo original (alternativas, medições, decisões) está em
[`docs/24-tela-remota.md`](https://github.com/Brisa-OS/brisa-os/blob/main/docs/24-tela-remota.md) do Brisa OS.

## Princípios

- **O servidor faz o pesado; o cliente só decodifica e desenha.** O tablet não tem HTML, JavaScript nem TLS.
- **Sem UDP e sem porta na Internet:** tudo por HTTP dentro da sua rede (fora de casa, por VPN).
- **Compatibilidade para trás:** o servidor fala com clientes antigos; recurso novo entra como campo opcional
  (`docs/protocolo-btl1.md` §5).
- **Isolamento:** o navegador remoto é um proxy para a Internet, nunca para a sua rede local.
- **Segredos fora do repositório:** o token fica em `/etc/brisa-tela/tela.env` (servidor) e em `/mnt/sd/tela.conf`
  (tablet).

## Versões

| Componente | Versão | Arquivo |
|---|---|---|
| servidor | 0.8.0 | `servidor/VERSAO` |
| projeto | 0.8.0 | `VERSAO` |
| protocolo | BTL1 (v1) | `docs/protocolo-btl1.md` |

## Hardware

O Brisa OS foi feito e testado em **um aparelho específico**. Em outro hardware precisa de adaptação (DTS, U-Boot,
drivers e calibração do touch são deste tablet), mas a interface, a loja e os apps independem dele: veja
[quais tablets têm mais chance](https://github.com/Brisa-OS/brisa-os/blob/main/docs/15-compatibilidade.md) e
[como portar](https://github.com/Brisa-OS/brisa-os/blob/main/docs/16-portar-para-outra-placa.md).

| Item | Peça |
|---|---|
| Tablet | **Ainol Novo 7 Rainbow** (7"), placa-mãe genérica **SC3076N_V02** (revisão V02, 2012; usada por várias marcas) |
| SoC | **Allwinner A13** (sun5i): 1 núcleo **ARM Cortex-A8** a 1 GHz, GPU **Mali-400 MP1** (Mesa/lima) |
| PMIC | X-Powers **AXP209** |
| RAM | **512 MB** DDR3 (2× SK Hynix H5TQ2G83EFR, barramento de 16 bits) |
| Armazenamento | NAND **Hynix H27UBG8T2BTR** de 4 GB (MLC, usada em modo SLC = ~2 GB) + microSD |
| Tela | LCD RGB de 7", **800×480**, backlight de LEDs |
| Touch | capacitivo, sensor LT70020A1 com controlador **Silead GSL1680** (I2C) |
| Wi-Fi | **Realtek RTL8188EUS** (USB, 802.11n; trocado pelo autor, driver `rtl8xxxu`). Original: MediaTek MT7601U |
| Bateria | 3,7 V, 2300 mAh |
| Botões | Liga, Volume −/+, Home (LRADC) |
| Conectores | micro-USB OTG (também usado no modo FEL para gravação), microSD, carregador DC, fone |

Detalhes, fotos da placa e o diário da engenharia reversa: [`docs/01-hardware.md`](https://github.com/Brisa-OS/brisa-os/blob/main/docs/01-hardware.md).

## Autores

Criado em parceria por **Alan Grossi** e **Claude** (Anthropic), em 2026: o Alan define o produto, monta e testa o
hardware e aprova cada versão; o Claude, pelo Claude Code, escreve o código, os scripts de build e a documentação.
Os commits levam os dois nomes.

## Licença

GPL-3.0 ou posterior.
