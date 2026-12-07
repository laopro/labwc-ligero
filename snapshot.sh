#!/bin/sh
# Copia el escritorio ACTUAL (tal cual lo usas) a esta carpeta para poder llevarlo a otra compu.
set -eu
cd "$(dirname "$0")"
CFG=${XDG_CONFIG_HOME:-$HOME/.config}
tpl() { mkdir -p "$(dirname "$2")"; sed -e "s|$CFG/labwc|@CFG@|g" -e "s|$HOME|@HOME@|g" "$1" > "$2"; [ -x "$1" ] && chmod +x "$2" || true; }
rm -rf config themes applications extras src
for f in apply autostart lock environment files foot-scroll menu.xml osd panel ram rc.xml shot.sh themerc-override wine-foco; do tpl "$CFG/labwc/$f" "config/labwc/$f"; done
for f in xdg-desktop-portal/labwc-portals.conf xdg-desktop-portal-wlr/config labwc-mimeapps.list foot/foot.ini libfm/libfm.conf \
         systemd/user/obex.service.d/no-labwc.conf systemd/user/at-spi-dbus-bus.service.d/no-labwc.conf \
         systemd/user/plasma-xdg-desktop-portal-kde.service.d/no-labwc.conf; do
  [ -e "$CFG/$f" ] && tpl "$CFG/$f" "config/$f"
done
for f in themerc close.xbm iconify.xbm max.xbm max_toggled.xbm close_hover-active.svg close_hover-inactive.svg; do tpl "$HOME/.themes/Win/openbox-3/$f" "themes/Win/openbox-3/$f"; done
for a in labwc-energia labwc-settings; do
  f="${XDG_DATA_HOME:-$HOME/.local/share}/applications/$a.desktop"; [ -f "$f" ] && tpl "$f" "applications/$a.desktop"
done
# los atajos propios de Settings > Shortcuts son de cada compu: no se publican
sed -i '/mis-atajos: inicio/,/mis-atajos: fin/d' config/labwc/rc.xml
mkdir -p src extras
cp "$CFG"/labwc/src/*.c "$CFG"/labwc/src/*.h "$CFG"/labwc/src/Makefile src/
rm -f src/wlr-*.[ch] src/viewporter.[ch] src/xdg-shell.[ch] src/ext-*.[ch] src/cursor-shape.[ch] src/tablet.[ch]   # se generan al compilar
cp -r "$CFG/labwc/src/protocol" "$CFG/labwc/src/vendor" src/
cp "$CFG/labwc/50-udisks-mount.rules" system/ 2>/dev/null || true
# fondo: si es una imagen, se lleva la imagen
w=$(cat "$CFG/labwc/wallpaper" 2>/dev/null || echo '#24344d')
case $w in
  '#'*) printf '%s' "$w" > config/labwc/wallpaper ;;
  *) if [ -f "$w" ]; then cp "$w" "extras/wallpaper.${w##*.}"; printf '@WALLPAPER@' > config/labwc/wallpaper
     else printf '#24344d' > config/labwc/wallpaper; fi ;;
esac
# cursor y tema de iconos que no vienen en los repositorios
cur=$(sed -n 's/^XCURSOR_THEME=//p' "$CFG/labwc/environment")
for d in "$HOME/.icons" "${XDG_DATA_HOME:-$HOME/.local/share}/icons"; do
  [ -n "$cur" ] && [ -d "$d/$cur" ] && { mkdir -p extras/icons; cp -r "$d/$cur" extras/icons/; break; }
done
# GTK oscuro igual que aqui
mkdir -p config/gtk-3.0 config/gtk-4.0
for v in 3 4; do
  { echo '[Settings]'; echo 'gtk-application-prefer-dark-theme=true'; echo "gtk-icon-theme-name=Papirus-Dark"
    [ -n "$cur" ] && echo "gtk-cursor-theme-name=$cur"; echo 'gtk-font-name=Noto Sans 10'; } > config/gtk-$v.0/settings.ini
done
date "+%Y-%m-%d %H:%M (sin git)" > VERSION
echo "Escritorio copiado a $(pwd)"
