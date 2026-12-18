#!/bin/sh
# Verifica que la libreria exporte TODOS los simbolos de la v1 original (abi/exports_v1.txt).
# Uso: tools/check_exports.sh /ruta/libwebcam.so
lib="$1"; here="$(cd "$(dirname "$0")/.." && pwd)"
[ -f "$lib" ] || { echo "no existe $lib"; exit 2; }
nm -D --defined-only "$lib" | awk '$2=="T"{print $3}' | sort > /tmp/webcam_exports_now.txt
missing=$(sort "$here/abi/exports_v1.txt" | comm -23 - /tmp/webcam_exports_now.txt)
if [ -n "$missing" ]; then echo "FALTAN simbolos de la v1:"; echo "$missing"; exit 1; fi
echo "OK: $(wc -l < "$here/abi/exports_v1.txt") simbolos de la v1 presentes ($(wc -l < /tmp/webcam_exports_now.txt) exportados en total)"
