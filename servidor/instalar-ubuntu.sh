#!/bin/bash
# instalar-ubuntu.sh — instala o servidor do Brisa Tela Remota numa VM Ubuntu Server 24.04 LTS (ex.: Proxmox).
# Roda como root NA VM, a partir desta pasta (servidor/). Pode rodar de novo: atualiza sem perder o token nem o perfil.
#
#   sudo NAS_IP=198.51.100.30 ADMIN_REDE=203.0.113.0/24 ./instalar-ubuntu.sh   (exemplos: use os IPs da sua rede)
#
# Variáveis (NAS_IP e ADMIN_REDE obrigatórias, 24/12: sem padrão de rede embutido):
#   NAS_IP       quem pode abrir a porta do serviço (o nginx que faz o proxy, ou o tablet) [obrigatória]
#                vazio (NAS_IP=) = ninguém além da administração (fase de testes)
#   ADMIN_REDE   endereços/redes de administração (lista separada por espaço): SSH e testes diretos
#                                                                                         [obrigatória]
#   FUSO         fuso horário                                                              [America/Sao_Paulo]
#   PORTA        porta do serviço na VM                                                    [8095]
#   PASTA        onde o servidor fica instalado                                            [/opt/brisa-tela]
#   SEM_UFW=1    não mexe no ufw (quando o firewall da VM é só o do Proxmox)
# Passo a passo completo: ../docs/instalacao-ubuntu-24.04.md
set -euo pipefail
[ "$(id -u)" = 0 ] || { echo "rode com sudo"; exit 1; }
. /etc/os-release
[ "${VERSION_ID:-}" = "24.04" ] || echo "AVISO: feito para Ubuntu 24.04 (esta é $PRETTY_NAME); seguindo mesmo assim"
AQUI=$(cd "$(dirname "$0")" && pwd)
: "${NAS_IP?defina NAS_IP (vazio = só a administração)}" "${ADMIN_REDE:?defina ADMIN_REDE}"; PORTA=${PORTA:-8095}; FUSO=${FUSO:-America/Sao_Paulo}
PASTA=${PASTA:-/opt/brisa-tela}; CONF=/etc/brisa-tela

echo "== 1/7 pacotes (Docker do repositório do Ubuntu, agente do Proxmox, utilitários)"
export DEBIAN_FRONTEND=noninteractive
apt-get update
apt-get install -y --no-install-recommends docker.io docker-compose-v2 qemu-guest-agent unattended-upgrades \
    iptables ufw curl ca-certificates openssl
timedatectl set-timezone "$FUSO" 2>/dev/null || true
systemctl enable --now docker qemu-guest-agent 2>/dev/null || systemctl enable --now docker

echo "== 2/7 arquivos em $PASTA"
install -d -m 755 "$PASTA"
for f in Dockerfile docker-compose.yml sessao.sh tela-servidor.py firewall-docker.sh VERSAO; do
    [ -f "$AQUI/$f" ] && install -m 644 "$AQUI/$f" "$PASTA/$f"
done
chmod 755 "$PASTA/sessao.sh" "$PASTA/tela-servidor.py" "$PASTA/firewall-docker.sh"

echo "== 3/7 configuração e token em $CONF (fora do projeto, só root lê)"
install -d -m 700 "$CONF"
if [ ! -f "$CONF/tela.env" ]; then
    umask 077
    { echo "# Brisa Tela Remota — gerado em $(date -Iseconds). NUNCA versionar."
      echo "TELA_TOKEN=$(openssl rand -hex 24)"
      echo "#TELA_INICIO=https://html.duckduckgo.com/html/"
      echo "# resolução, qps e taxa: no docker-compose.yml (environment vence o env_file)"; } > "$CONF/tela.env"
    echo "   token novo gerado (veja com: sudo grep TELA_TOKEN $CONF/tela.env)"
else
    echo "   token existente mantido"
fi
{ echo "NAS_IP=\"$NAS_IP\""; echo "ADMIN_REDE=\"$ADMIN_REDE\""; echo "PORTA=$PORTA"
  echo "REDE_CONTEINER=172.30.0.0/24"
  echo "DNS=\"$(resolvectl dns 2>/dev/null | awk '{for(i=2;i<=NF;i++) print $i}' | grep -E '^[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+$' | sort -u | tr '\n' ' ')\""; } \
    > "$CONF/firewall.conf"
chmod 600 "$CONF/firewall.conf"
echo "PORTA=$PORTA" > "$PASTA/.env"     # lido pelo docker compose (porta publicada)

echo "== 4/7 firewall do Docker (DOCKER-USER): serviço só para o NAS e a administração; navegador sem acesso à LAN"
cat > /etc/systemd/system/brisa-tela-firewall.service <<EOF
[Unit]
Description=Brisa Tela Remota: regras DOCKER-USER
After=docker.service
Requires=docker.service
PartOf=docker.service
[Service]
Type=oneshot
RemainAfterExit=yes
ExecStart=$PASTA/firewall-docker.sh aplicar
ExecStop=$PASTA/firewall-docker.sh limpar
[Install]
WantedBy=docker.service
EOF
systemctl daemon-reload
systemctl enable brisa-tela-firewall.service
systemctl restart brisa-tela-firewall.service

if [ "${SEM_UFW:-0}" != 1 ] && command -v ufw >/dev/null; then
    echo "== 5/7 ufw da VM: SSH só da rede de administração (a porta do Docker é tratada no DOCKER-USER)"
    for a in $ADMIN_REDE; do ufw allow from "$a" to any port 22 proto tcp comment 'SSH administracao' >/dev/null; done
    ufw default deny incoming >/dev/null; ufw default allow outgoing >/dev/null
    ufw --force enable >/dev/null; ufw status | sed 's/^/   /'
else
    echo "== 5/7 ufw não alterado"
fi

echo "== 6/7 imagem e contêiner (a 1ª vez baixa o Debian + Chromium: ~600 MB, alguns minutos)"
cd "$PASTA"
docker compose build --pull
docker compose up -d
systemctl restart brisa-tela-firewall.service   # a rede do contêiner existe agora

echo "== 7/7 conferência"
sleep 8
T=$(sed -n 's/^TELA_TOKEN=//p' "$CONF/tela.env")
if curl -fsS --max-time 5 -H "X-Tela-Token: $T" "http://127.0.0.1:$PORTA/tela/estado" | sed 's/^/   /'; then
    echo "== PRONTO. Próximo passo: location /tela/ no nginx, se usar o desenho B (docs/instalacao-ubuntu-24.04.md, passo 6)."
else
    echo "### o serviço não respondeu: veja  sudo docker compose -f $PASTA/docker-compose.yml logs --tail 50"
    exit 1
fi
