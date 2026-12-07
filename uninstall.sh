#!/bin/sh
# Quita la configuracion de labwsex y restaura el respaldo mas reciente (no desinstala paquetes)
set -eu
CFG=${XDG_CONFIG_HOME:-$HOME/.config}
B=$(ls -d "$CFG"/labwc-ligero-respaldo-* 2>/dev/null | tail -1 || true)
for d in labwc waybar-labwc xdg-desktop-portal/labwc-portals.conf xdg-desktop-portal-wlr labwc-mimeapps.list systemd/user/obex.service.d systemd/user/at-spi-dbus-bus.service.d systemd/user/plasma-xdg-desktop-portal-kde.service.d; do
  rm -rf "${CFG:?}/$d"
done
rm -rf "$HOME/.themes/Win" "${XDG_DATA_HOME:-$HOME/.local/share}/applications/labwc-energia.desktop"
[ -n "$B" ] && cp -a "$B"/. "$CFG"/ && echo "Restaurado: $B"
for p in "$HOME/.bash_profile" "$HOME/.zprofile" "$HOME/.profile"; do sed -i '/labwc-ligero/d' "$p" 2>/dev/null || true; done
rm -f "$CFG/fish/conf.d/labwc-ligero.fish"
echo "Hecho. La regla de polkit (si la instalaste) esta en /etc/polkit-1/rules.d/50-udisks-mount.rules."
rm -f "$HOME/.local/bin/labwsex" "$HOME/.local/bin/labwc-ligero"
