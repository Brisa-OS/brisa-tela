#!/bin/bash
# firewall-docker.sh aplicar|limpar|mostrar — regras do Brisa Tela Remota na cadeia DOCKER-USER (chamado pelo
# brisa-tela-firewall.service). O ufw NÃO controla portas publicadas pelo Docker: por isso as regras ficam aqui.
#   1. a porta do serviço só aceita o NAS_IP (nginx que faz o proxy, ou o próprio tablet) e a rede de administração;
#   2. o navegador do contêiner sai só para a Internet: nada de LAN (roteador, NAS, hipervisor, outras VMs),
#      exceto o DNS configurado na VM. Respostas a conexões abertas de fora (NAS_IP → serviço) passam.
# Configuração: /etc/brisa-tela/firewall.conf (NAS_IP, ADMIN_REDE, PORTA, REDE_CONTEINER, DNS).
set -euo pipefail
. /etc/brisa-tela/firewall.conf
C=BRISA-TELA
limpar() {
    iptables -D DOCKER-USER -j "$C" 2>/dev/null || true
    iptables -F "$C" 2>/dev/null || true; iptables -X "$C" 2>/dev/null || true
}
aplicar() {
    limpar
    iptables -N "$C"
    # conexões já aceitas (inclusive as respostas do serviço ao NAS)
    iptables -A "$C" -m conntrack --ctstate ESTABLISHED,RELATED -j RETURN
    # 1. entrada na porta do serviço (o DNAT já trocou o destino; a porta original fica no conntrack)
    for o in $NAS_IP $ADMIN_REDE; do
        iptables -A "$C" -p tcp -m conntrack --ctorigdstport "$PORTA" -s "$o" -j RETURN
    done
    iptables -A "$C" -p tcp -m conntrack --ctorigdstport "$PORTA" -j DROP
    # 2. saída do contêiner: DNS da VM liberado, redes internas bloqueadas, o resto (Internet) segue
    for d in $DNS; do
        iptables -A "$C" -s "$REDE_CONTEINER" -d "$d" -p udp --dport 53 -j RETURN
        iptables -A "$C" -s "$REDE_CONTEINER" -d "$d" -p tcp --dport 53 -j RETURN
    done
    # contêineres da mesma rede conversam (Tela Remota → Brisa TV pela porta 8095, 17/12)
    iptables -A "$C" -s "$REDE_CONTEINER" -d "$REDE_CONTEINER" -j RETURN
    for r in 10.0.0.0/8 172.16.0.0/12 192.168.0.0/16 100.64.0.0/10 169.254.0.0/16; do
        iptables -A "$C" -s "$REDE_CONTEINER" -d "$r" -j REJECT
    done
    iptables -A "$C" -j RETURN
    iptables -I DOCKER-USER 1 -j "$C"
}
case "${1:-mostrar}" in
    aplicar) aplicar ;;
    limpar) limpar ;;
    *) iptables -S "$C" ;;
esac
