# Makefile do app "tela" (Brisa Tela Remota) — teste de compilação fora do Buildroot:
#   make CC=$O/host/bin/arm-linux-gcc PKG_CONFIG=$O/host/bin/pkg-config     (O = ~/build/ainol-a13/br-out-weston)
# O pacote do Buildroot (tela.mk) chama este Makefile com o CC/PKG_CONFIG dele.
CC ?= cc
PKG_CONFIG ?= pkg-config
COMUM ?= ../../../buildroot-ext/package/comum
PKGS = x11 cairo cairo-xlib egl glesv2 libavcodec libavutil alsa gstreamer-1.0 gstreamer-app-1.0 gstreamer-video-1.0
CFLAGS ?= -O2
override CFLAGS += -std=gnu99 -Wall -Wextra -Wno-unused-parameter -I$(COMUM) $(shell $(PKG_CONFIG) --cflags $(PKGS))
LIBS = $(shell $(PKG_CONFIG) --libs $(PKGS)) -lpthread -lm
OBJ = tela.o rede.o pagina.o despacho.o decod-lavc.o decod-vpu.o desenho-gl.o audio.o

all: tela tela-teste despacho-teste
tela: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ) $(LIBS)
# teste automático (23/12): toque virtual (uinput/XTest), estado do app, relatório /tmp/tela-teste.txt
tela-teste: tela-teste.c
	$(CC) -std=gnu99 -O2 -Wall -Wno-format-truncation -I$(COMUM) $(shell $(PKG_CONFIG) --cflags cairo x11 xtst xi) $(LDFLAGS) -o $@ $< $(shell $(PKG_CONFIG) --libs cairo x11 xtst xi) -lm
despacho-teste: despacho-teste.c despacho.c despacho.h
	$(CC) -std=gnu99 -O2 -Wall $(LDFLAGS) -o $@ despacho-teste.c despacho.c
%.o: %.c decod.h desenho-gl.h audio.h rede.h pagina.h despacho.h
	$(CC) $(CFLAGS) -c -o $@ $<
clean:
	rm -f tela tela-teste despacho-teste $(OBJ)
.PHONY: clean all
