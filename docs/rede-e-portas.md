# Rede e portas

Como o Navegador Brisa conversa pela rede e o que liberar em cada firewall. Os endereços abaixo são **exemplos de
documentação** (RFC 5737: `192.0.2.x`, `198.51.100.x`, `203.0.113.x`); troque pelos da sua rede.

## Papéis

| Papel | Exemplo | O que é |
|---|---|---|
| Tablet (cliente) | `192.0.2.69` | o app `tela` do Brisa OS (ou outro cliente BTL1), normalmente na Wi-Fi |
| Servidor | `198.51.100.22` | Linux com Docker (VM ou máquina física; por exemplo uma VM Ubuntu 24.04 no Proxmox) rodando o contêiner `brisa-tela` na porta **8095** |
| Rede de administração | `203.0.113.0/24` | de onde você entra por SSH e faz testes diretos (seu PC) |
| Proxy nginx (opcional) | `198.51.100.30` | um nginx que já atende o tablet (por exemplo o da loja do Brisa) e repassa `/tela/` ao servidor |

## Dois desenhos

**A. Acesso direto (o mais simples):** o tablet fala direto com o servidor.

```
 Tablet ──TCP 8095──► Servidor (Docker: brisa-tela)
                         │  DOCKER-USER: a 8095 só aceita o tablet e a rede de administração
                         ▼
                 Internet: TCP 80/443, UDP 443 (QUIC)
                 LAN: bloqueada (só o DNS)
```

**B. Pelo nginx:** útil quando o tablet já só alcança um servidor da rede (sem porta nova para a Wi-Fi).

```
 Tablet ──TCP 8088──► nginx (location /tela/) ──TCP 8095──► Servidor (Docker: brisa-tela)
                      allow tablet; limit_req              DOCKER-USER: a 8095 só aceita o nginx e a administração
```

Nos dois casos não há UDP entre o tablet e o servidor: vídeo, som e comandos vão por HTTP.

## Fluxos

| # | Origem → destino | Porta | Para quê | Onde liberar |
|---|---|---|---|---|
| 1 | Tablet → servidor (A) ou nginx (B) | TCP **8095** (A) / **8088** (B) | página, vídeo, som e comandos (`/tela/pagina`, `/tela/fluxo`, `/tela/e`) | firewall do roteador/da rede entre a Wi-Fi e o servidor |
| 2 | nginx → servidor (só B) | TCP **8095** | proxy | `DOCKER-USER` do servidor (+ firewall da rede, se estiverem em redes diferentes) |
| 3 | Administração → servidor | TCP **22** | SSH | `ufw` do servidor (e o firewall do hipervisor, se for VM) |
| 4 | Administração → servidor | TCP 8095 | testes diretos (`curl`, `cliente-teste.py`, `ffplay`) | `DOCKER-USER` (opcional) |
| 5 | Servidor → DNS | UDP/TCP **53** | resolução de nomes | `DOCKER-USER` (liberado automaticamente para o DNS da máquina) |
| 6 | Servidor → Internet | TCP **80, 443**; UDP **443** | navegação (QUIC é opcional; sem ele o Firefox usa TCP) | saída padrão da rede |
| 7 | Servidor → resto da LAN (10/8, 172.16/12, 192.168/16) | todas | **bloqueado**: o navegador remoto não pode virar porta de entrada para a sua rede | `DOCKER-USER` (REJECT) e, se for VM, o firewall do hipervisor (saída DROP) |

**Não fazer:** publicar a porta do serviço na Internet. Fora de casa, use uma VPN até a sua rede; o caminho continua o
mesmo.

## Camadas de proteção

| Camada | Arquivo / lugar | O que faz |
|---|---|---|
| nginx (desenho B) | `servidor/nginx-tela.conf` | `allow` só o tablet e a rede local; `limit_req` no canal de entrada; corpo ≤ 64 KB |
| Firewall do hipervisor (se for VM) | ex.: Proxmox, *VM → Firewall* (`docs/instalacao-ubuntu-24.04.md` §7) | entrada só de quem precisa; saída sem LAN |
| Dentro do servidor | `servidor/firewall-docker.sh` (`DOCKER-USER`) + `ufw` | a porta do Docker só para os IPs liberados (o `ufw` não vê portas publicadas pelo Docker); o contêiner sem acesso à LAN |
| Aplicação | `servidor/tela-servidor.py` | token `X-Tela-Token` comparado em tempo constante; só `http`/`https`; teclas e coordenadas validadas |

## Variáveis do instalador

O `servidor/instalar-ubuntu.sh` grava `/etc/brisa-tela/firewall.conf`, lido pelo `firewall-docker.sh`:

| Variável | Desenho A | Desenho B |
|---|---|---|
| `NAS_IP` (quem pode abrir a 8095) | IP do tablet | IP do nginx |
| `ADMIN_REDE` | rede ou IPs de administração (`203.0.113.0/24`, ou `"203.0.113.5/32 203.0.113.6/32"`) | idem |

## Checklist de rede

- [ ] IP fixo do servidor (reserva no DHCP ou endereço fixo).
- [ ] Regra no firewall da rede: tablet → servidor TCP 8095 (A) ou tablet → nginx TCP 8088 (B).
- [ ] `NAS_IP` e `ADMIN_REDE` corretos no `firewall.conf` (`sudo /opt/brisa-tela/firewall-docker.sh mostrar`).
- [ ] Se for VM: firewall do hipervisor ligado na placa de rede e regras do §7 da instalação.
- [ ] Desenho B: `location /tela/` no nginx apontando para o servidor.
