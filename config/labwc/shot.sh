#!/bin/sh
# Captura como Win+Shift+S: arrastra un area, o haz clic en la pantalla para capturarla entera.
# Va al portapapeles (y por tanto al historial de Win+V) y se guarda en Pictures/Screenshots.
d=$(xdg-user-dir PICTURES 2>/dev/null || echo "$HOME/Pictures")/Screenshots
mkdir -p "$d"; f="$d/Screenshot $(date '+%Y-%m-%d %H-%M-%S').png"
if [ "$1" = done ]; then mv -f "$2" "$f" || exit 1 # recorte hecho por la barra
else
  # Win+Shift+S: el recortador propio de la barra (congela la pantalla); sin barra, slurp
  [ "$1" = area ] && pgrep -x labwc-shell >/dev/null && exec "${0%/*}/panel" snip
fi   # Impr Pant captura tal cual, con menus y paneles abiertos (como Windows)
if [ "$1" = area ]; then
  g=$(slurp -o -d -b 00000066 -c 0078d4ff -s 0078d422 -w 2) || exit 0
  grim -g "$g" "$f" || exit 1
elif [ "$1" != done ]; then grim "$f" || exit 1; fi
wl-copy -t image/png < "$f"
# la notificacion permite editar (swappy) o abrir la carpeta, como el aviso de Windows
a=$(notify-send -a "Snip & Sketch" -i "$f" -t 6000 -A edit=Edit -A folder="Open folder" "Screenshot copied to clipboard" "Saved to Pictures/Screenshots")
case $a in
  edit) command -v swappy >/dev/null && swappy -f "$f" -o "$f" ;;
  folder) "${0%/*}/files" "$d" ;;
esac
