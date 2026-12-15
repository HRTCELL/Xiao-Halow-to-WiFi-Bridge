#!/usr/bin/env bash
set -euo pipefail
# Installed into a prepared Rimba checkout as tools/build-c6-port.sh.
root="$(cd "$(dirname "$0")/.." && pwd)"
: "${IDF_PATH:?Source ESP-IDF 5.5.4 export.sh first}"
[[ "$(python "$IDF_PATH/tools/idf.py" --version)" == 'ESP-IDF v5.5.4'* ]] || {
  echo 'This port requires ESP-IDF 5.5.4.' >&2; exit 1
}
: "${C6_MESH_CREDENTIALS:?Set an absolute private directory containing mesh_credentials.h}"
[[ "$C6_MESH_CREDENTIALS" = /* && -f "$C6_MESH_CREDENTIALS/mesh_credentials.h" ]] || exit 1
# quote paths for the shell used by make; no eval or interpolation of credentials.
quote() { printf '%q' "$1"; }
cd "$root"
idf_command="cd $(quote "$root/firmware/c6-openmanet") && python $(quote "$IDF_PATH/tools/idf.py") -B $(quote "$root/build/c6-openmanet/xiao-c6-wio") -D $(quote "SDKCONFIG=$root/build/c6-openmanet/xiao-c6-wio/sdkconfig") -D $(quote "C6_MESH_CREDENTIALS=$C6_MESH_CREDENTIALS") -D $(quote "SDKCONFIG_DEFAULTS=$root/boards/xiao-c6-wio/sdkconfig.defaults;$root/firmware/c6-openmanet/sdkconfig.defaults")"
make "${1:-build}" APP=c6-openmanet BOARD=xiao-c6-wio IDF="$idf_command"
