#!/usr/bin/env bash
# Baja el IR fijado en ir.toml (la Release de core-generator y el sha256 de su UAPI.merged.json) y verifica el sha256.
# Falla ruidoso si el pin no está completo, si la descarga falla o si el sha256 no coincide.
#
# Uso, desde la raíz del repo: .github/actions/ir/bajar.sh [DESTINO]   (por omisión, UAPI.merged.json)
#
# Para probar sin la Release (en local), dos variables:
#   IR_PIN=otro.toml               otro archivo de pin (por omisión, ir.toml)
#   IR_BASE_URL=file:///ruta/dir   de dónde bajar UAPI.merged.json, en vez de la Release (curl lee file://)
set -euo pipefail

pin=${IR_PIN:-ir.toml}
destino=${1:-UAPI.merged.json}

error() {
  echo "::error::$*" >&2
  exit 1
}

[[ -f "$pin" ]] || error "no encuentro el pin del IR ($pin)"
leer() { sed -n "s/^$1 *= *\"\(.*\)\" *\$/\1/p" "$pin"; }
release=$(leer release)
sha=$(leer sha256)

[[ "$release" =~ ^v[0-9]+\.[0-9]+\.[0-9]+(-rc\.[0-9]+)?$ ]] ||
  error "la release '$release' de $pin no es vX.Y.Z ni vX.Y.Z-rc.N"
[[ "$sha" =~ ^[0-9a-f]{64}$ ]] ||
  error "falta fijar el sha256 del IR en $pin: la Release $release de core-generator no existe todavía (o el valor '$sha' no es un sha256). Cuando exista, fijalo con el sha256 de su UAPI.merged.json."

base=${IR_BASE_URL:-https://github.com/midlanx/core-generator/releases/download/$release}
echo "IR: $base/UAPI.merged.json"
mkdir -p "$(dirname "$destino")"
curl -fsSL --retry 3 -o "$destino" "$base/UAPI.merged.json" ||
  error "no pude bajar UAPI.merged.json de $base (¿existe la Release $release de core-generator?)"

real=$(sha256sum "$destino" | cut -d' ' -f1)
[[ "$real" == "$sha" ]] ||
  error "el sha256 del IR no coincide con $pin: esperaba $sha, bajó $real ($release)"
echo "IR $release verificado: sha256 $real"
