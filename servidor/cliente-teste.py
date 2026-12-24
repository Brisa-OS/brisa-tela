#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
cliente-teste.py — cliente de MEDIÇÃO do Brisa Tela Remota (roda no notebook; não toca som nem abre janela).

Faz o mesmo que o app "tela" do tablet, sem a parte gráfica:
  - abre GET <base>/fluxo, lê o formato BTL1, decodifica o H.264 (openh264dec ou avdec_h264) e o Opus (opusdec);
  - acerta o relógio com o servidor por "p" (ping) no canal de entrada (POST <base>/e, conexão mantida);
  - a cada ~1,2 s manda "x" (MARCA) e mede quanto tempo leva até o quadrado preto do canto aparecer/sumir no quadro
    DECODIFICADO = latência "toque → imagem" (sem a tela do tablet e sem o touch);
  - mede também captura → quadro decodificado (carimbo do servidor), banda, qps e CPU deste processo.

Uso:  cliente-teste.py http://127.0.0.1:8095/tela TOKEN SEGUNDOS
"""
import http.client
import os
import socket
import statistics
import struct
import sys
import threading
import time
import urllib.parse

import gi
gi.require_version('Gst', '1.0')
from gi.repository import Gst  # noqa: E402


def agora_us():
    return time.monotonic_ns() // 1000


base, token, dur = sys.argv[1].rstrip('/'), sys.argv[2], float(sys.argv[3])
u = urllib.parse.urlsplit(base)
HOST, PORTA, PREF = u.hostname, u.port or 80, u.path

Gst.init(None)
dec = 'openh264dec' if Gst.ElementFactory.find('openh264dec') else 'avdec_h264'
vpipe = Gst.parse_launch(
    'appsrc name=src is-live=true format=time do-timestamp=false '
    'caps=video/x-h264,stream-format=byte-stream,alignment=au '
    f'! h264parse ! {dec} ! video/x-raw,format=I420 ! appsink name=sai emit-signals=true sync=false')
apipe = Gst.parse_launch(
    'appsrc name=src format=time caps=audio/x-opus,channel-mapping-family=0,channels=2,rate=48000 '
    '! opusdec ! fakesink sync=false')
vsrc, asrc = vpipe.get_by_name('src'), apipe.get_by_name('src')

E = {'offset': 0, 'rtt': [], 'lat_dec': [], 'marca': [], 'v_bytes': 0, 'a_bytes': 0, 'quadros': 0,
     'chaves': 0, 'marca_env': None, 'marca_estado': None, 'info': '', 'desc': 0}
W = [0]


def novo_quadro(sink):
    s = sink.emit('pull-sample')
    b = s.get_buffer()
    agora = agora_us()
    ts = b.pts // 1000
    E['lat_dec'].append((agora + E['offset']) - ts)
    E['quadros'] += 1
    ok, m = b.map(Gst.MapFlags.READ)
    if ok:
        w = (W[0] + 3) & ~3              # passo da linha Y em I420 no GStreamer (múltiplo de 4)
        y = m.data[12 * w + 12]          # luma no meio do quadrado da MARCA (24x24 preto no canto)
        ref = m.data[40 * w + 12]        # mesma coluna, fora da marca (as barras do padrão são verticais)
        b.unmap(m)
        estado = y < 40 and ref - y > 50
        if E['marca_env'] is not None and estado != E['marca_estado']:
            E['marca'].append(agora - E['marca_env'])
            E['marca_env'] = None
        E['marca_estado'] = estado
    return Gst.FlowReturn.OK


vpipe.get_by_name('sai').connect('new-sample', novo_quadro)
vpipe.set_state(Gst.State.PLAYING)
apipe.set_state(Gst.State.PLAYING)


def le_exato(f, n):
    b = f.read(n)
    if len(b) != n:
        raise EOFError
    return b


def fluxo():
    s = socket.create_connection((HOST, PORTA), timeout=5)
    s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    s.sendall(f'GET {PREF}/fluxo HTTP/1.0\r\nHost: {HOST}\r\nX-Tela-Token: {token}\r\n\r\n'.encode())
    f = s.makefile('rb')
    if b' 200 ' not in f.readline():
        sys.exit('fluxo recusado')
    while f.readline() not in (b'\r\n', b''):
        pass
    while not PARAR.is_set():
        tipo, flags, _, n, ts = struct.unpack('>cBHIQ', le_exato(f, 16))
        dados = le_exato(f, n) if n else b''
        if tipo == b'I':
            E['info'] = dados.decode()
            kv = dict(p.split('=', 1) for p in E['info'].split())
            W[0] = int(kv['w'])
        elif tipo == b'V':
            E['v_bytes'] += n
            E['chaves'] += flags & 1
            buf = Gst.Buffer.new_wrapped(dados)
            buf.pts = ts * 1000
            vsrc.emit('push-buffer', buf)
        elif tipo == b'A':
            E['a_bytes'] += n
            buf = Gst.Buffer.new_wrapped(dados)
            buf.pts = ts * 1000
            asrc.emit('push-buffer', buf)
    s.close()


def comandos():
    c = http.client.HTTPConnection(HOST, PORTA, timeout=5)

    def post(txt):
        c.request('POST', PREF + '/e', body=txt.encode(), headers={'X-Tela-Token': token})
        return c.getresponse().read().decode()

    # relógio: 10 pings, fica com o de menor RTT
    melhor = None
    for i in range(10):
        t0 = agora_us()
        r = post(f'p {i} {t0}\n').split()
        t1 = agora_us()
        rtt = t1 - t0
        E['rtt'].append(rtt)
        if melhor is None or rtt < melhor[0]:
            melhor = (rtt, int(r[3]) - (t0 + t1) // 2)
        time.sleep(0.05)
    E['offset'] = melhor[1]
    time.sleep(1.0)
    while not PARAR.is_set():
        if E['marca_env'] is None and E['marca_estado'] is not None:
            E['marca_env'] = agora_us()
            post('x\n')
        t0 = agora_us()
        post(f'p 99 {t0}\n')
        E['rtt'].append(agora_us() - t0)
        PARAR.wait(1.2)


PARAR = threading.Event()
cpu0 = os.times()
t_ini = time.time()
th = [threading.Thread(target=fluxo, daemon=True), threading.Thread(target=comandos, daemon=True)]
for t in th:
    t.start()
PARAR.wait(dur)
PARAR.set()
el = time.time() - t_ini
cpu1 = os.times()
vpipe.set_state(Gst.State.NULL)
apipe.set_state(Gst.State.NULL)


def resumo(v):
    if not v:
        return 'sem amostras'
    v = sorted(v)
    return (f'mediana {statistics.median(v) / 1000:.0f} ms, p95 {v[int(len(v) * 0.95) - 1] / 1000:.0f} ms, '
            f'mín {v[0] / 1000:.0f} ms, máx {v[-1] / 1000:.0f} ms (n={len(v)})')


lat = E['lat_dec'][int(len(E['lat_dec']) * 0.1):]   # descarta o arranque
print(f'info do servidor: {E["info"]}')
print(f'decodificador: {dec}; duração {el:.1f} s; quadros {E["quadros"]} ({E["quadros"] / el:.1f} qps), '
      f'quadros-chave {E["chaves"]}')
print(f'banda: vídeo {E["v_bytes"] * 8 / el / 1000:.0f} kbit/s, áudio {E["a_bytes"] * 8 / el / 1000:.0f} kbit/s')
print(f'RTT do canal de entrada (POST): {resumo(E["rtt"])}')
print(f'captura → quadro decodificado: {resumo(lat)}')
print(f'MARCA (comando "x" → quadro decodificado): {resumo(E["marca"])}')
print(f'CPU do cliente de teste: {(cpu1.user + cpu1.system - cpu0.user - cpu0.system) / el * 100:.0f}% de um núcleo')
