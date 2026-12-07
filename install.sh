#!/bin/sh
# labwsex: lleva este escritorio estilo Windows (labwc) a otra compu, igualito.
# Uso: ./install.sh [--yes] [--no-packages] [--no-system] [--pixman] [--update]
# --update: lo usa 'labwsex update'; conserva tus ajustes, fondo, teclado y apps predeterminadas
# --pixman: compus muy viejas; dibuja con el procesador (unos 20 MB menos, mas uso de CPU con videos)
# Deja un registro en ~/labwc-ligero-install.log
set -u
cd "$(dirname "$0")"
YES=0 PKGS=1 SYS=1 PIXMAN=0 UPD=0
for a in "$@"; do case $a in --yes|-y) YES=1 ;; --no-packages) PKGS=0 ;; --no-system) SYS=0 ;; --pixman) PIXMAN=1 ;; --update) UPD=1 YES=1 SYS=0 ;; -h|--help) sed -n 2,6p "$0"; exit 0 ;; esac; done
LOG="$HOME/labwc-ligero-install.log"
exec 3>&1; : > "$LOG"
say()  { printf '\033[1;34m==>\033[0m %s\n' "$*" >&3; echo "==> $*" >> "$LOG"; }
warn() { printf '\033[1;33m!!\033[0m %s\n' "$*" >&3; echo "!! $*" >> "$LOG"; WARNS="${WARNS:-}\n - $*"; }
die()  { printf '\033[1;31mERROR:\033[0m %s\nMira %s\n' "$*" "$LOG" >&3; echo "ERROR $*" >> "$LOG"; exit 1; }
run()  { echo "+ $*" >> "$LOG"; "$@" >> "$LOG" 2>&1; }
ask()  { [ $YES = 1 ] && return 0; printf '%s [S/n] ' "$1" >&3; read -r r </dev/tty || r=; case $r in n|N|no) return 1 ;; esac; }
[ "$(id -u)" = 0 ] && die "Ejecutalo con tu usuario normal, no como root (te pedira la contrasena)."
CFG=${XDG_CONFIG_HOME:-$HOME/.config}
DATA=${XDG_DATA_HOME:-$HOME/.local/share}
# lo primero: el comando de actualizar nuevo. Si algo se corta despues (contrasena mal, sin internet, Ctrl+C),
# el siguiente "labwsex update" ya sabe repetir la instalacion.
mkdir -p "$HOME/.local/bin" "$DATA/labwc-ligero"
cp bin/labwsex "$HOME/.local/bin/labwsex.new" && chmod 755 "$HOME/.local/bin/labwsex.new" && mv -f "$HOME/.local/bin/labwsex.new" "$HOME/.local/bin/labwsex"
# el nombre viejo sigue funcionando; y las actualizaciones vienen del repo nuevo
rm -f "$HOME/.local/bin/labwc-ligero"; ln -s labwsex "$HOME/.local/bin/labwc-ligero"
[ -d "$DATA/labwc-ligero/repo/.git" ] && git -C "$DATA/labwc-ligero/repo" remote set-url origin https://github.com/laopro/labwsex 2>/dev/null || true
rm -f "$DATA/labwc-ligero/installed"   # se vuelve a escribir solo si todo termina bien
if command -v sudo >/dev/null; then SUDO=sudo; elif command -v doas >/dev/null; then SUDO=doas; else SUDO=; fi
# pedir la contrasena antes de tocar nada: 3 intentos; si falla, no se instala a medias
auth() {
  [ -n "${AUTH_OK:-}" ] && return 0
  i=0
  while [ $i -lt 3 ]; do
    i=$((i + 1))
    if [ "$SUDO" = sudo ]; then sudo -v </dev/tty && { AUTH_OK=1; return 0; }
    elif [ "$SUDO" = doas ]; then doas true </dev/tty && { AUTH_OK=1; return 0; }
    else AUTH_OK=1; return 0; fi   # con su se pregunta en cada orden
    [ $i -lt 3 ] && printf '\033[1;33m!!\033[0m Contrasena incorrecta, intenta otra vez (%s de 3)\n' $((i + 1)) >&3
  done
  die "Contrasena incorrecta. No se cambio nada importante; vuelve a correr: labwsex update"
}
root() { auth; if [ -n "$SUDO" ]; then echo "+ $SUDO $*" >> "$LOG"; $SUDO "$@" </dev/tty 2>>"$LOG"; else su -c "$*" </dev/tty; fi; }

# ---------- paquetes ----------
CORE="labwc foot swaylock grim slurp wl-clipboard wlr-randr"
if [ $PKGS = 1 ]; then
  if command -v pacman >/dev/null; then
    PM=pacman
    LIST="$CORE cliphist wtype brightnessctl playerctl libnotify btop pcmanfm l3afpad swayimg mpv zathura zathura-pdf-mupdf xarchiver zip 7zip
      networkmanager bluez bluez-utils pipewire wireplumber pavucontrol xdg-desktop-portal xdg-desktop-portal-wlr xdg-desktop-portal-gtk
      udisks2 gvfs polkit upower power-profiles-daemon papirus-icon-theme noto-fonts xdg-user-dirs swappy bluetui
      base-devel pkgconf gtk3 libpulse json-glib wayland fcft pixman systemd-libs libxkbcommon
      meson ninja tllist libutf8proc wayland-protocols curl"
    # pipewire-pulse choca con pulseaudio: solo si no esta pulseaudio
    pacman -Qq pulseaudio >/dev/null 2>&1 || LIST="$LIST pipewire-pulse"
    got() { pacman -Qq "$1" >/dev/null 2>&1 || pacman -Qqg "$1" >/dev/null 2>&1; }
    have() { pacman -Si "$1" >/dev/null 2>&1 || pacman -Sg "$1" >/dev/null 2>&1; }
    # En Arch nunca se instala con "pacman -Sy" a medias (rompe el sistema y las actualizaciones):
    # primero las llaves de la propia distro y luego todo junto con -Syu.
    inst() {
      # al actualizar solo se agregan los paquetes que faltan: no se toca el resto del sistema
      [ $UPD = 1 ] && { root pacman -S --needed --noconfirm "$@"; return; }
      if [ -z "${KEYS_OK:-}" ]; then
        KEYS_OK=1; k=
        for p in archlinux-keyring cachyos-keyring endeavouros-keyring manjaro-keyring; do pacman -Qq "$p" >/dev/null 2>&1 && k="$k $p"; done
        say "Actualizando el sistema y las llaves de tu distro (pide tu contrasena)..."
        [ -n "$k" ] && { root pacman -Sy --needed --noconfirm $k || warn "No se pudieron actualizar las llaves:$k"; }
      fi
      root pacman -Syu --needed --noconfirm "$@"
    }
  elif command -v dnf >/dev/null; then
    PM=dnf
    LIST="$CORE cliphist wtype brightnessctl playerctl libnotify btop pcmanfm l3afpad swayimg mpv zathura zathura-pdf-mupdf xarchiver zip 7zip
      NetworkManager-tui bluez pipewire-pulseaudio wireplumber pavucontrol xdg-desktop-portal xdg-desktop-portal-wlr xdg-desktop-portal-gtk
      udisks2 gvfs polkit upower power-profiles-daemon papirus-icon-theme google-noto-sans-fonts xdg-user-dirs swappy
      gcc make pkgconf-pkg-config gtk3-devel pulseaudio-utils json-glib-devel wayland-devel fcft-devel pixman-devel systemd-devel libxkbcommon-devel zlib-devel
      meson ninja-build utf8proc-devel wayland-protocols-devel fontconfig-devel curl"
    got() { rpm -q --whatprovides "$1" >/dev/null 2>&1; }
    have() { dnf -q list "$1" >/dev/null 2>&1; }
    inst() { root dnf install -y "$@"; }
  elif command -v apt-get >/dev/null; then
    PM=apt
    LIST="labwc foot swaylock grim slurp wl-clipboard wlr-randr cliphist wtype brightnessctl playerctl libnotify-bin btop
      pcmanfm l3afpad swayimg mpv zathura xarchiver zip 7zip network-manager bluez pipewire-pulse wireplumber pavucontrol xdg-desktop-portal xdg-desktop-portal-wlr
      xdg-desktop-portal-gtk udisks2 gvfs polkitd upower power-profiles-daemon papirus-icon-theme fonts-noto-core xdg-user-dirs swappy
      build-essential pkg-config libgtk-3-dev pulseaudio-utils libjson-glib-dev libwayland-dev libfcft-dev libpixman-1-dev libsystemd-dev libxkbcommon-dev zlib1g-dev libgtk-3-bin
      meson ninja-build libutf8proc-dev wayland-protocols libfontconfig-dev curl"
    got() { dpkg -s "$1" >/dev/null 2>&1; }
    [ $UPD = 1 ] || root apt-get update >/dev/null
    have() { apt-cache show "$1" >/dev/null 2>&1; }
    inst() { root apt-get install -y --no-install-recommends "$@"; }
  else
    PM=none; warn "No reconozco tu gestor de paquetes: instala a mano $CORE y las librerias de desarrollo de gtk3, json-glib, wayland, fcft, pixman y libsystemd"
  fi
  if [ "$PM" != none ]; then
    say "Revisando paquetes..."
    OK= MISS=
    # al actualizar solo se instala lo que falte (sin pedir contrasena si no falta nada)
    [ $UPD = 1 ] && { n=; for p in $LIST; do got "$p" || n="$n $p"; done; LIST=$n; }
    for p in $LIST; do if have "$p"; then OK="$OK $p"; else MISS="$MISS $p"; fi; done
    [ -n "$MISS" ] && warn "No estan en tus repositorios (se omiten):$MISS"
    [ -n "$OK" ] && { say "Instalando paquetes (pide tu contrasena)..."; auth; }
    # shellcheck disable=SC2086
    if [ -n "$OK" ] && ! inst $OK; then
      warn "Fallo la instalacion en bloque; probando uno por uno"
      for p in $OK; do inst "$p" >/dev/null 2>&1 || warn "No se pudo instalar $p"; done
    fi
  fi
fi
for p in labwc foot; do command -v $p >/dev/null || die "Falta $p (no se pudo instalar)."; done
for p in cc make pkg-config wayland-scanner; do command -v $p >/dev/null || die "Falta $p para compilar."; done
pkg-config --exists gtk+-3.0 json-glib-1.0 wayland-client pixman-1 libsystemd xkbcommon zlib || die "Faltan librerias de desarrollo (gtk3, json-glib, wayland, pixman, libsystemd)."
[ -f /usr/include/fcft/fcft.h ] || die "Falta fcft (libreria de texto de foot y de la barra) con sus cabeceras."

# ---------- respaldo ----------
B="$CFG/labwc-ligero-respaldo-$(date +%Y%m%d-%H%M%S)"
for d in labwc waybar-labwc xdg-desktop-portal xdg-desktop-portal-wlr foot libfm labwc-mimeapps.list gtk-3.0/settings.ini gtk-4.0/settings.ini; do
  [ -e "$CFG/$d" ] && { mkdir -p "$B/$(dirname "$d")"; cp -a "$CFG/$d" "$B/$d"; }
done
[ -d "$B" ] && say "Tu configuracion anterior quedo en $B"
# solo los 3 respaldos mas recientes
ls -d "$CFG"/labwc-ligero-respaldo-* 2>/dev/null | head -n -3 | while read -r o; do rm -rf "$o"; done

# ---------- archivos ----------
say "Copiando el escritorio..."
# Registro de lo instalado (hash por archivo). Al actualizar, un archivo solo se reemplaza si no lo
# cambiaste tu; si lo cambiaste se queda como esta y la version nueva va como NOMBRE.labwc-new.
MAN="$DATA/labwc-ligero/installed.sha"; mkdir -p "${MAN%/*}"; touch "$MAN"
hash() { sha256sum < "$1" | cut -c1-64; }
recorded() { awk -v k="$1" '$2==k{h=$1} END{print h}' "$MAN"; }
record() { awk -v k="$1" '$2!=k' "$MAN" > "$MAN.t"; echo "$2  $1" >> "$MAN.t"; mv "$MAN.t" "$MAN"; }
put() { # $1 archivo del paquete, $2 destino. Solo escribe si el paquete cambio desde la ultima vez
  mkdir -p "$(dirname "$2")"
  t=$(mktemp "$DATA/labwc-ligero/.tmp.XXXXXX")
  sed -e "s|@CFG@|$CFG/labwc|g" -e "s|@HOME@|$HOME|g" -e "s|@WALLPAPER@|${WP:-#24344d}|g" "$1" > "$t"
  nh=$(hash "$t")                          # lo que trae el paquete ahora
  if [ -e "$2" ] && [ "$nh" = "$(recorded "pkg:$2")" ]; then rm -f "$t"; return 0; fi   # no cambio: no se toca
  if [ -e "$2" ]; then
    ch=$(hash "$2"); dr=$(recorded "$2")   # dr: lo ultimo que escribimos aqui
    if [ "$ch" = "$nh" ]; then rm -f "$t"; record "$2" "$ch"; record "pkg:$2" "$nh"; return 0; fi
    if [ -n "$dr" ] && [ "$ch" != "$dr" ]; then   # lo cambiaste tu: no se pisa
      mv -f "$t" "$2.labwc-new"; chmod 644 "$2.labwc-new"; record "pkg:$2" "$nh"
      warn "Cambiaste $2 a mano: la version nueva quedo en $2.labwc-new"
      return 0
    fi
  fi
  if [ -x "$1" ]; then chmod 755 "$t"; else chmod 644 "$t"; fi
  mv -f "$t" "$2"; record "$2" "$(hash "$2")"; record "pkg:$2" "$nh"; WROTE=1
}
WP=$(ls extras/wallpaper.* 2>/dev/null | head -1)
[ -e "$CFG/labwc/wallpaper" ] && WP=
if [ -n "$WP" ]; then mkdir -p "$DATA/labwc-ligero"; cp "$WP" "$DATA/labwc-ligero/"; WP="$DATA/labwc-ligero/${WP##*/}"; fi
# resolucion fijada a mano en autostart (versiones viejas) -> ~/.config/labwc/monitors (Settings > Display)
if [ ! -e "$CFG/labwc/monitors" ] && grep -qs '^[^#]*wlr-randr --output' "$CFG/labwc/autostart"; then
  { printf '#!/bin/sh\n# Pantallas de esta compu (Settings > Display). La barra aplica cada linea al conectarse esa pantalla.\n'
    grep -o 'wlr-randr --output [^;&|>]*' "$CFG/labwc/autostart" | sed 's/ *$//'; } > "$CFG/labwc/monitors"
  say "Resolucion de pantalla conservada en $CFG/labwc/monitors"
fi
# lo tuyo: si ya existe no se toca (Settings, fondo, apps predeterminadas, GTK, pantallas)
KEEP=" labwc/monitors labwc/wallpaper labwc/lockscreen labwc-mimeapps.list gtk-3.0/settings.ini gtk-4.0/settings.ini labwc/environment "
find config -type f > "$DATA/labwc-ligero/.list"
WROTE=0
while IFS= read -r f; do
  rel=${f#config/}
  case "$KEEP" in *" $rel "*) [ -e "$CFG/$rel" ] || put "$f" "$CFG/$rel" ;; *) put "$f" "$CFG/$rel" ;; esac
done < "$DATA/labwc-ligero/.list"
rm -f "$DATA/labwc-ligero/.list"
CFG_WROTE=$WROTE
# el entorno: se agregan las variables nuevas, pero no se cambian las que ya tienes (teclado, cursor, tema)
if [ -e "$CFG/labwc/environment" ]; then
  [ -n "$(tail -c1 "$CFG/labwc/environment")" ] && echo >> "$CFG/labwc/environment"
  while IFS= read -r l; do
    case $l in *=*) k=${l%%=*}; grep -q "^$k=" "$CFG/labwc/environment" || echo "$l" >> "$CFG/labwc/environment" ;; esac
  done < config/labwc/environment
else put config/labwc/environment "$CFG/labwc/environment"; fi
for f in themes/Win/openbox-3/*; do put "$f" "$HOME/.themes/Win/openbox-3/${f##*/}"; done
for f in applications/*.desktop; do put "$f" "$DATA/applications/${f##*/}"; done
[ -d extras/icons ] && { mkdir -p "$HOME/.icons"; cp -rn extras/icons/. "$HOME/.icons/"; }
# comando para actualizar: labwsex update
mkdir -p "$HOME/.local/bin" "$DATA/labwc-ligero"
put bin/labwsex "$HOME/.local/bin/labwsex"
HERE=$(pwd -P)
if [ -d .git ]; then
  git log -1 --format='%cd (%h)' --date=format:'%Y-%m-%d %H:%M' > "$CFG/labwc/VERSION" 2>/dev/null || true
  # copia propia de GitHub para las actualizaciones (si se instalo desde un git clone)
  if [ "$HERE" != "$(cd "$DATA/labwc-ligero/repo" 2>/dev/null && pwd -P)" ]; then
    rm -rf "$DATA/labwc-ligero/repo"; cp -a . "$DATA/labwc-ligero/repo"
  fi
else
  cp VERSION "$CFG/labwc/VERSION" 2>/dev/null || true
fi
E="$CFG/labwc/environment"
# cosas de KDE solo si KDE esta instalado
command -v plasmashell >/dev/null || sed -i '/^QT_QPA_PLATFORMTHEME=kde$/d; /^XDG_MENU_PREFIX=plasma-$/d' "$E"
# cursor que no existe -> el normal
cur=$(sed -n 's/^XCURSOR_THEME=//p' "$E")
if [ -n "$cur" ] && [ ! -d "$HOME/.icons/$cur" ] && [ ! -d "/usr/share/icons/$cur" ]; then sed -i '/^XCURSOR_THEME=/d' "$E"; fi
grep -q '^XDG_CURRENT_DESKTOP=' "$E" || echo 'XDG_CURRENT_DESKTOP=labwc:wlroots' >> "$E"
[ $UPD = 1 ] || sed -i '/^WLR_RENDERER=/d' "$E"
[ $PIXMAN = 1 ] && { echo 'WLR_RENDERER=pixman' >> "$E"; say "Dibujo por procesador activado (--pixman)"; }
# la barra anterior (waybar) ya no se usa
rm -rf "$CFG/waybar-labwc"

# ---------- compilar ----------
say "Compilando las partes en C..."
if [ $UPD = 1 ]; then
  WROTE=0; find src -type f > "$DATA/labwc-ligero/.list"
  while IFS= read -r f; do put "$f" "$CFG/labwc/$f"; done < "$DATA/labwc-ligero/.list"
  rm -f "$DATA/labwc-ligero/.list"
  SRC_WROTE=$WROTE
  # solo se recompila si cambio algo (o si falta un programa)
  if [ "$SRC_WROTE" = 1 ] || [ ! -x "$CFG/labwc/bin/labwc-shell" ]; then
    run make -C "$CFG/labwc/src" || die "No compilo (detalles en el registro)."
  fi
else
  rm -rf "$CFG/labwc/src"; cp -r src "$CFG/labwc/src"
  run make -C "$CFG/labwc/src" -B || die "No compilo (detalles en el registro)."
  SRC_WROTE=1
fi
[ -x "$CFG/labwc/bin/labwc-shell" ] && [ -x "$CFG/labwc/bin/labwc-settings" ] || die "No se generaron los programas."

# restos de versiones anteriores: paneles GTK y fuzzel ya no se usan (tu fuzzel.ini solo se borra si no lo cambiaste)
rm -f "$CFG/labwc/bin/labwc-popup" "$CFG/labwc/src/popup.c" "$CFG/labwc/src/settings.h"
fz="$CFG/labwc/fuzzel.ini"
[ -f "$fz" ] && [ "$(hash "$fz")" = "$(recorded "$fz")" ] && rm -f "$fz"
if grep -qs 'bin/labwc-popup wallpaper' "$CFG/labwc/menu.xml"; then sed -i 's|bin/labwc-popup wallpaper|bin/labwc-settings wallpaper|' "$CFG/labwc/menu.xml"; fi

# foot con auto-scroll suave al seleccionar (si no se puede compilar, se queda el foot normal)
say "Ajustando la terminal..."
run "$CFG/labwc/foot-scroll" || warn "No se pudo compilar foot con el scroll suave; se usa el normal."

# ---------- aplicar ajustes (teclado, raton, GTK) ----------
"$CFG/labwc/apply" >/dev/null 2>&1 || true

# ---------- sistema ----------
if [ $SYS = 1 ]; then
  if [ -d /etc/polkit-1 ] && ask "Permitir montar discos y USB sin contrasena?"; then
    g=wheel; getent group wheel >/dev/null || g=sudo
    sed "s/isInGroup(\"wheel\")/isInGroup(\"$g\")/" system/50-udisks-mount.rules > "$DATA/labwc-ligero-udisks.rules"
    root install -Dm644 "$DATA/labwc-ligero-udisks.rules" /etc/polkit-1/rules.d/50-udisks-mount.rules || warn "No se instalo la regla de discos"
    rm -f "$DATA/labwc-ligero-udisks.rules"
  fi
  # red: activar NetworkManager solo si no hay otro gestor de red funcionando (si no, te quedarias sin internet)
  if ! systemctl is-active -q NetworkManager 2>/dev/null; then
    if systemctl is-active -q iwd 2>/dev/null || systemctl is-active -q systemd-networkd 2>/dev/null || systemctl is-active -q connman 2>/dev/null; then
      warn "Tu red usa otro gestor (iwd/systemd-networkd): el panel de Wi-Fi no funcionara hasta que cambies a NetworkManager"
    elif systemctl list-unit-files NetworkManager.service >/dev/null 2>&1; then root systemctl enable --now NetworkManager || true; fi
  fi
  for s in bluetooth upower power-profiles-daemon; do
    systemctl list-unit-files "$s.service" >/dev/null 2>&1 && ! systemctl is-enabled -q "$s" 2>/dev/null && { root systemctl enable --now "$s" || true; }
  done
  # en Arch el usuario necesita estos grupos para brillo y discos
  for g in video storage; do getent group $g >/dev/null && ! id -nG | grep -qw $g && root usermod -aG $g "$USER"; done
fi
systemctl --user daemon-reload 2>/dev/null || true
command -v xdg-user-dirs-update >/dev/null && xdg-user-dirs-update || true

# ---------- arranque ----------
DM=0; [ -e /etc/systemd/system/display-manager.service ] && DM=1
if [ $UPD = 0 ] && [ $DM = 0 ] && ask "No tienes pantalla de inicio de sesion. Arrancar el escritorio al entrar en tty1?"; then
  line='[ "$(tty)" = /dev/tty1 ] && [ -z "${WAYLAND_DISPLAY:-}" ] && exec labwc # labwc-ligero'
  for p in "$HOME/.bash_profile" "$HOME/.zprofile" "$HOME/.profile"; do
    case $p in *bash_profile) [ -e "$p" ] || continue ;; *zprofile) command -v zsh >/dev/null || continue ;; esac
    grep -q 'labwc-ligero' "$p" 2>/dev/null || echo "$line" >> "$p"
  done
  if command -v fish >/dev/null; then
    mkdir -p "$CFG/fish/conf.d"
    printf 'if status is-login; and test (tty) = /dev/tty1; and not set -q WAYLAND_DISPLAY\n    exec labwc\nend\n' > "$CFG/fish/conf.d/labwc-ligero.fish"
  fi
fi

# ---------- actualizacion: aplicar ya, sin cerrar sesion ----------
if [ $UPD = 1 ]; then
  if [ -n "${WAYLAND_DISPLAY:-}" ] && pgrep -x labwc >/dev/null; then
    [ "${CFG_WROTE:-0}" = 1 ] && labwc --reconfigure 2>/dev/null || true
    if [ "${SRC_WROTE:-0}" = 1 ]; then # solo si la barra cambio; -KILL mata tambien su vigilante
      pkill -KILL -x labwc-shell 2>/dev/null; sleep 0.5
      setsid -f "$CFG/labwc/bin/labwc-shell" >/dev/null 2>&1 </dev/null || true
    fi
  fi
  [ -d .git ] && git rev-parse HEAD > "$DATA/labwc-ligero/installed" 2>/dev/null || true  # instalacion completa: el update ya no la repite
  say "Actualizado a: $(cat "$CFG/labwc/VERSION" 2>/dev/null)"
  [ -n "${WARNS:-}" ] && printf "\033[1;33mAvisos:\033[0m$WARNS\n" >&3
  exit 0
fi
[ -d .git ] && git rev-parse HEAD > "$DATA/labwc-ligero/installed" 2>/dev/null || true  # instalacion completa: el update ya no la repite
say "Listo."
[ -n "${WARNS:-}" ] && printf "\033[1;33mAvisos:\033[0m$WARNS\n" >&3
if [ $DM = 1 ]; then echo "Cierra sesion y elige 'labwc' en la pantalla de inicio." >&3
else echo "Reinicia y entra con tu usuario en la pantalla negra (tty1)." >&3; fi
echo "Registro completo: $LOG" >&3
