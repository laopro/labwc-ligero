# compila los programas propios: make -C ~/.config/labwc/src
# labwc-shell: barra, ventanas, bandeja, avisos, fondo, automontaje, inactividad y portapapeles (sin GTK)
PKGS = gtk+-3.0 json-glib-1.0 gio-unix-2.0
SPKGS = wayland-client pixman-1 libsystemd xkbcommon
FLAGS = -O2 -flto -pipe -Wall -Wno-unused-parameter -Wno-deprecated-declarations
LINK = -s -Wl,-O1,--as-needed
PROTOS = wlr-foreign-toplevel:wlr-foreign-toplevel-management-unstable-v1 wlr-layer-shell:wlr-layer-shell-unstable-v1 \
         viewporter:viewporter xdg-shell:xdg-shell ext-idle-notify:ext-idle-notify-v1 ext-data-control:ext-data-control-v1 \
         cursor-shape:cursor-shape-v1 tablet:tablet-unstable-v2
GEN_H = $(foreach p,$(PROTOS),$(word 1,$(subst :, ,$(p))).h)
GEN_C = $(GEN_H:.h=.c)
SRC = main.c conf.c draw.c bar.c tray.c notify.c mount.c misc.c pane.c launcher.c screens.c snip.c desk.c

all: ../bin/labwc-shell ../bin/labwc-settings

# labwc-settings: ajustes graficos (GTK, solo mientras esta abierto)
../bin/labwc-settings: settings.c keyboard.h
	@mkdir -p ../bin
	$(CC) $(FLAGS) $(shell pkg-config --cflags $(PKGS)) $(LINK) $< -o $@ $(shell pkg-config --libs $(PKGS))

define proto
$(1).h: protocol/$(2).xml
	wayland-scanner client-header $$< $$@
$(1).c: protocol/$(2).xml
	wayland-scanner private-code $$< $$@
endef
$(foreach p,$(PROTOS),$(eval $(call proto,$(word 1,$(subst :, ,$(p))),$(word 2,$(subst :, ,$(p))))))

../bin/labwc-shell: $(SRC) shell.h $(GEN_H) $(GEN_C)
	@mkdir -p ../bin
	$(CC) $(FLAGS) $(shell pkg-config --cflags $(SPKGS)) $(LINK) $(SRC) $(GEN_C) -o $@ $(shell pkg-config --libs $(SPKGS)) -lfcft -lz -lm

clean:
	rm -f $(GEN_H) $(GEN_C)
