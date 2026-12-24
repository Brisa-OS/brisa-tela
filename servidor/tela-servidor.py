#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
brisa-tela-servidor — "Brisa Tela Remota", lado do servidor (protótipo, 15/12/2026).

Captura uma sessão gráfica virtual (Xvfb com o navegador em modo quiosque, preparada pelo sessao.sh) e o som
(PulseAudio nulo), codifica com baixa latência (H.264 Constrained Baseline nível 3.0, sem B-frames, GOP curto;
áudio Opus) e entrega ao app "tela" do tablet por HTTP, atrás do nginx da 8088. O mesmo HTTP recebe os toques e
o texto do tablet e os injeta na sessão (xdotool).

Rotas (prefixo TELA_PREFIXO, padrão /tela):
  GET  /tela/fluxo        fluxo "BTL1" (quadros com cabeçalho de 16 bytes, ver abaixo). Um espectador por vez:
                          o novo derruba o anterior.
  GET  /tela/ts           o mesmo conteúdo em MPEG-TS (para depurar com ffplay/mpv; TELA_TS=1)
  POST /tela/e            comandos de entrada (texto, uma linha por comando, ver PROTOCOLO); resposta em texto
  GET  /tela/estado       uma linha de estado (texto)
  GET  /tela/pagina?w=&h=  modo página (0.7): mapa da página inteira; /tela/pagina/<id>/<k>.png = pedaço k (PNG de paleta)
  GET  /tela/leitura       modo leitura (R2, 0.8): o artigo da página atual (Readability) em texto simples, ver leitura()
  GET  /tela/leitura/img?u= imagem do artigo reduzida (PNG de paleta, ≤ TELA_LEIT_LARG px)
  GET  /tela/baixa?u=      despacho (R3): baixa um documento (PDF/EPUB/CBZ/TXT) pelo servidor; X-Nome = nome do arquivo
  GET  /tela/video?u=&t=   despacho (R3): vídeo direto convertido para H.264 Baseline + AAC em Matroska (app Vídeos;
                          aceita também o cabeçalho X-YT-Token com o mesmo token, que é o que o Vídeos manda)
Autenticação: cabeçalho "X-Tela-Token: <token>" ou parâmetro "?t=<token>" (comparação em tempo constante).

Formato BTL1 (big-endian): tipo(1) flags(1) reservado(2) tamanho(4) carimbo_us(8) + dados
  tipo 'I' informação (texto "chave=valor ..."), 'V' unidade de acesso H.264 Annex-B (flags&1 = quadro-chave),
       'A' pacote de áudio (Opus cru ou MP2), 'K' vivo (sem dados; a cada 1 s sem vídeo)
  carimbo_us = relógio MONOTONIC do servidor no instante da captura (µs). O cliente acerta o relógio pelo "p".

PROTOCOLO de entrada (POST /tela/e, uma linha por comando, coordenadas em pixels da tela REMOTA):
  t x y      toque = clique esquerdo          r x y      toque longo = clique direito
  d x y / m x y / u x y   aperta / move / solta (arrastar de verdade: seleção, controles deslizantes)
  w dx dy    rolar (dentes da roda; dy>0 = descer)       k tecla     tecla X (Return, BackSpace, ctrl+l...)
  s texto    digita texto UTF-8 (resto da linha)         n url       abre o endereço (ou busca)
  v / a / f  voltar / avançar / recarregar               i           pede "u <url>\t<título>"
  p id t     ping (t = relógio do cliente em µs) → "p id t <relógio do servidor em µs>"
  c          pede quadro-chave (o cliente perdeu a sequência)
  x          MARCA de latência: inverte um quadrado de 24x24 no canto superior esquerdo do vídeo
Variáveis de ambiente: ver ENV abaixo (todas com padrão; só TELA_TOKEN/TELA_TOKEN_ARQ é obrigatória).
"""
import base64
import collections
import hmac
import io
import itertools
import json
import os
import re
import socket
import struct
import subprocess
import sys
import threading
import time
import urllib.parse
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import gi
gi.require_version('Gst', '1.0')
from gi.repository import Gst  # noqa: E402

ENV = {
    'TELA_ESCUTA': '127.0.0.1:8095',     # atrás do nginx: nunca 0.0.0.0 fora do contêiner
    'TELA_PREFIXO': '/tela',
    'TELA_MODO': 'real',                 # real (Xvfb + navegador) | teste (padrão de teste, sem X)
    'TELA_TESTE': 'rolar',               # no modo teste: rolar (tudo muda a cada quadro) | bola (quase parado)
    'TELA_DISPLAY': ':99',
    'TELA_LARG': '800', 'TELA_ALT': '366',   # tamanho inicial; o cliente pede o dele (?w=&h= no /fluxo)
    'TELA_MAX': '1280x800',              # o Xvfb nasce deste tamanho (máximo); o resto é modo do RandR
    'TELA_QPS': '15',
    'TELA_KBPS': '600',
    'TELA_GOP_S': '2',                   # segundos entre quadros-chave
    'TELA_CODIF': 'auto',                # auto | x264 | openh264
    'TELA_AUDIO': 'opus',                # opus | mp2 | nenhum
    'TELA_AUDIO_KBPS': '48',
    'TELA_PULSE_FONTE': 'tela.monitor',  # monitor do sink nulo criado pelo sessao.sh
    'TELA_NAVEGADOR': 'firefox',         # firefox (ESR, padrão desde 16/12: versão de suporte estendido) | chromium
    'TELA_FIREFOX': 'firefox-esr',       # executável do Firefox
    'TELA_PERFIL': os.path.expanduser('~/perfil'),   # perfil do navegador (o mesmo do sessao.sh)
    'TELA_CDP': '127.0.0.1:9222',        # só no Chromium
    'TELA_TS': '0',                      # 1 = liga a rota /ts (MPEG-TS, depuração)
    'TELA_QPS_VIDEO': '24',              # perfil "vídeo" (a extensão avisa que há vídeo tocando): mais quadros
    'TELA_KBPS_VIDEO': '1200',           # e mais taxa; sem vídeo volta ao TELA_QPS/TELA_KBPS ("leitura")
    'TELA_EXT_ESCUTA': '127.0.0.1:8096', # extensão do Firefox → servidor (só dentro do contêiner)
    'TELA_ATRASO_MAX_MS': '300',         # fila de envio acima disso: descarta vídeo até o próximo quadro-chave
    'TELA_PAG_CORES': '128',             # modo página (R4): cores da paleta do PNG de cada pedaço
    'TELA_PAG_MAX': '30',                # modo página: no máximo N pedaços de 1024 px (o resto: modo ao vivo)
}
CFG = {k: os.environ.get(k, v) for k, v in ENV.items()}


def log(*a):
    print(time.strftime('%H:%M:%S'), *a, file=sys.stderr, flush=True)


def carrega_token():
    t = os.environ.get('TELA_TOKEN', '')
    arq = os.environ.get('TELA_TOKEN_ARQ', '')
    if not t and arq:
        with open(arq) as f:
            t = f.read().strip()
    if len(t) < 16:
        sys.exit('tela-servidor: defina TELA_TOKEN (ou TELA_TOKEN_ARQ) com pelo menos 16 caracteres')
    return t


TOKEN = carrega_token()
W, H, QPS = int(CFG['TELA_LARG']), int(CFG['TELA_ALT']), int(CFG['TELA_QPS'])
KBPS = int(CFG['TELA_KBPS'])
PERFIS = {'leitura': (QPS, KBPS), 'video': (int(CFG['TELA_QPS_VIDEO']), int(CFG['TELA_KBPS_VIDEO']))}
PERFIL = ['leitura']
EXT_CMDS = collections.deque()          # comandos para a extensão (texto para o campo em foco)
EXT_COND = threading.Condition()
EXT = {'t': 0.0, 'video': None, 'foco': None, 'campo': None, 'url': '', 'titulo': '', 'carregando': False}   # última notícia da extensão
PREF = CFG['TELA_PREFIXO'].rstrip('/')
ATRASO_MAX_US = int(CFG['TELA_ATRASO_MAX_MS']) * 1000
MAX_W, MAX_H = (int(v) for v in CFG['TELA_MAX'].split('x'))
ARQ_TAMANHO = '/tmp/tela-tamanho'       # lido pelo sessao.sh ao (re)abrir o navegador


def agora_us():
    return time.monotonic_ns() // 1000   # mesmo relógio do GstSystemClock (MONOTONIC)


# ---------------------------------------------------------------- distribuição para o espectador
class Espectador:
    """Fila de envio de um cliente. A thread HTTP dele esvazia a fila no socket. Política de atraso (TCP na
    Wi-Fi): se o pacote mais velho da fila passou de TELA_ATRASO_MAX_MS, joga fora o vídeo até o próximo
    quadro-chave e pede um ao codificador. Áudio velho também é descartado (> 2x o limite)."""

    def __init__(self, formato):
        self.formato = formato          # 'btl' | 'ts'
        self.fila = collections.deque()
        self.cond = threading.Condition()
        self.vivo = True
        self.esperando_chave = True     # começa no primeiro quadro-chave
        self.descartes = 0

    def poe(self, tipo, flags, ts, dados):
        with self.cond:
            if not self.vivo:
                return
            if self.formato == 'btl' and tipo == 'V':
                chave = flags & 1
                if self.fila and agora_us() - self.fila[0][2] > ATRASO_MAX_US:
                    # atrasou: tira o vídeo da fila e espera um quadro-chave novo
                    self.fila = collections.deque(p for p in self.fila if p[0] != 'V')
                    self.esperando_chave = True
                    self.descartes += 1
                    pede_chave()
                if self.esperando_chave and not chave:
                    return
                self.esperando_chave = False
            if tipo == 'A' and self.fila and agora_us() - self.fila[0][2] > 2 * ATRASO_MAX_US:
                return
            self.fila.append((tipo, flags, ts, dados))
            self.cond.notify()

    def tira(self, prazo=1.0):
        with self.cond:
            if not self.fila and self.vivo:
                self.cond.wait(prazo)
            if not self.fila:
                return None
            return self.fila.popleft()

    def encerra(self):
        with self.cond:
            self.vivo = False
            self.cond.notify_all()


ESPECT = {'btl': None, 'ts': None}
ESPECT_TRAVA = threading.Lock()
INFO = {}            # preenchido ao montar o pipeline
ESTAT = {'v_bytes': 0, 'v_quadros': 0, 'a_bytes': 0, 'inicio': time.time()}


def entrega(tipo, flags, ts, dados):
    esp = ESPECT['btl']
    if esp:
        esp.poe(tipo, flags, ts, dados)


# ---------------------------------------------------------------- pipeline GStreamer
PIPE = None
MARCA = {'pad': None, 'ligada': False}


def escolhe_codificador():
    c = CFG['TELA_CODIF']
    if c == 'auto':
        c = 'x264' if Gst.ElementFactory.find('x264enc') else 'openh264'
    gop = max(1, int(float(CFG['TELA_GOP_S']) * QPS))
    if c == 'x264':
        # zerolatency = sem lookahead, sem B-frames, sliced threads; nível 3.0; VBV curto (≈ 0,5 s)
        opt = f'level=30:vbv-maxrate={int(KBPS * 1.3)}:vbv-bufsize={KBPS // 2}:cabac=0:weightp=0:8x8dct=0'
        enc = (f'x264enc tune=zerolatency speed-preset=superfast bitrate={KBPS} key-int-max={gop} bframes=0 '
               f'byte-stream=true threads=2 option-string="{opt}" '
               f'! video/x-h264,profile=constrained-baseline')
    elif c == 'openh264':
        # openh264 só produz Constrained Baseline; usage-type=screen é o modo para conteúdo de tela
        enc = (f'openh264enc usage-type=screen complexity=low rate-control=bitrate bitrate={KBPS * 1000} '
               f'max-bitrate={int(KBPS * 1300)} gop-size={gop} multi-thread=2 enable-frame-skip=false')
    else:
        sys.exit(f'TELA_CODIF desconhecido: {c}')
    return c, enc, gop


def monta_pipeline():
    global PIPE
    codif, enc, gop = escolhe_codificador()
    if CFG['TELA_MODO'] == 'teste':
        if CFG['TELA_TESTE'] == 'bola':
            fonte = 'videotestsrc is-live=true pattern=ball motion=sweep background-color=0xffdddddd foreground-color=0xff2d6cdf'
        else:
            fonte = 'videotestsrc is-live=true pattern=smpte horizontal-speed=3'
        fonte += f' ! video/x-raw,width={W},height={H},framerate={QPS}/1'
    else:
        fonte = (f'ximagesrc display-name={CFG["TELA_DISPLAY"]} use-damage=false show-pointer=false '
                 f'! video/x-raw,framerate={QPS}/1 ! videoconvert ! videoscale '
                 f'! video/x-raw,width={W},height={H}')
    # MARCA: quadrado PRETO 24x24 sobre o canto (alpha 0 = invisível), invertido pelo comando "x"
    # 23/12: uma fila em cada entrada do compositor. Sem ela o ramo do ximagesrc informa latência máxima 0 < mínima (1 quadro)
    # e o compositor (aggregator) posta "clock problem" a cada quadro (~30/s contínuo, desde 16/12): "Impossible to
    # configure latency: max 0 < min 66 ms. Add queues". A fila só aumenta a latência MÁXIMA; não atrasa o quadro.
    FILA = 'queue max-size-buffers=3 max-size-time=0 max-size-bytes=0'
    video = (f'{fonte} ! videoconvert ! {FILA} ! comp.sink_0 '
             f'videotestsrc is-live=true pattern=black ! video/x-raw,width=24,height=24,framerate={QPS}/1 ! {FILA} ! comp.sink_1 '
             f'compositor name=comp background=black sink_0::zorder=0 sink_1::alpha=0 sink_1::zorder=10 '
             f'! video/x-raw,format=I420,width={W},height={H} '
             f'! queue leaky=downstream max-size-buffers=2 max-size-time=0 max-size-bytes=0 '
             f'! {enc} ! h264parse config-interval=-1 '
             f'! video/x-h264,stream-format=byte-stream,alignment=au ! tee name=tv '
             f'tv. ! queue ! appsink name=vsai emit-signals=true sync=false max-buffers=8 drop=false ')
    aud = CFG['TELA_AUDIO']
    audio = ''
    if aud != 'nenhum':
        if CFG['TELA_MODO'] == 'teste':
            asrc = 'audiotestsrc is-live=true wave=ticks freq=880 volume=0.2'
        else:
            asrc = (f'pulsesrc device={CFG["TELA_PULSE_FONTE"]} buffer-time=200000 latency-time=20000 '
                    'provide-clock=false do-timestamp=true')   # relógio do pipeline = sistema (16/12: "clock problem" em rajada)
        abps = int(CFG['TELA_AUDIO_KBPS']) * 1000
        if aud == 'opus':
            aenc = f'opusenc bitrate={abps} frame-size=20 audio-type=generic complexity=5'
        else:
            aenc = f'avenc_mp2 bitrate={max(abps, 96000)}' if Gst.ElementFactory.find('avenc_mp2') \
                else f'twolame bitrate={max(abps // 1000, 96)}'
        audio = (f'{asrc} ! audioconvert ! audioresample ! audio/x-raw,rate=48000,channels=2 '
                 f'! {aenc} ! tee name=ta ta. ! queue ! appsink name=asai emit-signals=true sync=false max-buffers=50 ')
    ts = ''
    if CFG['TELA_TS'] == '1':
        ts = ('mpegtsmux name=mux alignment=7 latency=0 ! appsink name=tssai emit-signals=true sync=false max-buffers=50 '
              'tv. ! queue ! mux. ')
        if audio:
            ts += 'ta. ! queue ! mux. '
    desc = video + audio + ts
    log('pipeline:', desc)
    PIPE = Gst.parse_launch(desc)
    comp = PIPE.get_by_name('comp')
    MARCA['pad'] = comp.get_static_pad('sink_1')

    def amostra(appsink, tipo):
        s = appsink.emit('pull-sample')
        b = s.get_buffer()
        dados = b.extract_dup(0, b.get_size())
        base = PIPE.get_base_time()
        ts_us = (base + b.pts) // 1000 if b.pts != Gst.CLOCK_TIME_NONE else agora_us()
        if tipo == 'V':
            chave = 0 if b.has_flags(Gst.BufferFlags.DELTA_UNIT) else 1
            ESTAT['v_bytes'] += len(dados)
            ESTAT['v_quadros'] += 1
            entrega('V', chave, ts_us, dados)
        elif tipo == 'A':
            ESTAT['a_bytes'] += len(dados)
            entrega('A', 0, ts_us, dados)
        else:
            e = ESPECT['ts']
            if e:
                e.poe('T', 0, ts_us, dados)
        return Gst.FlowReturn.OK

    PIPE.get_by_name('vsai').connect('new-sample', amostra, 'V')
    if audio:
        PIPE.get_by_name('asai').connect('new-sample', amostra, 'A')
    if ts:
        PIPE.get_by_name('tssai').connect('new-sample', amostra, 'T')
    INFO.update(versao='1', w=W, h=H, qps=QPS, kbps=KBPS, perfil=PERFIL[0], video='h264', codif=codif, gop=gop,
                audio=('nenhum' if aud == 'nenhum' else f'{aud}/48000/2'), modo=CFG['TELA_MODO'])
    if PAUSA['pausado']:   # ao vivo pausado (sem espectador): fica montado e parado até o 1º pedido
        return
    PIPE.set_state(Gst.State.PLAYING)
    threading.Thread(target=vigia_barramento, args=(PIPE,), daemon=True).start()
    # pipeline novo = sequência H.264 nova (SPS): avisa o espectador antes do 1º quadro, para o app recriar o
    # decodificador do VPU (o v4l2slh264dec não troca de sequência com quadros ainda presos no app; 17/12)
    info = ' '.join(f'{k}={v}' for k, v in INFO.items()).encode()
    entrega('I', 0, agora_us(), info)


_avisos = {}


def vigia_barramento(pipe):
    bus = pipe.get_bus()
    while pipe is PIPE:   # pipeline trocado (mudou o tamanho): esta thread sai
        m = bus.timed_pop_filtered(Gst.SECOND, Gst.MessageType.ERROR | Gst.MessageType.EOS | Gst.MessageType.WARNING)
        if not m:
            continue
        if m.type == Gst.MessageType.WARNING:
            txt = f'{m.src.get_name() if m.src else "?"}: {m.parse_warning()[0].message}'
            agora = time.time(); n = _avisos.get(txt, [0.0, 0])
            n[1] += 1
            if agora - n[0] >= 10:   # no máximo 1 linha a cada 10 s por aviso (antes: milhares por minuto no log)
                log('aviso GStreamer:', txt, f'(x{n[1]})'); n[0] = agora; n[1] = 0
            _avisos[txt] = n
            continue
        if pipe is not PIPE:
            break
        log('pipeline parou:', m.parse_error()[0].message if m.type == Gst.MessageType.ERROR else 'EOS')
        os._exit(3)   # o supervisor (sessao.sh / docker restart) sobe de novo


_ultimo_pedido = [0.0]


def pede_chave():
    if time.time() - _ultimo_pedido[0] < 0.5:
        return
    _ultimo_pedido[0] = time.time()
    ev = Gst.Event.new_custom(Gst.EventType.CUSTOM_UPSTREAM,
                              Gst.Structure.new_from_string('GstForceKeyUnit, all-headers=(boolean)true'))
    PIPE.get_by_name('vsai').send_event(ev)   # evento upstream: sobe do appsink até o codificador


def inverte_marca():
    MARCA['ligada'] = not MARCA['ligada']
    MARCA['pad'].set_property('alpha', 1.0 if MARCA['ligada'] else 0.0)


# ---------------------------------------------------------------- tamanho da tela (0.2: 1:1 com o app do tablet)
TAM_TRAVA = threading.Lock()

# ---- pausa do ao vivo (23/12, aprovado pelo Alan) ----
# Sem espectador do fluxo (btl/ts) por TELA_PAUSA_S segundos, a captura e a codificação PARAM (pipeline em NULL): o Firefox
# continua vivo, e o modo página/leitura (pela extensão) funcionam igual. O 1º pedido de /fluxo religa (NULL → PLAYING: o x264
# recomeça com quadro-chave). Antes: ~14% de CPU o tempo todo, capturando e codificando 15 q/s para ninguém.
PAUSA = {'pausado': False, 'sem_desde': time.time()}
PAUSA_S = int(os.environ.get('TELA_PAUSA_S', '60'))   # 0 = nunca pausar


def ao_vivo_retoma():
    with TAM_TRAVA:
        if not PAUSA['pausado'] or PIPE is None:
            PAUSA['sem_desde'] = time.time()
            return
        t0 = time.time()
        PAUSA['pausado'] = False
        PAUSA['sem_desde'] = t0
        PIPE.set_state(Gst.State.PLAYING)
        threading.Thread(target=vigia_barramento, args=(PIPE,), daemon=True).start()
        info = ' '.join(f'{k}={v}' for k, v in INFO.items()).encode()
        entrega('I', 0, agora_us(), info)
    log(f'ao vivo: religado ({int((time.time() - t0) * 1000)} ms)')


def vigia_pausa():
    while True:
        time.sleep(2)
        if PAUSA_S <= 0:
            continue
        with ESPECT_TRAVA:
            tem = any(ESPECT.values())
        agora = time.time()
        if tem:
            PAUSA['sem_desde'] = agora
            continue
        if not PAUSA['pausado'] and agora - PAUSA['sem_desde'] >= PAUSA_S:
            with TAM_TRAVA:
                if PIPE is not None and not PAUSA['pausado'] and time.time() - PAUSA['sem_desde'] >= PAUSA_S \
                        and not any(ESPECT.values()):   # confere de novo: um espectador pode ter chegado agora
                    PAUSA['pausado'] = True
                    PIPE.set_state(Gst.State.NULL)
            log(f'ao vivo: pausado ({PAUSA_S} s sem espectador; captura e codificação paradas)')


def _x(*args):
    try:
        return subprocess.run(list(args), env=dict(os.environ, DISPLAY=CFG['TELA_DISPLAY']), timeout=5,
                              capture_output=True, text=True).stdout
    except (OSError, subprocess.TimeoutExpired) as e:
        log('x:', args[0], e)
        return ''


def janelas_navegador():
    cls = 'firefox' if CFG['TELA_NAVEGADOR'] == 'firefox' else 'chromium'
    return _x('xdotool', 'search', '--onlyvisible', '--class', cls).split()


def encaixa_navegador():
    """Janela do navegador = tela inteira (não há gerenciador de janelas no Xvfb)."""
    for j in janelas_navegador():
        g = _x('xdotool', 'getwindowgeometry', j)
        if f'Geometry: {W}x{H}' not in g or 'Position: 0,0' not in g:
            _x('xdotool', 'windowmove', j, '0', '0', 'windowsize', j, str(W), str(H))
    # 18/12: uma 2ª janela do Firefox (popup/restaurada da sessão) ficava POR CIMA da principal: a página carregava
    # (título certo) e o tablet via só branco. Sem gerenciador de janelas não há como alternar: fecha as extras.
    js = janelas_navegador()
    if len(js) > 1:
        for j in js[1:]:
            log('fechando janela extra do navegador:', _x('xdotool', 'getwindowname', j).strip())
            _x('xdotool', 'windowfocus', '--sync', j, 'key', '--window', j, 'ctrl+shift+w')
    # sem gerenciador de janelas o foco do X fica em PointerRoot: o Firefox se acha "inativo" (sem cursor no campo,
    # document.hasFocus() falso, foco do campo não avisado). Foco explícito na janela dele (17/12).
    js = janelas_navegador()
    if js and _x('xdotool', 'getwindowfocus').strip() not in js:
        _x('xdotool', 'windowfocus', js[-1])


def define_tamanho(w, h):
    """Troca o tamanho da tela virtual (modo RandR novo), encaixa o navegador e remonta o pipeline."""
    global W, H
    w = max(320, min(MAX_W, w)) & ~1
    h = max(200, min(MAX_H, h)) & ~1
    with TAM_TRAVA:
        if (w, h) == (W, H) and PIPE is not None:
            return
        if CFG['TELA_MODO'] == 'real':
            modo = f'b{w}x{h}'
            if modo not in _x('xrandr'):
                _x('xrandr', '--newmode', modo, '0', str(w), '0', '0', '0', str(h), '0', '0', '0')
                _x('xrandr', '--addmode', 'screen', modo)
            _x('xrandr', '--output', 'screen', '--mode', modo)
        W, H = w, h
        try:
            with open(ARQ_TAMANHO, 'w') as f:
                f.write(f'{w} {h}\n')
        except OSError:
            pass
        if CFG['TELA_MODO'] == 'real':
            encaixa_navegador()
        if PIPE is not None:
            PIPE.set_state(Gst.State.NULL)
        monta_pipeline()
        log(f'tamanho: {w}x{h}')


def aplica_perfil(nome):
    """leitura ↔ vídeo: troca qps/taxa e remonta o pipeline (o tablet só vê um quadro-chave novo)."""
    global QPS, KBPS
    with TAM_TRAVA:
        if PERFIL[0] == nome:
            return
        PERFIL[0] = nome
        QPS, KBPS = PERFIS[nome]
        if PIPE is not None:
            PIPE.set_state(Gst.State.NULL)
        monta_pipeline()
    log(f'perfil: {nome} ({QPS} qps, {KBPS} kbit/s)')


def vigia_perfil():
    """Vídeo tocando (extensão) por 1 s → perfil vídeo; sem vídeo por 4 s → leitura (histerese: pausa curta não troca)."""
    desde_video = desde_sem = None
    while True:
        time.sleep(0.5)
        agora = time.time()
        video = EXT['video'] is not None and agora - EXT['t'] < 5
        if video:
            desde_sem = None
            desde_video = desde_video or agora
            if PERFIL[0] != 'video' and agora - desde_video >= 1:
                aplica_perfil('video')
        else:
            desde_video = None
            desde_sem = desde_sem or agora
            if PERFIL[0] != 'leitura' and agora - desde_sem >= 4:
                aplica_perfil('leitura')


def ext_viva():
    return time.time() - EXT['t'] < 5


def ext_texto(texto, enter=False, substitui=False):
    """Texto direto no campo em foco pela extensão (insertText: sem perder letra, sem mapa de teclado).
    Devolve False se a extensão não está respondendo (o chamador cai no xdotool)."""
    if not ext_viva():
        return False
    with EXT_COND:
        EXT_CMDS.append({'tipo': 'texto', 'texto': texto, 'substitui': substitui})
        EXT_COND.notify_all()
    if enter:   # Enter de verdade (evento confiável para o formulário), depois de o texto entrar
        threading.Timer(0.4, lambda: INJ._xdo(['key', '--clearmodifiers', 'Return'])).start()
    return True


class TratadorExt(BaseHTTPRequestHandler):
    """POST /ext da extensão do Firefox (JSON: video, foco, url, titulo, carregando)."""
    def log_message(self, fmt, *a):
        pass

    def do_GET(self):   # GET /cmd: a extensão espera aqui (até 20 s) pelos comandos do tablet
        if self.path.startswith('/teste/'):   # páginas dos testes automáticos (porta interna: só o Firefox do contêiner)
            return self._teste(self.path.split('?')[0][7:])
        with EXT_COND:
            if not EXT_CMDS:
                EXT_COND.wait(20)
            lote = list(EXT_CMDS)
            EXT_CMDS.clear()
        b = json.dumps(lote).encode()
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def _teste(self, nome):
        tipos = {'.html': 'text/html; charset=utf-8', '.txt': 'text/plain; charset=utf-8', '.pdf': 'application/pdf',
                 '.epub': 'application/epub+zip', '.png': 'image/png', '.mp4': 'video/mp4'}
        arq = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'teste', os.path.basename(nome))
        ext = os.path.splitext(arq)[1]
        try:
            with open(arq, 'rb') as f:
                b = f.read()
        except OSError:
            b = None
        self.send_response(200 if b is not None else 404)
        self.send_header('Content-Type', tipos.get(ext, 'application/octet-stream') if b is not None else 'text/plain')
        self.send_header('Content-Length', str(len(b or b'')))
        self.send_header('Cache-Control', 'no-store')
        self.end_headers()
        self.wfile.write(b or b'')

    def do_POST(self):
        n = int(self.headers.get('Content-Length') or 0)
        if self.path == '/r':   # resposta de um pedido com rid (modo página): pode ter um PNG grande
            try:
                d = json.loads(self.rfile.read(min(n, 64 * 1024 * 1024)) or b'{}')
                ped = EXT_PEDIDOS.get(d.get('rid'))
                if ped:
                    ped[1] = d.get('r')
                    ped[0].set()
                cod = 204
            except (ValueError, AttributeError):
                cod = 400
            self.send_response(cod)
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        try:
            d = json.loads(self.rfile.read(min(n, 65536)) or b'{}')
            atualiza_versao(d)
            c = d.get('campo') if isinstance(d.get('campo'), dict) else None
            EXT.update(t=time.time(), video=d.get('video'), foco=d.get('foco'), campo=c, url=str(d.get('url') or '')[:400],
                       titulo=str(d.get('titulo') or '').replace('\t', ' ')[:120], carregando=bool(d.get('carregando')))
            cod = 204
        except (ValueError, AttributeError):
            cod = 400
        self.send_response(cod)
        self.send_header('Content-Length', '0')
        self.end_headers()


# ---------------------------------------------------------------- modo página (R4, 0.7)
EXT_PEDIDOS = {}                       # rid -> [Event, resposta]
_rid = itertools.count(1)
PAG = {'versao': 1, 'url': '', 'carregando': False, 'mudou': 0}
INTERACAO = [0.0]                      # último toque/tecla do tablet
CARREGOU = [0.0]                       # fim do último carregamento
PAGINAS = collections.OrderedDict()    # id -> {'m': mapa, 'n': pedaços, 'lad': {k: png}}
PAG_TRAVA = threading.Lock()
CAPT_TRAVA = threading.Lock()
_pid = itertools.count(1)
LADRILHO = 1024


def ext_pede(cmd, prazo):
    """Pedido à extensão com resposta (pelo fundo.js); None se ela não respondeu no prazo."""
    if not ext_viva():
        return None
    rid = next(_rid)
    ev = threading.Event()
    EXT_PEDIDOS[rid] = [ev, None]
    with EXT_COND:
        EXT_CMDS.append(dict(cmd, rid=rid))
        EXT_COND.notify_all()
    ev.wait(prazo)
    return EXT_PEDIDOS.pop(rid, [None, None])[1]


def atualiza_versao(d):
    """A página "mudou" para o modo página: endereço novo, fim de carregamento, ou mudança no documento logo depois de
    um toque/tecla do tablet (ou do carregamento). Mudança sozinha (anúncio, relógio) não refaz a página."""
    agora = time.time()
    url, carr, mud = str(d.get('url') or ''), bool(d.get('carregando')), int(d.get('mudou') or 0)
    if url != PAG['url']:
        PAG['url'] = url
        PAG['versao'] += 1
    if PAG['carregando'] and not carr:
        PAG['versao'] += 1
        CARREGOU[0] = agora
    PAG['carregando'] = carr
    if mud != PAG['mudou']:
        PAG['mudou'] = mud
        if agora - INTERACAO[0] < 4 or agora - CARREGOU[0] < 5:
            PAG['versao'] += 1


def comprime_png(png):
    """PNG da captura → PNG de paleta (texto nítido, sem pontilhado), bem menor para a Wi-Fi e o tablet."""
    from PIL import Image
    im = Image.open(io.BytesIO(png)).convert('RGB')
    q = im.quantize(colors=int(CFG['TELA_PAG_CORES']), method=Image.Quantize.FASTOCTREE, dither=Image.Dither.NONE)
    out = io.BytesIO()
    q.save(out, 'PNG', compress_level=7)
    return out.getvalue()


def faz_pagina(w, h):
    """Mapa da página atual (links, campos, botões) → texto para o tablet. None se a extensão não respondeu."""
    if w and h and (w & ~1, h & ~1) != (W, H):
        define_tamanho(w, h)
        time.sleep(0.5)   # o Firefox reflui a página no tamanho novo
    v = PAG['versao']
    m = ext_pede({'tipo': 'pg_mapa'}, 4)
    if not m or 'w' not in m:
        return None
    n = max(1, min(int(CFG['TELA_PAG_MAX']), -(-int(m['h']) // LADRILHO)))
    with PAG_TRAVA:
        pid = next(_pid)
        PAGINAS[pid] = {'m': m, 'n': n, 'lad': {}}
        while len(PAGINAS) > 3:
            PAGINAS.popitem(last=False)
    lw = int(round(m['vw'] * m['dpr']))
    linhas = [f'id={pid}', f'versao={v}', f'w={lw}', f'h={min(int(m["h"]), n * LADRILHO)}', f'h_total={int(m["h"])}',
              f'ladrilho={LADRILHO}', f'n={n}', f'sy={int(m.get("sy") or 0)}',
              'url=' + str(m.get('url', ''))[:500].replace('\n', ' '), 'titulo=' + str(m.get('titulo', ''))[:120].replace('\n', ' ')]
    for it in m.get('itens', [])[:1500]:
        try:
            tipo, x, y, iw, ih, href, multi = it
            linhas.append(f'l\t{tipo}\t{int(x)}\t{int(y)}\t{int(iw)}\t{int(ih)}\t{int(multi)}\t{str(href).replace(chr(9), " ")[:600]}')
        except (ValueError, TypeError):
            pass
    return '\n'.join(linhas) + '\n'


def faz_ladrilho(pid, k):
    with PAG_TRAVA:
        pg = PAGINAS.get(pid)
    if not pg or not 0 <= k < pg['n']:
        return None
    with CAPT_TRAVA:
        if k not in pg['lad']:
            m = pg['m']
            z = float(m.get('dpr') or 1)
            alt = min(LADRILHO, int(m['h']) - k * LADRILHO)
            if alt <= 0:
                return None
            r = ext_pede({'tipo': 'pg_ladrilho', 'y': k * LADRILHO / z, 'w': float(m['vw']), 'h': alt / z, 'escala': z}, 10)
            if not r or not r.get('png'):
                log('modo página: captura falhou', (r or {}).get('erro', 'sem resposta'))
                return None
            bruto = base64.b64decode(r['png'])
            pg['lad'][k] = comprime_png(bruto)
            ESTAT['pag_bytes'] = ESTAT.get('pag_bytes', 0) + len(pg['lad'][k])
        return pg['lad'][k]


def clica_pagina(x, y):
    """Toque no modo página (pixels do DOCUMENTO): rola a página para o ponto ficar na tela e clica de verdade."""
    t0 = time.time()
    r = ext_pede({'tipo': 'pg_rola', 'y': max(0, y - H // 3)}, 2)
    if not r or 'sy' not in r:
        log('modo página: rolagem sem resposta')
        return False
    vh = int(r.get('vh') or H)
    vy = y - int(r['sy'])
    if not 0 <= vy < vh:   # a página não rolou até lá (fim do documento, rolagem presa): tenta centrar
        r = ext_pede({'tipo': 'pg_rola', 'y': max(0, y - vh // 2)}, 2) or r
        vy = y - int(r.get('sy', 0))
        if not 0 <= vy < vh:
            log(f'modo página: ponto fora da tela (y={y} sy={r.get("sy")} vh={vh})')
            return False
    # 0.8: posição da área da página na tela (o clique é em pixels da tela; a janela pode não estar em 0,0)
    ox, oy = int(r.get('ox') or 0), int(r.get('oy') or 0)
    # tecla modificadora ou botão presos no X (gesto/atalho do ao vivo interrompido): com o Ctrl apertado o clique abria o
    # link numa aba nova, escondida (o navegador "não navegava"). Solta tudo antes de um clique limpo.
    INJ._xdo(['keyup', 'ctrl', 'shift', 'alt', 'super', 'mouseup', '1'])   # Ctrl preso = link numa aba nova escondida
    INJ._xdo(['mousemove', str(max(0, min(W - 1, ox + x))), str(max(0, min(H - 1, oy + vy))), 'click', '1'])
    log(f'modo página: clique {ox + x},{oy + vy} (rolagem {int((time.time() - t0) * 1000)} ms, tela {W}x{H}, vh {vh})')
    return True


def vigia_janela():
    """O navegador reiniciado (queda) nasce do tamanho do arquivo; isto corrige o que escapar."""
    while True:
        time.sleep(3)
        if CFG['TELA_MODO'] == 'real':
            with TAM_TRAVA:
                encaixa_navegador()


# ---------------------------------------------------------------- entrada (toques, teclas, navegação)
RE_TECLA = re.compile(r'^[A-Za-z0-9_+]{1,40}$')


class Injetor:
    """Converte o protocolo de texto em comandos do xdotool (um processo por lote, não por evento)."""

    def __init__(self):
        self.env = dict(os.environ, DISPLAY=CFG['TELA_DISPLAY'])
        self.real = CFG['TELA_MODO'] == 'real'

    def _xdo(self, args):
        if not self.real or not args:
            return
        try:
            subprocess.run(['xdotool'] + args, env=self.env, timeout=5,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        except (OSError, subprocess.TimeoutExpired) as e:
            log('xdotool:', e)

    @staticmethod
    def _xy(p):
        x, y = int(p[0]), int(p[1])
        return str(max(0, min(W - 1, x))), str(max(0, min(H - 1, y)))

    def lote(self, linhas):
        resp, xdo = [], []

        def descarrega():
            self._xdo(xdo)
            xdo.clear()

        for ln in linhas:
            if not ln:
                continue
            cmd, _, resto = ln.partition(' ')
            p = resto.split()
            if cmd in ('t', 'r', 'd', 'u', 'w', 'k', 's', 'T', 'E', 'n', 'v', 'a', 'f', 'P'):
                INTERACAO[0] = time.time()
            try:
                if cmd in ('t', 'r', 'd', 'm', 'u'):
                    x, y = self._xy(p)
                    xdo += ['mousemove', x, y]
                    if cmd == 't':   # 0.8: modificador preso (Ctrl) fazia o clique abrir o link numa aba nova, escondida
                        xdo = ['keyup', 'ctrl', 'shift', 'alt', 'super'] + xdo + ['click', '1']
                    elif cmd == 'r':
                        xdo += ['click', '3']
                    elif cmd == 'd':
                        xdo += ['mousedown', '1']
                    elif cmd == 'u':
                        xdo += ['mouseup', '1']
                elif cmd == 'w':   # w dx dy [x y]: dentes de roda, na posição do dedo (0.2)
                    dx, dy = int(p[0]), int(p[1])
                    if len(p) >= 4:
                        xdo += ['mousemove'] + list(self._xy(p[2:4]))
                    if dy:
                        xdo += ['click', '--repeat', str(min(abs(dy), 40)), '--delay', '4', '5' if dy > 0 else '4']
                    if dx:
                        xdo += ['click', '--repeat', str(min(abs(dx), 40)), '--delay', '4', '7' if dx > 0 else '6']
                elif cmd == 'k' and resto == 'BackSpace' and EXT['foco'] and ext_viva():
                    with EXT_COND:   # mesma fila do texto: a ordem letra/apagar se mantém
                        EXT_CMDS.append({'tipo': 'apaga'})
                        EXT_COND.notify_all()
                elif cmd == 'k':
                    if RE_TECLA.match(resto):
                        xdo += ['key', '--clearmodifiers', resto]
                elif cmd == 's':   # teclado remoto (tecla a tecla): pela extensão se houver campo em foco
                    if resto and not (EXT['foco'] and ext_texto(resto)):
                        xdo += ['type', '--delay', '12', '--', resto[:500]]
                elif cmd in ('T', 'E'):   # campo local do tablet (0.4): texto inteiro; E = texto + Enter
                    resto = resto.replace('\x1f', '\n')   # 0.6: quebra de linha do campo de várias linhas
                    if not ext_texto(resto, enter=cmd == 'E', substitui=True):   # campo local substitui o que havia
                        descarrega()
                        self._xdo(['type', '--delay', '12', '--', resto[:2000]])
                        if cmd == 'E':
                            self._xdo(['key', '--clearmodifiers', 'Return'])
                elif cmd in ('v', 'a', 'f'):   # 0.7: pela extensão (API de abas); sem ela, teclas
                    if ext_viva():
                        with EXT_COND:
                            EXT_CMDS.append({'tipo': 'nav', 'acao': {'v': 'voltar', 'a': 'avancar', 'f': 'recarregar'}[cmd]})
                            EXT_COND.notify_all()
                    else:
                        xdo += ['key', {'v': 'alt+Left', 'a': 'alt+Right', 'f': 'F5'}[cmd]]
                elif cmd == 'n':
                    descarrega()
                    navega(resto)
                elif cmd == 'P':   # modo página (0.7): toque em pixels do documento
                    descarrega()
                    clica_pagina(int(p[0]), int(p[1]))
                elif cmd == 'A':   # A celular|computador (19/12): versão dos sites; reabre o navegador se mudou
                    descarrega()
                    define_ua(resto.strip())
                elif cmd == 'i':
                    u, tit = pagina_atual()
                    resp.append(f'u {u}\t{tit}')
                    fresco = time.time() - EXT['t'] < 5
                    resp.append(f'f {(EXT["foco"] or "-") if fresco else "-"}')   # campo de texto em foco: texto|senha|-
                    c = EXT['campo'] if fresco and EXT['foco'] else None
                    if c:   # 0.6 (R1): posição do campo na tela, várias linhas?, dica e texto atual (\n → \x1f; senha: vazio)
                        resp.append(linha_campo(c))
                    resp.append(f'm {PERFIL[0]}')
                    resp.append(f'g {PAG["versao"]} {1 if PAG["carregando"] else 0}')   # 0.7: versão da página (modo página)
                    vd = EXT['video'] if fresco else None   # 0.7: vídeo tocando: 0 nenhum, 1 sem som, 2 com som (+ endereço direto)
                    resp.append(f'v {0 if not vd else 1 if vd.get("mudo") else 2} {str((vd or {}).get("src") or "")[:600]}'.rstrip())
                elif cmd == 'p':
                    resp.append(f'p {p[0]} {p[1]} {agora_us()}')
                elif cmd == 'c':
                    pede_chave()
                elif cmd == 'x':
                    inverte_marca()
                    resp.append(f'x {agora_us()} {int(MARCA["ligada"])}')
            except (ValueError, IndexError):
                resp.append(f'e comando inválido: {ln[:40]}')
        descarrega()
        return resp


def linha_campo(c):
    """F tipo x y w h multi\tdica\tvalor — o campo em foco para o campo local do tablet (R1)."""
    def n(k):
        try:
            return int(c.get(k) or 0)
        except (TypeError, ValueError):
            return 0
    tipo = 'senha' if c.get('tipo') == 'senha' else 'texto'
    valor = '' if tipo == 'senha' else str(c.get('valor') or '')[:4000]
    limpa = lambda t: t.replace('\t', ' ').replace('\r', '').replace('\n', '\x1f')
    return (f'F {tipo} {n("x")} {n("y")} {n("w")} {n("h")} {1 if c.get("multi") else 0}'
            f'\t{limpa(str(c.get("dica") or "")[:80])}\t{limpa(valor)}')


ARQ_UA = '/tmp/tela-ua'           # lido pelo sessao.sh ao (re)abrir o navegador: celular | computador
ARQ_REABRE = '/tmp/tela-reabre'   # endereço para o navegador reaberto (troca de user-agent não perde a página)


def define_ua(modo):
    """Chave do app (⚙ → Versão dos sites). O user-agent só vale com o navegador reaberto (user.js)."""
    if modo not in ('celular', 'computador') or CFG['TELA_MODO'] != 'real':
        return
    try:
        with open(ARQ_UA) as f:
            atual = f.read().strip()
    except OSError:
        atual = 'computador' if os.environ.get('TELA_UA') == 'desktop' else 'celular'
    if atual == modo:
        return
    with open(ARQ_UA, 'w') as f:
        f.write(modo + '\n')
    u, _ = pagina_atual()
    if u and re.match(r'^https?://', u):
        with open(ARQ_REABRE, 'w') as f:
            f.write(u + '\n')
    log(f'versão dos sites: {atual} → {modo}; reabrindo o navegador')
    # o laço do sessao.sh reabre em ~2 s com o user.js novo; SIGTERM fecha limpo (sem "restaurar sessão")
    subprocess.run(['pkill', '-TERM', '-x', 'firefox-esr' if CFG['TELA_NAVEGADOR'] == 'firefox' else 'chromium'], timeout=5)


def url_de(texto):
    t = texto.strip()
    if not t:
        return None
    if re.match(r'^https?://', t, re.I):
        u = t
    elif ' ' not in t and '.' in t:
        u = 'https://' + t
    else:
        u = 'https://html.duckduckgo.com/html/?q=' + urllib.parse.quote(t)
    if urllib.parse.urlsplit(u).scheme not in ('http', 'https'):   # nada de file:, chrome:, javascript:
        return None
    return u


def _cdp(caminho, metodo='GET'):
    req = urllib.request.Request(f'http://{CFG["TELA_CDP"]}{caminho}', method=metodo)
    with urllib.request.urlopen(req, timeout=3) as r:
        return r.read().decode('utf-8', 'replace')


def navega(texto):
    u = url_de(texto)
    if not u or CFG['TELA_MODO'] != 'real':
        return
    if CFG['TELA_NAVEGADOR'] == 'chromium':
        try:   # abre aba nova com o endereço e fecha as outras (quiosque = uma aba)
            antigas = [a['id'] for a in json.loads(_cdp('/json/list')) if a.get('type') == 'page']
            _cdp('/json/new?' + urllib.parse.quote(u, safe=':/?&=%#+,;@'), 'PUT')
            for i in antigas:
                _cdp('/json/close/' + i)
        except Exception as e:  # noqa: BLE001
            log('CDP:', e)
    else:
        # Firefox: manda o endereço para a instância que já roda (mesmo perfil). O user.js do sessao.sh liga
        # browser.link.open_newwindow.override.external = 1: abre na MESMA aba (quiosque = uma aba, sem barra de abas).
        env = dict(os.environ, DISPLAY=CFG['TELA_DISPLAY'])
        pr = subprocess.Popen([CFG['TELA_FIREFOX'], '--profile', CFG['TELA_PERFIL'], u], env=env,
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        def confere():   # plano B: se a instância remota não entregou em 5 s, digita na barra (Ctrl+L)
            try:
                pr.wait(5)
                return
            except subprocess.TimeoutExpired:
                pr.kill()
            log('navega: Firefox remoto não respondeu; usando Ctrl+L')
            subprocess.run(['xdotool', 'key', '--clearmodifiers', 'Escape', 'ctrl+l'], env=env, timeout=5)
            subprocess.run(['xdotool', 'type', '--delay', '2', '--', u], env=env, timeout=20)
            subprocess.run(['xdotool', 'key', 'Return'], env=env, timeout=5)
        threading.Thread(target=confere, daemon=True).start()


def lz4_bloco(d):
    """Descompacta um bloco LZ4 (sem quadro). Puro Python: o mozLz4 do Firefox é só isso."""
    out = bytearray(); i = 0; n = len(d)
    while i < n:
        tok = d[i]; i += 1
        lit = tok >> 4
        if lit == 15:
            while True:
                b = d[i]; i += 1; lit += b
                if b != 255:
                    break
        out += d[i:i + lit]; i += lit
        if i >= n:
            break
        off = d[i] | (d[i + 1] << 8); i += 2
        m = (tok & 15) + 4
        if (tok & 15) == 15:
            while True:
                b = d[i]; i += 1; m += b
                if b != 255:
                    break
        ini = len(out) - off
        if off <= 0 or ini < 0:
            raise ValueError('lz4: deslocamento inválido')
        for k in range(m):           # pode sobrepor (repetição): byte a byte
            out.append(out[ini + k])
    return bytes(out)


def mozlz4(caminho):
    with open(caminho, 'rb') as f:
        d = f.read()
    if d[:8] != b'mozLz40\0':
        raise ValueError('não é mozLz4')
    return lz4_bloco(d[12:])         # 8 de assinatura + 4 do tamanho original


_FF = {'t': 0.0, 'r': ('', '')}


def _firefox_atual():
    """URL e título da aba atual, lidos do arquivo de sessão (sem WebDriver/Marionette: os sites não veem um
    navegador "automatizado"). O user.js grava a sessão a cada 1 s."""
    if time.time() - _FF['t'] < 1.0:
        return _FF['r']
    _FF['t'] = time.time()
    try:
        s = json.loads(mozlz4(os.path.join(CFG['TELA_PERFIL'], 'sessionstore-backups', 'recovery.jsonlz4')))
        j = s['windows'][max(0, s.get('selectedWindow', 1) - 1)]
        a = j['tabs'][max(0, j.get('selected', 1) - 1)]
        e = a['entries'][max(0, a.get('index', len(a['entries'])) - 1)]
        _FF['r'] = (e.get('url', '')[:400], e.get('title', '').replace('\t', ' ')[:120])
    except Exception:  # noqa: BLE001  (arquivo ainda não existe, ou sendo trocado)
        pass
    return _FF['r']


def pagina_atual():
    if EXT['url'] and time.time() - EXT['t'] < 5:   # extensão do Brisa (0.4): mais rápida que o arquivo de sessão
        return EXT['url'], EXT['titulo']
    if CFG['TELA_MODO'] != 'real':
        return ('teste://', 'Padrão de teste') if CFG['TELA_MODO'] == 'teste' else ('', '')
    if CFG['TELA_NAVEGADOR'] != 'chromium':
        return _firefox_atual()
    try:
        for a in json.loads(_cdp('/json/list')):
            if a.get('type') == 'page':
                return a.get('url', '')[:400], a.get('title', '').replace('\t', ' ')[:120]
    except Exception:  # noqa: BLE001
        pass
    return '', ''


INJ = Injetor()


# ---------------------------------------------------------------- HTTP
class Tratador(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    server_version = 'brisa-tela/0.1'

    def log_message(self, fmt, *a):
        pass

    def setup(self):
        super().setup()
        # sem isto o Nagle segura a resposta do POST (cabeçalho e corpo saem em 2 pedaços): +40 ms no RTT
        self.connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    def _autoriza(self):
        q = urllib.parse.parse_qs(urllib.parse.urlsplit(self.path).query)
        dado = self.headers.get('X-Tela-Token') or self.headers.get('X-YT-Token') or (q.get('t') or [''])[0]
        if hmac.compare_digest(dado.encode(), TOKEN.encode()):
            return True
        self._texto(403, 'proibido\n')
        log('acesso negado de', self.client_address[0], self.headers.get('X-Real-IP', ''))
        return False

    def _texto(self, cod, txt):
        b = txt.encode()
        self.send_response(cod)
        self.send_header('Content-Type', 'text/plain; charset=utf-8')
        self.send_header('Content-Length', str(len(b)))
        self.send_header('Cache-Control', 'no-store')
        self.end_headers()
        self.wfile.write(b)

    def do_GET(self):
        rota = urllib.parse.urlsplit(self.path).path
        if not rota.startswith(PREF + '/') or not self._autoriza():
            if not rota.startswith(PREF + '/'):
                self._texto(404, 'não encontrado\n')
            return
        rota = rota[len(PREF):]
        q_ = urllib.parse.parse_qs(urllib.parse.urlsplit(self.path).query)
        if rota == '/fluxo':
            self._fluxo('btl')
        elif rota == '/ts' and CFG['TELA_TS'] == '1':
            self._fluxo('ts')
        elif rota == '/pagina':   # modo página (0.7): mapa; ?w=&h= = tamanho da área do tablet
            try:
                w, h = int(q_.get('w', ['0'])[0]), int(q_.get('h', ['0'])[0])
            except ValueError:
                w = h = 0
            t0 = time.time()
            txt = faz_pagina(w, h)
            if txt is None:
                self._texto(503, 'a página não respondeu\n')
            else:
                self._texto(200, txt + f'tempo_ms={int((time.time() - t0) * 1000)}\n')
        elif rota.startswith('/pagina/') and rota.endswith('.png'):
            try:
                _, _, pid, k = rota[:-4].split('/')
                png = faz_ladrilho(int(pid), int(k))
            except ValueError:
                png = None
            if png is None:
                self._texto(404, 'pedaço indisponível\n')
            else:
                self.send_response(200)
                self.send_header('Content-Type', 'image/png')
                self.send_header('Content-Length', str(len(png)))
                self.send_header('Cache-Control', 'no-store')
                self.end_headers()
                self.wfile.write(png)
        elif rota == '/leitura':
            try:
                txt = leitura()
            except Exception as e:  # noqa: BLE001
                log('leitura falhou:', type(e).__name__, e)
                txt = None
            if txt is None:
                self._texto(503, 'sem artigo\n')
            else:
                self._texto(200, txt)
        elif rota == '/leitura/img':
            png = leitura_img((q_.get('u') or [''])[0])
            if png is None:
                self._texto(404, 'imagem indisponível\n')
            else:
                self.send_response(200)
                self.send_header('Content-Type', 'image/png')
                self.send_header('Content-Length', str(len(png)))
                self.end_headers()
                self.wfile.write(png)
        elif rota == '/baixa':
            self._baixa((q_.get('u') or [''])[0])
        elif rota == '/video':
            try:
                t = max(0, int(float((q_.get('t') or ['0'])[0])))
            except ValueError:
                t = 0
            self._video((q_.get('u') or [''])[0], t)
        elif rota == '/estado':
            el = max(1e-3, time.time() - ESTAT['inicio'])
            u, tit = pagina_atual()
            esp = ESPECT['btl']
            self._texto(200, ' '.join(f'{k}={v}' for k, v in INFO.items()) +
                        f' kbps_video_medio={ESTAT["v_bytes"] * 8 / el / 1000:.0f} quadros={ESTAT["v_quadros"]}'
                        f' espectador={"sim" if esp else "nao"} descartes={esp.descartes if esp else 0}'
                        f' ao_vivo={"pausado" if PAUSA["pausado"] else "ligado"}'
                        f'\nurl={u}\ntitulo={tit}\nextensao={json.dumps({k: EXT[k] for k in ("video", "foco", "carregando")})}'
                        f' idade={time.time() - EXT["t"]:.1f}s\n')
        else:
            self._texto(404, 'não encontrado\n')

    def _baixa(self, u):
        """R3: documento baixado pelo servidor (o tablet não fala HTTPS moderno com todo site; cookies ficam no Firefox)."""
        if not _url_ok(u):
            return self._texto(400, 'endereço inválido\n')
        try:
            req = urllib.request.Request(u, headers={'User-Agent': UA_BAIXA})
            r = urllib.request.urlopen(req, timeout=20)
        except Exception as e:  # noqa: BLE001
            return self._texto(502, f'falhou: {type(e).__name__}\n')
        nome = ''
        cd = r.headers.get('Content-Disposition') or ''
        m = re.search(r'filename\*?=(?:UTF-8\'\')?"?([^";]+)', cd)
        if m:
            nome = urllib.parse.unquote(m.group(1))
        if not nome:
            nome = urllib.parse.unquote(os.path.basename(urllib.parse.urlsplit(r.geturl()).path)) or 'documento'
        nome = re.sub(r'[^\w.\- ]', '_', nome)[:120]
        tam = r.headers.get('Content-Length')
        if tam and int(tam) > MAX_BAIXA:
            return self._texto(413, 'grande demais\n')
        self.send_response(200)
        self.send_header('Content-Type', r.headers.get('Content-Type') or 'application/octet-stream')
        self.send_header('X-Nome', urllib.parse.quote(nome))
        if tam:
            self.send_header('Content-Length', tam)
        self.send_header('Connection', 'close')
        self.end_headers()
        total = 0
        try:
            while total < MAX_BAIXA:
                b = r.read(65536)
                if not b:
                    break
                self.wfile.write(b); total += len(b)
        except OSError:
            pass
        log(f'baixa: {total // 1024} KB')

    def _video(self, u, t):
        """R3: vídeo direto (mp4/webm/...) → H.264 Constrained Baseline ≤ 480p + AAC em Matroska, como o Brisa YT."""
        if not _url_ok(u):
            return self._texto(400, 'endereço inválido\n')
        dur = 0
        try:
            o = subprocess.run(['ffprobe', '-v', 'quiet', '-user_agent', UA_BAIXA, '-show_entries', 'format=duration',
                                '-of', 'csv=p=0', u], capture_output=True, text=True, timeout=20)
            dur = int(float(o.stdout.strip() or 0))
        except (subprocess.TimeoutExpired, ValueError):
            pass
        cmd = ['nice', '-n', '5', 'ffmpeg', '-v', 'error', '-user_agent', UA_BAIXA, '-ss', str(t), '-i', u,
               '-map', '0:v:0?', '-map', '0:a:0?', '-c:v', 'libx264', '-preset', 'veryfast', '-tune', 'zerolatency',
               '-profile:v', 'baseline', '-level', '3.0', '-pix_fmt', 'yuv420p',
               '-vf', 'scale=-2:min(480\\,ih)', '-r', '25', '-g', '50', '-b:v', '700k', '-maxrate', '900k', '-bufsize', '1400k',
               '-c:a', 'aac', '-ac', '2', '-ar', '44100', '-b:a', '96k', '-f', 'matroska', 'pipe:1']
        p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        self.send_response(200)
        self.send_header('Content-Type', 'video/x-matroska')
        if dur:
            self.send_header('X-Duracao', str(dur))
        self.send_header('Connection', 'close')
        self.end_headers()
        try:
            while True:
                b = p.stdout.read(32768)
                if not b:
                    break
                self.wfile.write(b)
        except OSError:
            pass
        finally:
            p.kill(); p.wait()

    def do_POST(self):
        rota = urllib.parse.urlsplit(self.path).path
        n = int(self.headers.get('Content-Length') or 0)
        corpo = self.rfile.read(min(n, 65536)) if n > 0 else b''
        if rota != PREF + '/e':
            self._texto(404, 'não encontrado\n')
            return
        if not self._autoriza():
            return
        linhas = corpo.decode('utf-8', 'replace').splitlines()[:200]
        self._texto(200, ''.join(r + '\n' for r in INJ.lote(linhas)))

    def _fluxo(self, formato):
        q = urllib.parse.parse_qs(urllib.parse.urlsplit(self.path).query)
        try:
            if 'w' in q and 'h' in q:
                define_tamanho(int(q['w'][0]), int(q['h'][0]))
        except ValueError:
            pass
        ao_vivo_retoma()   # pausado sem espectador: religa a captura e a codificação
        esp = Espectador(formato)
        with ESPECT_TRAVA:
            velho, ESPECT[formato] = ESPECT[formato], esp
        if velho:
            velho.encerra()
        self.close_connection = True
        self.send_response(200)
        self.send_header('Content-Type', 'application/x-brisa-tela' if formato == 'btl' else 'video/mp2t')
        self.send_header('Cache-Control', 'no-store')
        self.send_header('X-Accel-Buffering', 'no')    # nginx: não segurar o fluxo
        self.send_header('Connection', 'close')
        self.end_headers()
        s = self.connection
        s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 64 * 1024)   # fila no Python, onde dá para medir
        log('espectador', formato, 'conectou:', self.client_address[0], self.headers.get('X-Real-IP', ''))
        pede_chave()
        try:
            if formato == 'btl':
                info = ' '.join(f'{k}={v}' for k, v in INFO.items()).encode()
                s.sendall(struct.pack('>cBHIQ', b'I', 0, 0, len(info), agora_us()) + info)
            while esp.vivo:
                p = esp.tira(1.0)
                if p is None:
                    if formato == 'btl':
                        s.sendall(struct.pack('>cBHIQ', b'K', 0, 0, 0, agora_us()))
                    continue
                tipo, flags, ts, dados = p
                if formato == 'btl':
                    s.sendall(struct.pack('>cBHIQ', tipo.encode(), flags, 0, len(dados), ts) + dados)
                else:
                    s.sendall(dados)
        except OSError as e:
            log('espectador', formato, 'saiu:', e, f'(fila {len(esp.fila)}, descartes {esp.descartes})')
        finally:
            esp.encerra()
            with ESPECT_TRAVA:
                if ESPECT[formato] is esp:
                    ESPECT[formato] = None


class Servidor(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


# ---------------- R2/R3 (0.8): leitura e despacho ----------------
UA_BAIXA = 'Mozilla/5.0 (X11; Linux x86_64; rv:128.0) Gecko/20100101 Firefox/128.0'
LEIT_LARG = int(os.environ.get('TELA_LEIT_LARG', '480'))
MAX_BAIXA = 200 * 1024 * 1024


def _url_ok(u):
    return urllib.parse.urlsplit(u).scheme in ('http', 'https')


def _blocos(corpo):
    """Linhas do formato do modo leitura (h/p/l/i) a partir de um elemento lxml; devolve (linhas, nº de letras)."""
    linhas, letras = [], 0
    limpa = lambda t: ' '.join(t.split())  # noqa: E731
    for el in corpo.iter():
        tag = el.tag if isinstance(el.tag, str) else ''
        t = ''
        if tag in ('h1', 'h2', 'h3', 'h4'):
            t = limpa(el.text_content())
            if t:
                linhas.append('h ' + t)
        elif tag == 'p' or (tag in ('pre', 'blockquote') and not el.xpath('.//p')):
            t = limpa(el.text_content())
            if t:
                linhas.append('p ' + t)
        elif tag == 'li' and not el.xpath('.//p'):
            t = limpa(el.text_content())
            if t:
                linhas.append('l ' + t)
        elif tag == 'img':
            src = el.get('src') or el.get('data-src') or ''
            if _url_ok(src):
                linhas.append('i ' + src)
        letras += len(t)
    return linhas, letras


def leitura():
    """Artigo da página atual: "titulo=...", "url=...", depois blocos: "h <texto>" título de seção,
    "p <texto>" parágrafo, "i <url>" imagem, "l <texto>" item de lista. None = sem página / extensão parada.
    Readability primeiro; se ele pegar pouco (Wikipédia móvel com seções recolhidas, por exemplo), usa todos os
    parágrafos da área principal (main/article/#bodyContent), sem menus, rodapé e barras laterais."""
    r = ext_pede({'tipo': 'pg_html'}, 6)
    if not r or not r.get('html'):
        return None
    try:
        from readability import Document
        import lxml.html
    except ImportError:
        log('leitura: falta python3-readability')
        return None
    base = r.get('url') or ''
    doc = Document(r['html'], url=base)
    corpo = lxml.html.fromstring(doc.summary(html_partial=True))
    corpo.make_links_absolute(base)
    linhas, letras = _blocos(corpo)
    tudo = lxml.html.fromstring(r['html'])
    tudo.make_links_absolute(base)
    for ruim in tudo.xpath('//nav|//header|//footer|//aside|//script|//style|//noscript|//form|//*[@role="navigation"]'
                           '|//*[contains(@class,"navbox")]|//*[contains(@class,"reflist")]|//*[@id="footer"]'):
        if ruim.getparent() is not None:
            ruim.getparent().remove(ruim)
    for cam in ('//main', '//article', '//*[@role="main"]', '//*[@id="bodyContent"]', '//*[@id="content"]', '//body'):
        achou = tudo.xpath(cam)
        if achou:
            l2, n2 = _blocos(achou[0])
            if n2 > 2 * letras and n2 > 600:
                log(f'leitura: Readability pegou pouco ({letras} letras); área principal ({n2})')
                linhas, letras = l2, n2
            break
    cab = [f"titulo={(doc.short_title() or r.get('titulo') or '').strip()}", f"url={base}"]
    return '\n'.join(cab + linhas) + '\n'


def leitura_img(u):
    if not _url_ok(u):
        return None
    try:
        req = urllib.request.Request(u, headers={'User-Agent': UA_BAIXA})
        with urllib.request.urlopen(req, timeout=15) as r:
            dado = r.read(15 * 1024 * 1024)
        from PIL import Image
        im = Image.open(io.BytesIO(dado))
        im.thumbnail((LEIT_LARG, LEIT_LARG * 3))
        im = im.convert('RGB').quantize(colors=128, method=Image.Quantize.FASTOCTREE, dither=Image.Dither.NONE)
        o = io.BytesIO(); im.save(o, 'PNG', optimize=True)
        return o.getvalue()
    except Exception as e:  # noqa: BLE001
        log('leitura: imagem falhou:', type(e).__name__)
        return None


def main():
    Gst.init(None)
    define_tamanho(W, H)
    threading.Thread(target=vigia_janela, daemon=True).start()
    threading.Thread(target=vigia_perfil, daemon=True).start()
    threading.Thread(target=vigia_pausa, daemon=True).start()
    eh, _, ep = CFG['TELA_EXT_ESCUTA'].rpartition(':')
    ext = Servidor((eh or '127.0.0.1', int(ep)), TratadorExt)
    threading.Thread(target=ext.serve_forever, daemon=True).start()
    host, _, porta = CFG['TELA_ESCUTA'].rpartition(':')
    srv = Servidor((host or '127.0.0.1', int(porta)), Tratador)
    log(f'brisa-tela-servidor em {CFG["TELA_ESCUTA"]}{PREF}/  {INFO}')
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        PIPE.set_state(Gst.State.NULL)


if __name__ == '__main__':
    main()
