[🇧🇷 Português](README.md) · 🇺🇸 English

# Navegador Brisa (Brisa Browser)

<p align="center"><img src="imagens/tela.png" width="80%" alt="Screenshot on the tablet"></p>

A **full web browser running on a home server**, shown on a tablet that is far too weak for the modern web. The
server runs Firefox; the tablet (Allwinner A13, single core, 512 MB of RAM) only shows the result and sends back
touches and keys. Formerly known as *Brisa Tela Remota* (Remote Screen).

Part of **[Brisa OS](https://github.com/Brisa-OS/brisa-os)**, a lightweight, touch-first Linux system for old tablets.
The design works for any weak device: another tablet, a Raspberry Pi, an old laptop.

## How it works (version 0.8)

| Mode | What the tablet receives |
|---|---|
| **Page mode** (default) | the whole page as palette PNG tiles plus a map of links and fields; scrolling is local, with no network traffic, and an idle page costs zero CPU and network. Tapping a link is a real click in Firefox |
| **Reader mode** | just the article text (Readability on the server), laid out by the tablet itself, with adjustable font size |
| **Local text field** | tapping a field on the page opens a tablet-side field exactly on top of it, with the Brisa keyboard; text is sent word by word |
| **Hand-off** | videos (YouTube or direct files) and documents (PDF, EPUB, CBZ…) open in the tablet's own apps (Videos with the hardware decoder, Books, PDF reader) |
| **Live mode** | when the page plays video with sound (or via the ▶ button): the screen as live H.264 video + Opus sound (protocol BTL1). With nobody watching, the server pauses capture and idles at ~1–3% CPU |

Also: a toolbar that fits portrait mode (⋮ = more options), mobile versions of sites by default (lighter), an ad
blocker (uBlock Origin) in the server's Firefox, single instance (`tela URL` opens an address) and, with no server, an
offer to open the link in a local browser.

## Parts

| Folder | Contents |
|---|---|
| `servidor/` | Debian container (Xvfb + Firefox ESR with its own extension + PulseAudio + GStreamer/x264/Opus + `tela-servidor.py`), installer for Ubuntu 24.04, Docker firewall rules |
| `cliente/` | native client in C: network (BTL1 and page mode), decoding (A13 VPU or libavcodec), GLES2 drawing, ALSA sound, Brisa touch interface; automatic test `tela-teste` |

## Installing the server

On an **Ubuntu Server 24.04** VM with Docker (2 vCPUs and 2 GB of RAM are enough for one tablet), inside `servidor/`:

```bash
sudo NAS_IP=<who may reach the port> ADMIN_REDE=<admin network> ./instalar-ubuntu.sh
```

- `NAS_IP`: the address allowed to open the service port (the tablet, or the nginx proxy in front); `ADMIN_REDE`: where
  SSH and tests come from. Optional: `PORTA` (8095), `PASTA` (`/opt/brisa-tela`), `FUSO`, `SEM_UFW=1`.
- The installer creates the token in `/etc/brisa-tela/tela.env`. On the tablet, `/mnt/sd/tela.conf` gets
  `servidor=http://<server ip>:8095/tela` and `token=<the same token>` (see `cliente/tela.conf.exemplo`).
- Running it again updates without losing the token or the browser profile. With nginx in front, use `servidor/nginx-tela.conf`.
- Network: allow only the service port, from the tablet to the server; the container reaches the Internet, never your LAN
  (`servidor/firewall-docker.sh`).

The streaming protocol is described in [`PROTOCOLO.md`](PROTOCOLO.md) (in Portuguese).

## Principles

- **The server does the heavy work; the client only decodes and draws.** No HTML, JavaScript or TLS on the tablet.
- **No UDP and nothing exposed to the Internet:** plain HTTP inside your network (away from home, use a VPN).
- **Isolation:** the remote browser is a proxy to the Internet, never to your LAN.
- **Backward compatible protocol:** new features arrive as optional fields.
- **Secrets stay out of the repository:** the access token lives only on the server and on the tablet's SD card.

## Hardware

Brisa OS was built and tested on **one specific device**. Other hardware needs adapting (the DTS, U-Boot, drivers
and touch calibration are this tablet's), but the interface, the store and the apps do not depend on it: see
[which tablets are most likely to work](https://github.com/Brisa-OS/brisa-os/blob/main/GUIDE.en.md#compatibility) and
[how to port it](https://github.com/Brisa-OS/brisa-os/blob/main/GUIDE.en.md#porting-to-another-tablet).

| Item | Part |
|---|---|
| Tablet | **Ainol Novo 7 Rainbow** (7"), generic **SC3076N_V02** mainboard (revision V02, 2012; used by several brands) |
| SoC | **Allwinner A13** (sun5i): single **ARM Cortex-A8** core at 1 GHz, **Mali-400 MP1** GPU (Mesa/lima) |
| PMIC | X-Powers **AXP209** |
| RAM | **512 MB** DDR3 (2× SK Hynix H5TQ2G83EFR, 16-bit bus) |
| Storage | 4 GB **Hynix H27UBG8T2BTR** NAND (MLC, used in SLC mode = ~2 GB) + microSD |
| Display | 7" RGB LCD, **800×480**, LED backlight |
| Touch | capacitive, LT70020A1 sensor with a **Silead GSL1680** controller (I2C) |
| Wi-Fi | **Realtek RTL8188EUS** (USB, 802.11n; swapped in by the author, `rtl8xxxu` driver). Original: MediaTek MT7601U |
| Battery | 3.7 V, 2300 mAh |
| Buttons | Power, Volume −/+, Home (LRADC) |
| Ports | micro-USB OTG (also used in FEL mode for flashing), microSD, DC charger, headphones |

More (compatibility, porting, NAND, writing apps): [Brisa OS guide](https://github.com/Brisa-OS/brisa-os/blob/main/GUIDE.en.md).

## Authors

Created together by **Alan Grossi** and **Claude** (Anthropic) in 2026: Alan defines the product, builds and tests
the hardware and approves every release; Claude, through Claude Code, writes the code, the build scripts and the
documentation. Commits carry both names.

## License

GPL-3.0 or later.
