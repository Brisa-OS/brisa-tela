# Cliente: compatibilidade e várias arquiteturas

Objetivo: o mesmo cliente compila para cada aparelho que o projeto ganhar, e todo cliente funciona com qualquer
servidor da mesma versão de protocolo.

## 1. Divisão do código

| Camada | Arquivos | Depende de | Portável? |
|---|---|---|---|
| **Rede** (BTL1 + comandos) | `rede.c/h` | só POSIX (sockets, pthread) | sim |
| **Decodificação** | `decod.h` (interface) + `decod-lavc.c` (libavcodec, qualquer CPU) + `decod-vpu.c` (A13/cedrus, V4L2 stateless) | libavcodec ou V4L2 | sim (backend escolhido na compilação) |
| **Desenho** | `desenho-gl.c/h` (EGL + GLES2: YUV→RGB e escala na GPU) | EGL/GLES2 | sim (Mesa, Mali, Raspberry Pi, PC) |
| **Som** | `audio.c/h` (Opus/MP2 → ALSA) | ALSA + libavcodec | Linux |
| **Interface** | `tela.c` (janela X11, barra de toque, teclado virtual, `estacao.h`) | Xlib, cairo, **Brisa Base** | só Brisa (por enquanto) |

Hoje só a interface é presa ao Brisa. O plano é separar `tela.c` em **núcleo** (sessão, ping, conversão de
coordenadas, reconexão) e **frente**:
- `frente-brisa.c`: a atual (X11 + `estacao.h`, toque);
- `frente-sdl2.c` (futura): SDL2 para janela, entrada e som. Roda em qualquer Linux (x86_64, aarch64, armv7), com
  ou sem X (KMS/DRM, Wayland), e serve de cliente de teste no notebook.

## 2. Matriz de alvos

| Alvo | Arquitetura | Toolchain | Frente | Decodificação | Situação |
|---|---|---|---|---|---|
| Brisa OS, Ainol Novo 7 (A13) | armv7 (Cortex-A8, hard-float, NEON) | Buildroot (`arm-linux-gcc`, pacote `tela`) | brisa | lavc → VPU | compila (15/12) |
| Brisa OS, outro tablet Allwinner | armv7 / aarch64 | Buildroot da placa | brisa | lavc / VPU se cedrus | futuro |
| Linux de PC (teste, notebook) | x86_64 | gcc do sistema | sdl2 | lavc | futuro (hoje: `servidor/cliente-teste.py`) |
| Raspberry Pi OS / Debian ARM | aarch64, armhf | gcc nativo ou `aarch64-linux-gnu-gcc` | sdl2 | lavc (ou `v4l2m2m` stateful) | futuro |

Regras:
- **Um Makefile**, alvo escolhido por variáveis: `CC`, `PKG_CONFIG`, `FRENTE=brisa|sdl2`, `DECOD=lavc|vpu`.
  Nada de `#ifdef` de arquitetura no código: a diferença fica no backend.
- **Sem dependência pesada:** só libavcodec (só os decodificadores h264/opus/mp2 bastam), EGL/GLES2, ALSA ou SDL2.
- Cada versão publicada gera um binário por alvo (`dist/tela-<versão>-<alvo>`), com o `SHA256SUMS`. No Brisa, o
  binário vai pela loja (receita `tela`).

Compilar hoje (Brisa, fora do Buildroot):
```bash
O=~/build/ainol-a13/br-out-weston
make -C projetos/brisa-tela/cliente CC=$O/host/bin/arm-linux-gcc PKG_CONFIG=$O/host/bin/pkg-config
```

## 3. Compatibilidade

- (a implementar) O cliente anuncia no `GET /tela/fluxo` o cabeçalho `X-Tela-Cliente: <versão> <alvo> <decodificadores>`; o servidor
  escolhe resolução/codec que o cliente aguenta (perfil `cpu` 640x344 a 15 qps, `vpu` 800x480 a 25–30 qps).
- (a implementar) O pacote `I` do servidor traz `versao=` e a lista de recursos. Cliente antigo ignora chave desconhecida; servidor
  novo não manda tipo de pacote novo sem o cliente pedir.
- Mudança que quebra compatibilidade = **BTL2** (rota nova `/tela/fluxo2`); o servidor mantém a BTL1 por pelo menos
  uma versão do Brisa.
- Teste de compatibilidade a cada versão: cliente da versão anterior contra o servidor novo (`cliente-teste.py`, com
  uma opção a criar).
