#!/bin/bash
# prototipo-mede.sh — mede o Brisa Tela Remota em loopback no notebook, com carga baixa (nice 15) e curto.
# Usa o MODO TESTE do servidor (padrão de vídeo + tique de áudio; não precisa de Xvfb nem navegador) e o
# cliente-teste.py (decodifica sem abrir janela nem tocar som). Encerra tudo no fim.
#   projetos/brisa-tela/servidor/prototipo-mede.sh [SEGUNDOS] [CENÁRIOS]   (padrão: 20 s por cenário, ABC)
# Log em logs/tela-remota-AAAAMMDD-HHMM.log
set -u
AQUI=$(cd "$(dirname "$0")" && pwd)
RAIZ=$(cd "$AQUI/../.." && pwd)
SEG=${1:-20}
LOG="$RAIZ/logs/tela-remota-$(date +%Y%m%d-%H%M).log"
TMPD=${TMPDIR:-/tmp}/tela-mede.$$; mkdir -p "$TMPD"
TOKEN=$(head -c 24 /dev/urandom | od -An -tx1 | tr -d ' \n')   # descartável, só para este teste
PORTA=18095
trap 'kill $SRV 2>/dev/null; wait 2>/dev/null; rm -rf "$TMPD"' EXIT

cenario() {   # nome LARG ALT QPS KBPS TESTE CODIF
    echo "=== cenário $1: ${2}x${3} ${4} qps ${5} kbit/s, conteúdo '$6', codificador $7 ===" | tee -a "$LOG"
    TELA_TOKEN=$TOKEN TELA_MODO=teste TELA_TESTE=$6 TELA_LARG=$2 TELA_ALT=$3 TELA_QPS=$4 TELA_KBPS=$5 \
    TELA_CODIF=$7 TELA_ESCUTA=127.0.0.1:$PORTA nice -n 15 python3 "$AQUI/tela-servidor.py" 2>"$TMPD/srv.err" &
    SRV=$!
    for i in $(seq 50); do curl -s -o /dev/null "http://127.0.0.1:$PORTA/tela/estado?t=$TOKEN" && break; sleep 0.1; done
    read -r _ _ _ _ _ _ _ _ _ _ _ _ _ u0 s0 _ < "/proc/$SRV/stat"
    nice -n 15 python3 "$AQUI/cliente-teste.py" "http://127.0.0.1:$PORTA/tela" "$TOKEN" "$SEG" 2>&1 | tee -a "$LOG"
    read -r _ _ _ _ _ _ _ _ _ _ _ _ _ u1 s1 _ < "/proc/$SRV/stat"
    HZ=$(getconf CLK_TCK)
    echo "CPU do servidor (captura+codificação+HTTP): $(( (u1 + s1 - u0 - s0) * 100 / HZ / SEG ))% de um núcleo (aprox., inclui o arranque)" | tee -a "$LOG"
    curl -s "http://127.0.0.1:$PORTA/tela/estado?t=$TOKEN" | head -1 | tee -a "$LOG"
    kill $SRV; wait $SRV 2>/dev/null
    grep -v "^\s*$" "$TMPD/srv.err" | grep -iv "pipeline:" | tail -3 >> "$LOG"
    echo | tee -a "$LOG"
}
echo "Brisa Tela Remota — medição em loopback, $(date '+%d/%m/%Y %H:%M'), carga antes: $(cut -d' ' -f1-3 /proc/loadavg)" | tee "$LOG"
CEN=${2:-ABC}
case $CEN in *A*) cenario A 640 344 15 600 rolar auto ;; esac
case $CEN in *B*) cenario B 640 344 15 600 bola  auto ;; esac
case $CEN in *C*) cenario C 426 240 25 500 rolar auto ;; esac
echo "log: $LOG"
