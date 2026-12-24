# Instalação do servidor: VM Ubuntu Server 24.04 LTS no Proxmox

Passo a passo do zero até o tablet abrir a tela remota. Tempo estimado: 40 min, a maior parte esperando download.
Quem faz cada passo: **(A)** administrador (acesso ao hipervisor, ao nginx e ao firewall da rede), **(C)** qualquer
máquina da rede de administração com SSH na VM. Endereços de exemplo (RFC 5737): rede de administração `203.0.113.0/24`,
nginx `198.51.100.30`; veja `docs/rede-e-portas.md` para os dois desenhos (acesso direto ou pelo nginx).

> **Navegador: Firefox ESR** (escolhido pela versão de suporte longo). O ESR é a versão "LTS" do
> Firefox: uma versão principal por ano, com correções de segurança por ~1 ano e sobreposição de 3 meses com a
> seguinte. O Chrome/Chromium não tem canal LTS (versão principal nova a cada 4 semanas). O Debian 13 entrega o
> `firefox-esr` com as correções de segurança pelo `apt`. Bônus: o servidor lê URL e título do arquivo de sessão
> do Firefox, sem WebDriver (os sites não veem um navegador "automatizado").
>
> **Por que Docker dentro da VM, e não tudo direto no Ubuntu?** No Ubuntu 24.04 o Firefox (e o Chromium) só existem como
> **snap**. Snap num serviço sem sessão gráfica (Xvfb), com perfil fora do `~/snap`, atualizando sozinho no meio do uso,
> dá problema. O contêiner usa o Debian 13 com o Firefox ESR em `.deb`, é reproduzível e roda igual em outro host (NAS,
> outra VM). O custo do Docker no servidor é desprezível. A VM isola o navegador do resto da rede; o contêiner
> isola o navegador da própria VM.

## 1. Criar a VM no Proxmox (A)

| Item | Valor | Por quê |
|---|---|---|
| Nome | `brisa-tela` | — |
| ISO | `ubuntu-24.04.x-live-server-amd64.iso` | LTS até 2029 (2034 com Pro) |
| Tipo de CPU | **host** | o x264 usa AVX2; o tipo padrão `x86-64-v2-AES` esconde instruções |
| vCPU | **2** (4 se houver folga) | Firefox + x264 de uma sessão: ~1,2 núcleo |
| Memória | **2048 MB** (sem balão abaixo de 1536) | Firefox ~700 MB, contêiner limitado a 1,5 GB |
| Disco | **16 GB**, VirtIO SCSI single, `discard=on`, `iothread=1` | imagem do contêiner ~1,5 GB |
| Rede | VirtIO, na bridge da LAN de servidores; **Firewall ✔** na placa | regras do passo 7 |
| Agente QEMU | **ligado** (Opções → QEMU Guest Agent) | desligar limpo e ver o IP no Proxmox |
| Início automático | ligado (Opções → Start at boot) | o serviço volta sozinho |
| Vídeo / áudio / GPU | nada (padrão) | tudo é virtual dentro do contêiner |

**IP fixo:** reserva no DHCP ou endereço fixo no instalador do Ubuntu. Anote como `IP_DA_VM`.

## 2. Instalar o Ubuntu Server (A)

Instalador padrão, com estas escolhas:
- **Ubuntu Server (minimized)**: menos pacotes.
- Rede: IP fixo (ou DHCP com reserva).
- Disco: o inteiro, **sem LVM** (mais simples de aumentar depois).
- Perfil: um usuário seu (`usuario` nos exemplos); **marcar "Install OpenSSH server"** e importar a sua chave pública (ou
  colar depois em `~/.ssh/authorized_keys`).
- **Featured snaps: nenhum** (não marcar Docker aqui; o instalador usa o `docker.io` do repositório).

Depois do primeiro boot:
```bash
sudo apt update && sudo apt full-upgrade -y && sudo reboot
```

## 3. Levar os arquivos para a VM (A ou C)

Da sua máquina, na pasta deste repositório:
```bash
scp -r servidor usuario@IP_DA_VM:/tmp/brisa-tela-servidor
```
(Ou direto na VM: `git clone https://github.com/Brisa-OS/brisa-tela` e usar a pasta `servidor/`.)

## 4. Rodar o instalador (A, com sudo)

```bash
cd /tmp/brisa-tela-servidor
sudo NAS_IP=198.51.100.30 ADMIN_REDE=203.0.113.0/24 ./instalar-ubuntu.sh   # desenho B (pelo nginx)
# desenho A (acesso direto): NAS_IP=<ip do tablet>
```

O que ele faz (`servidor/instalar-ubuntu.sh`, pode rodar de novo sem perder nada):

| Etapa | Resultado |
|---|---|
| 1 | `docker.io`, `docker-compose-v2`, `qemu-guest-agent`, `unattended-upgrades` (atualização de segurança automática) |
| 2 | servidor em `/opt/brisa-tela` |
| 3 | `/etc/brisa-tela/tela.env` com **token novo** (root, 600) e `/etc/brisa-tela/firewall.conf` |
| 4 | serviço `brisa-tela-firewall` (regras `DOCKER-USER`: porta 8095 só para o `NAS_IP` (nginx ou tablet) e a rede de administração; o navegador não alcança a LAN) |
| 5 | `ufw`: SSH só da rede de administração; resto da entrada bloqueado |
| 6 | constrói a imagem (Debian 13 + Firefox ESR + GStreamer) e sobe o contêiner (`restart: unless-stopped`) |
| 7 | confere `GET /tela/estado` com o token |

Saída esperada no fim: `w=640 h=344 qps=15 ... espectador=nao` e `== PRONTO`.

> **Atenção (armadilha do Docker):** o `ufw` **não** filtra portas publicadas pelo Docker. Quem protege a 8095 é a
> cadeia `DOCKER-USER` (`sudo /opt/brisa-tela/firewall-docker.sh mostrar`).

## 5. Testar direto na VM, antes do nginx (C, da rede de administração)

```bash
T=$(ssh usuario@IP_DA_VM sudo grep -oP '(?<=TELA_TOKEN=).*' /etc/brisa-tela/tela.env)
curl -s -H "X-Tela-Token: $T" http://IP_DA_VM:8095/tela/estado          # w=640 h=344 ... url=...
python3 servidor/cliente-teste.py http://IP_DA_VM:8095/tela "$T" 20     # qps, banda, atraso (python3-gi + GStreamer)
```
Com `TELA_TS=1` no `tela.env` (e `docker compose up -d`), dá para ver a tela no PC:
`ffplay "http://IP_DA_VM:8095/tela/ts?t=$T"`.

## 6. nginx: `location /tela/` (A, só no desenho B)

Quando o tablet só alcança um nginx da rede (por exemplo o da loja do Brisa, na 8088), ele faz o proxy para a VM:
1. Copiar o trecho de `servidor/nginx-tela.conf` para o site do nginx, trocando `IP_DA_VM`.
2. `nginx -t && systemctl reload nginx`.
3. De uma máquina na mesma rede do tablet:
   `curl -s -H "X-Tela-Token: $T" http://198.51.100.30:8088/tela/estado`.

Se o nginx não alcançar `IP_DA_VM:8095`, falta a regra **nginx → VM** do `docs/rede-e-portas.md`.
No desenho A (acesso direto), pule este passo e libere tablet → VM TCP 8095 no firewall da rede.

## 7. Firewall do Proxmox para a VM (A)

Regras em *VM → Firewall* (resumo; a tabela completa está em `docs/rede-e-portas.md`):

```
[OPTIONS]
enable: 1
policy_in: DROP
policy_out: ACCEPT
[RULES]
IN  ACCEPT -source 198.51.100.30  -p tcp -dport 8095 -log nolog   # nginx (ou o tablet, no desenho A) → serviço
IN  ACCEPT -source 203.0.113.0/24 -p tcp -dport 22   -log nolog   # administração (SSH)
IN  ACCEPT -source 203.0.113.0/24 -p tcp -dport 8095 -log nolog   # testes diretos (opcional)
IN  ACCEPT -p icmp                                                   # ping (monitoramento)
OUT ACCEPT -dest <DNS da LAN> -p udp -dport 53
OUT ACCEPT -dest <DNS da LAN> -p tcp -dport 53
OUT DROP   -dest 10.0.0.0/8
OUT DROP   -dest 172.16.0.0/12
OUT DROP   -dest 192.168.0.0/16
```
A saída para a Internet (80/443 TCP e 443 UDP do QUIC) segue pela política `ACCEPT`. As regras de saída também
cobrem a própria VM (o `apt` sai pela Internet, então não muda nada). Com isso, a VM inteira não enxerga a LAN, mesmo
se o contêiner escapar.

## 8. Tablet (C)

- instalar "Navegador Brisa" pela Loja do Brisa;
- no ⚙ do app (ou em `/mnt/sd/tela.conf`, permissão 600): o endereço (`http://IP_DA_VM:8095/tela` no desenho A,
  `http://198.51.100.30:8088/tela` no B) e o token.

## 9. Operação

| Tarefa | Comando (na VM) |
|---|---|
| Estado | `sudo docker ps; curl -s -H "X-Tela-Token: $T" localhost:8095/tela/estado` |
| Logs | `sudo docker compose -f /opt/brisa-tela/docker-compose.yml logs -f --tail 100` |
| Reiniciar a sessão (navegador travado) | `sudo docker restart brisa-tela` |
| Atualizar o servidor (versão nova do projeto) | copiar `servidor/` de novo (passo 3) e rodar o instalador (passo 4) |
| Atualizar o Firefox ESR/Debian da imagem | `cd /opt/brisa-tela && sudo docker compose build --pull && sudo docker compose up -d` (mensal) |
| Trocar o token | editar `/etc/brisa-tela/tela.env`, `sudo docker compose -f /opt/brisa-tela/docker-compose.yml up -d`, e trocar no tablet |
| Zerar logins do navegador | `sudo docker compose -f /opt/brisa-tela/docker-compose.yml down && sudo docker volume rm brisa-tela_perfil` |
| Backup | snapshot/backup da VM no Proxmox (o perfil fica no volume `brisa-tela_perfil`; o token em `/etc/brisa-tela`) |
| Regras do firewall | `sudo /opt/brisa-tela/firewall-docker.sh mostrar` |

## 10. Problemas comuns

| Sintoma | Causa provável | O que fazer |
|---|---|---|
| `/tela/estado` não responde | contêiner caiu ao subir | `docker compose logs`; falta de memória → aumentar a RAM da VM |
| responde na VM, não pelo tablet/nginx | firewall do hipervisor ou da rede bloqueando a 8095, ou `NAS_IP` errado no `firewall.conf` | `firewall-docker.sh mostrar`; testar `curl` a partir do tablet/nginx |
| tela preta no fluxo | Firefox não abriu (perfil travado ou sandbox recusado) | `docker restart brisa-tela`; ver os logs; se citar o sandbox, `TELA_SEM_SANDBOX=1` no `tela.env` |
| endereço digitado no tablet não abre | Firefox sem D-Bus de sessão (a 2ª instância trava) | o `sessao.sh` sobe o `dbus-daemon` (16/12); o servidor cai sozinho no plano B (Ctrl+L) se a instância remota não responder em 5 s |
| sem som | o PulseAudio do contêiner não subiu | logs; `docker exec brisa-tela pactl info` |
| páginas não abrem | DNS bloqueado pelo DOCKER-USER (DNS da VM mudou) | rodar o instalador de novo (refaz o `firewall.conf`) |
| uso de CPU alto | x264 sem AVX2 (tipo de CPU da VM) | tipo de CPU = **host** (passo 1) |
