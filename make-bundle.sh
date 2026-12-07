#!/bin/sh
# Crea un solo archivo instalable: dist/labwsex.run (copialo a otra compu y ejecutalo)
set -eu
cd "$(dirname "$0")"
./snapshot.sh
mkdir -p dist
{
  cat <<'HEAD'
#!/bin/sh
# Instalador de labwsex en un solo archivo. Uso: sh labwsex.run [--yes]
set -eu
D=$(mktemp -d); trap 'rm -rf "$D"' EXIT
sed '1,/^__DATOS__$/d' "$0" | base64 -d | tar -xz -C "$D"
sh "$D/labwsex/install.sh" "$@"
exit 0
__DATOS__
HEAD
  tar -C .. -cz --exclude=dist --exclude=.git --transform "s|^$(basename "$PWD")|labwsex|" "$(basename "$PWD")" | base64
} > dist/labwsex.run
chmod +x dist/labwsex.run
echo "dist/labwsex.run ($(du -h dist/labwsex.run | cut -f1))"
