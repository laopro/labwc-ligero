#!/bin/sh
# Crea un solo archivo instalable: dist/labwc-ligero.run (copialo a otra compu y ejecutalo)
set -eu
cd "$(dirname "$0")"
./snapshot.sh
mkdir -p dist
{
  cat <<'HEAD'
#!/bin/sh
# Instalador de labwc-ligero en un solo archivo. Uso: sh labwc-ligero.run [--yes]
set -eu
D=$(mktemp -d); trap 'rm -rf "$D"' EXIT
sed '1,/^__DATOS__$/d' "$0" | base64 -d | tar -xz -C "$D"
sh "$D/labwc-ligero/install.sh" "$@"
exit 0
__DATOS__
HEAD
  tar -C .. -cz --exclude=dist --exclude=.git labwc-ligero | base64
} > dist/labwc-ligero.run
chmod +x dist/labwc-ligero.run
echo "dist/labwc-ligero.run ($(du -h dist/labwc-ligero.run | cut -f1))"
