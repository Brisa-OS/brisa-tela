# brisa-tela-servidor (Brisa Tela Remota). Construído pelo instalar-ubuntu.sh (docker compose build).
# 0.6 (23/12, Navegador): Pillow (página em PNG de paleta), readability-lxml (modo leitura), ffmpeg (vídeo de link direto).
# Debian 13 + Xvfb + Firefox ESR (padrão; Chromium opcional) + PulseAudio + GStreamer (x264enc no -ugly, opusenc no -base) + xdotool.
FROM debian:trixie-slim
ENV DEBIAN_FRONTEND=noninteractive LANG=C.UTF-8
RUN apt-get update && apt-get install -y --no-install-recommends \
        tini xvfb x11-utils x11-xserver-utils xdotool dbus pulseaudio pulseaudio-utils firefox-esr \
        python3 python3-gi gir1.2-gstreamer-1.0 \
        gstreamer1.0-plugins-base gstreamer1.0-plugins-good gstreamer1.0-plugins-bad \
        gstreamer1.0-plugins-ugly gstreamer1.0-x gstreamer1.0-pulseaudio gstreamer1.0-libav \
        fonts-dejavu-core fonts-liberation fonts-noto-color-emoji fonts-noto-core fonts-wqy-microhei ca-certificates curl \
        webext-ublock-origin-firefox x11vnc \
        python3-pil python3-readability python3-lxml ffmpeg \
    && rm -rf /var/lib/apt/lists/* \
    && useradd -m -u 1000 tela \
    && install -d -o tela -g tela -m 700 /home/tela/perfil   # o volume "perfil" herda o dono (senão nasce do root e o Firefox não grava)
COPY extensao/ /tmp/extensao/
# extensão do Brisa (vídeo leve, vídeo tocando, campo em foco) instalada à força pela política do Firefox
RUN mkdir -p /app && python3 -c "import zipfile; z = zipfile.ZipFile('/app/brisa-tela.xpi', 'w', zipfile.ZIP_DEFLATED); [z.write('/tmp/extensao/' + f, f) for f in ('manifest.json', 'conteudo.js', 'fundo.js')]; z.close()" \
    && install -D -m 644 /tmp/extensao/policies.json /etc/firefox/policies/policies.json \
    && install -D -m 644 /tmp/extensao/policies.json /usr/lib/firefox-esr/distribution/policies.json \
    && rm -rf /tmp/extensao
COPY tela-servidor.py sessao.sh /app/
COPY teste/ /app/teste/
USER tela
WORKDIR /home/tela
ENV TELA_ESCUTA=0.0.0.0:8095 TELA_NAVEGADOR=firefox TELA_SEM_SANDBOX=0 TELA_PERFIL=/home/tela/perfil
EXPOSE 8095
ENTRYPOINT ["/usr/bin/tini", "--"]
CMD ["/app/sessao.sh"]
