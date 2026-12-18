#!/bin/sh
# Verifica que la libreria exporte TODOS los simbolos de la v1 original (abi/exports_v1.txt).
# Uso: tools/check_exports.sh /ruta/libwebcam.so   (Linux)   |   /ruta/libwebcam.dylib   (macOS)
lib="$1"; here="$(cd "$(dirname "$0")/.." && pwd)"
[ -f "$lib" ] || { echo "no existe $lib"; exit 2; }
now="$(mktemp)"
case "$(uname -s)" in
    Darwin) nm -gU "$lib" | awk '$2=="T"{n=$3; sub(/^_/,"",n); print n}' | sort -u > "$now" ;;
    *)      nm -D --defined-only "$lib" | awk '$2=="T"{print $3}' | sort -u > "$now" ;;
esac
missing=$(sort "$here/abi/exports_v1.txt" | comm -23 - "$now")
if [ -n "$missing" ]; then echo "FALTAN simbolos de la v1:"; echo "$missing"; rm -f "$now"; exit 1; fi
echo "OK: $(wc -l < "$here/abi/exports_v1.txt") simbolos de la v1 presentes ($(wc -l < "$now") exportados en total)"
rm -f "$now"
