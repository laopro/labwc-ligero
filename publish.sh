#!/bin/sh
# Copia tu escritorio actual al repositorio y lo sube a GitHub. Uso: ./publish.sh "que cambio"
set -eu
cd "$(dirname "$0")"
./snapshot.sh >/dev/null
git add -A
if git diff --cached --quiet; then echo "No hay cambios que publicar."; exit 0; fi
git commit -q -m "${1:-Actualizacion $(date +%Y-%m-%d)}"
git push -q && echo "Publicado. Tus amigos ya pueden hacer: labwc-ligero update"
