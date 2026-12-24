#!/bin/bash
# sessao.sh — sobe a sessão gráfica virtual do Brisa Tela Remota e o servidor (contêiner ou VM Debian).
#   Xvfb (tela do tamanho pedido) + PulseAudio só com o sink nulo "tela" + navegador em modo quiosque
#   (reiniciado se cair) + tela-servidor.py (em primeiro plano; se ele cair, o contêiner reinicia).
# Variáveis: as do tela-servidor.py (TELA_TOKEN, TELA_LARG, TELA_ALT...) e mais
#   TELA_INICIO   página inicial (padrão: busca do DuckDuckGo em HTML, leve)
#   TELA_PERFIL   pasta do perfil do navegador (cookies e logins persistem; volume no compose)
#   TELA_UA       user-agent (vazio = Firefox de celular, padrão desde 18/12; "desktop" = o do navegador; outro = esse texto)
#   TELA_SEM_SANDBOX=1  navegador sem sandbox (só se o Docker recusar o sandbox; o contêiner isola)
#   TELA_NAVEGADOR=firefox (padrão, Firefox ESR) | chromium
set -u
AQUI=$(cd "$(dirname "$0")" && pwd)
: "${TELA_DISPLAY:=:99}" "${TELA_LARG:=800}" "${TELA_ALT:=366}" "${TELA_MAX:=1280x800}" "${TELA_NAVEGADOR:=firefox}"
: "${TELA_INICIO:=https://html.duckduckgo.com/html/}" "${TELA_PERFIL:=$HOME/perfil}" "${TELA_UA:=}" "${TELA_SEM_SANDBOX:=0}"
export DISPLAY=$TELA_DISPLAY TELA_DISPLAY TELA_LARG TELA_ALT TELA_NAVEGADOR TELA_PERFIL
export XDG_RUNTIME_DIR=${XDG_RUNTIME_DIR:-/tmp/xdg-$(id -u)}; mkdir -p "$XDG_RUNTIME_DIR" "$TELA_PERFIL"; chmod 700 "$XDG_RUNTIME_DIR"
# sobras de um contêiner REINICIADO sem recriar (reboot do host, 21/12: laço de reinício): trava do Xvfb e pid do
# PulseAudio velhos no /tmp impedem os dois de subir ("Daemon already running", "Could not open X display")
n=${DISPLAY#:}; rm -f "/tmp/.X$n-lock" "/tmp/.X11-unix/X$n"; rm -rf "$XDG_RUNTIME_DIR/pulse"

# barramento D-Bus da sessão (16/12): o Firefox usa D-Bus para receber endereços de uma 2ª chamada
# ("firefox-esr --profile P URL"); sem ele a 2ª instância trava em "Firefox is already running".
if command -v dbus-daemon >/dev/null; then
    DBUS_SESSION_BUS_ADDRESS=$(dbus-daemon --session --fork --print-address=1) && export DBUS_SESSION_BUS_ADDRESS
fi

# a tela nasce no tamanho MÁXIMO; o tela-servidor.py escolhe o modo (RandR) do tamanho que o tablet pede
Xvfb "$DISPLAY" -screen 0 "${TELA_MAX}x24" -nolisten tcp -noreset -dpi 96 >/dev/null 2>&1 &
for _ in $(seq 50); do xdpyinfo >/dev/null 2>&1 && break; sleep 0.1; done

pulseaudio --daemonize=no --exit-idle-time=-1 -n --log-target=stderr --log-level=error \
    --load="module-native-protocol-unix" \
    --load="module-null-sink sink_name=tela rate=48000 channels=2 sink_properties=device.description=Tela" \
    --load="module-always-sink" &
for _ in $(seq 50); do pactl info >/dev/null 2>&1 && break; sleep 0.1; done
pactl set-default-sink tela 2>/dev/null
export PULSE_SINK=tela

navegador() {
    # 19/12: chave "Versão dos sites" do app (comando A → /tmp/tela-ua) vale sobre o TELA_UA do ambiente
    local m="" ini="$TELA_INICIO"
    [ -r /tmp/tela-ua ] && read -r m < /tmp/tela-ua
    case "$m" in computador) TELA_UA=desktop ;; celular) TELA_UA="" ;; esac
    [ -r /tmp/tela-reabre ] && { read -r ini < /tmp/tela-reabre; rm -f /tmp/tela-reabre; }
    if [ "$TELA_NAVEGADOR" = chromium ]; then
        local extra=()
        [ "$TELA_SEM_SANDBOX" = 1 ] && extra+=(--no-sandbox)
        [ -n "$TELA_UA" ] && extra+=("--user-agent=$TELA_UA")
        chromium --kiosk --no-first-run --no-default-browser-check --noerrdialogs --password-store=basic \
            --user-data-dir="$TELA_PERFIL" --window-position=0,0 --window-size="$TELA_LARG,$TELA_ALT" \
            --force-device-scale-factor=1 --disable-smooth-scrolling --overscroll-history-navigation=0 \
            --autoplay-policy=no-user-gesture-required --disable-features=Translate,MediaRouter,DialMediaRouteProvider \
            --disable-dev-shm-usage --disable-gpu --hide-crash-restore-bubble --disable-session-crashed-bubble \
            --remote-debugging-port=9222 "${extra[@]}" "$ini"
    else
        # Firefox ESR (padrão desde 16/12). user.js reescrito a cada início (antes: ">>" crescia a cada reinício).
        FF_VER=$("${TELA_FIREFOX:-firefox-esr}" --version 2>/dev/null | sed -n 's/.* \([0-9]\+\)\..*/\1/p')
        {
            echo 'user_pref("browser.sessionstore.interval", 1000);'              # URL/título para o tela-servidor
            echo 'user_pref("browser.link.open_newwindow.override.external", 1);' # endereço novo na MESMA aba
            echo 'user_pref("browser.link.open_newwindow", 1);'                   # links "nova janela" também
            echo 'user_pref("browser.link.open_newwindow.restriction", 0);'       # 18/12: window.open() também (2ª janela tapava a 1ª)
            echo 'user_pref("browser.shell.checkDefaultBrowser", false);'
            echo 'user_pref("browser.aboutwelcome.enabled", false);'
            echo 'user_pref("browser.startup.homepage_override.mstone", "ignore");'
            echo 'user_pref("browser.sessionstore.resume_from_crash", true);'
            echo 'user_pref("browser.sessionstore.max_resumed_crashes", 2);'
            echo 'user_pref("app.update.auto", false);'                            # atualiza pela imagem (apt)
            echo 'user_pref("datareporting.policy.dataSubmissionEnabled", false);'
            echo 'user_pref("toolkit.telemetry.enabled", false);'
            echo 'user_pref("extensions.pocket.enabled", false);'
            echo 'user_pref("general.smoothScroll", false);'                       # rolagem seca = menos quadros
            echo 'user_pref("mousewheel.default.delta_multiplier_y", 34);'          # 1 dente = ~1 linha: rolagem fina pelo dedo (0.2)
            echo 'user_pref("mousewheel.default.delta_multiplier_x", 34);'
            echo 'user_pref("browser.zoom.siteSpecific", true);'                    # zoom (−/+ do tablet) lembrado por site
            echo 'user_pref("media.av1.enabled", false);'                           # sem AV1 nem VP9 no MSE: o YouTube manda H.264,
            echo 'user_pref("media.mediasource.vp9.enabled", false);'               # leve de decodificar (17/12: vídeo 4K60 dava erro)
            echo 'user_pref("extensions.autoDisableScopes", 0);'                    # uBlock Origin do Debian (escopo do sistema) ligado
            echo 'user_pref("extensions.enabledScopes", 15);'
            echo 'user_pref("xpinstall.signatures.required", false);'              # extensão do Brisa (não assinada; o ESR permite)
            echo 'user_pref("ui.prefersReducedMotion", 1);'
            echo 'user_pref("media.autoplay.default", 0);'
            echo 'user_pref("dom.ipc.processCount", 2);'                           # menos RAM
            echo 'user_pref("layers.acceleration.disabled", true);'
            echo 'user_pref("signon.rememberSignons", true);'
            # 18/12 (Alan): sites na versão de CELULAR por padrão (páginas mais leves, menos anúncio, layout para 800 px).
            # TELA_UA=desktop volta ao user-agent do Firefox; outro texto = user-agent próprio.
            case "$TELA_UA" in
              desktop) ;;
              "") printf 'user_pref("general.useragent.override", "%s");\n' "Mozilla/5.0 (Android 14; Mobile; rv:${FF_VER:-140}.0) Gecko/${FF_VER:-140}.0 Firefox/${FF_VER:-140}.0"
                  echo 'user_pref("dom.w3c_touch_events.enabled", 1);' ;;          # sites de celular esperam toque
              *) printf 'user_pref("general.useragent.override", "%s");\n' "$TELA_UA" ;;
            esac
        } > "$TELA_PERFIL/user.js"
        rm -f "$TELA_PERFIL/lock" "$TELA_PERFIL/.parentlock"                     # sobra de um contêiner morto
        [ "$TELA_SEM_SANDBOX" = 1 ] && export MOZ_DISABLE_CONTENT_SANDBOX=1
        local w=$TELA_LARG h=$TELA_ALT
        [ -r /tmp/tela-tamanho ] && read -r w h < /tmp/tela-tamanho
        "${TELA_FIREFOX:-firefox-esr}" --kiosk --profile "$TELA_PERFIL" --width "$w" --height "$h" "$ini"
    fi
}
( while :; do navegador >>/tmp/navegador.log 2>&1; echo "== navegador saiu ($?) $(date)" >>/tmp/navegador.log; sleep 2; done ) &   # log em /tmp do contêiner (some ao reiniciar)

exec python3 "$AQUI/tela-servidor.py"
