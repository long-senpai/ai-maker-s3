#!/usr/bin/env bash
# Build firmware AI Maker bang Docker. Vi du:
#   scripts/aimaker_build.sh aimaker-s3-webmic aimaker-s3-webmic
#   scripts/aimaker_build.sh aimaker-s3cam-robot aimaker-s3cam-robot-tft240 --wake-word hiesp
# Ket qua: build/merged-binary.bin (nap vao dia chi 0x0)
set -euo pipefail
[ $# -ge 2 ] || { sed -n '2,5p' "$0"; exit 1; }
cd "$(dirname "$0")/.."
BOARD=$1; NAME=$2; shift 2

# Chung chi HTTPS tu ky cho trang web cua board: moi may tu sinh, khong commit
for d in main/boards/aimaker-s3-webmic main/boards/aimaker-s3cam-robot; do
    [ -f "$d/web_mic_cert.h" ] && continue
    T=$(mktemp -d)
    openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -days 3650 \
        -subj "/CN=aimaker.local" -keyout "$T/key" -out "$T/cert" 2>/dev/null
    { echo '#pragma once'
      echo 'static const char kWebMicCertPem[] ='; sed 's/.*/    "&\\n"/' "$T/cert"; echo '    ;'
      echo 'static const char kWebMicKeyPem[] =';  sed 's/.*/    "&\\n"/' "$T/key";  echo '    ;'
    } > "$d/web_mic_cert.h"
    rm -f "$T/key" "$T/cert"; rmdir "$T"
done

# Va bootloader cho flash XMC 20 70 18 (khong co thi mot so board khoi dong lai lien tuc).
# Che aimaker-es3c35p vi thu muc nay lam build.py bao loi ten hang.
EMPTY=$(mktemp -d); trap 'rmdir "$EMPTY"' EXIT
docker run --rm -e HOME=/tmp -v "$PWD:/project" -v "$EMPTY:/project/main/boards/aimaker-es3c35p:ro" \
    -w /project espressif/idf:release-v6.1 bash -c '
F=/opt/esp/idf/components/bootloader_support/bootloader_flash/src/bootloader_flash.c
sed -i "s/    } else if (mfid == 0x50) {/    } else if (mfid == 0x70) {\n        matched = true;\n    } else if (mfid == 0x50) {/" $F
grep -q "mfid == 0x70" $F || { echo "XMC PATCH FAILED" >&2; exit 97; }
U=$1; shift; B=$1; shift; N=$1; shift
python scripts/build.py "$B" --name "$N" --language vi-VN "$@"; e=$?
chown -R "$U" build sdkconfig* managed_components dependencies.lock releases main/assets 2>/dev/null
exit $e' _ "$(id -u):$(id -g)" "$BOARD" "$NAME" "$@"
