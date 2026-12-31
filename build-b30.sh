#!/bin/bash
# Costean OS for B30 (ESP32-S3, 16 MB) — local build script. Never flashes anything.
set -euo pipefail
cd "$(dirname "$0")"
if ! command -v idf.py >/dev/null 2>&1; then
    if [ -z "${IDF_PATH:-}" ] || [ ! -f "$IDF_PATH/export.sh" ]; then
        echo "ESP-IDF not found: export an ESP-IDF v5.5.3 environment or set IDF_PATH." >&2
        exit 1
    fi
    . "$IDF_PATH/export.sh" >/dev/null
fi
idf.py -B build-b30 -D IDF_TARGET=esp32s3 "${@:-build}"
