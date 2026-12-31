#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

cc -DCOSTEAN_HOST_TEST -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -Imain \
  test/test_host.c main/pmbus_math.c main/tmp75_b30.c main/emc2302_b30.c \
  main/bm1373_core.c main/safety_ctrl.c main/stratum_v1.c -lm -o "$tmp/test_host"
"$tmp/test_host"

cc -DCOSTEAN_HOST_TEST -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -Itest/stubs -Imain \
  test/test_logs.c -o "$tmp/test_logs"
"$tmp/test_logs"

cc -DCOSTEAN_HOST_TEST -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -Imain \
  test/test_failover.c main/pool_failover.c -lm -o "$tmp/test_failover"
"$tmp/test_failover"

cc -DCOSTEAN_HOST_TEST -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -Imain \
  test/test_slots_split.c main/config_store.c main/led_core.c main/pool_failover.c main/pool_split.c -lm -o "$tmp/test_slots_split"
"$tmp/test_slots_split"

cc -DCOSTEAN_HOST_TEST -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
  -DECMULT_WINDOW_SIZE=4 -DECMULT_GEN_PREC_BITS=2 \
  -DENABLE_MODULE_ELLSWIFT=1 -DENABLE_MODULE_SCHNORRSIG=1 -DENABLE_MODULE_EXTRAKEYS=1 \
  -Wno-unused-parameter -Wno-unused-function \
  -Itest/stubs -Imain -Icomponents/stratum_v2/include \
  -Icomponents/libsecp256k1/libsecp256k1/include -Icomponents/libsecp256k1/libsecp256k1/src \
  test/test_sv2.c \
  components/stratum_v2/sv2_noise.c components/stratum_v2/sv2_protocol.c \
  components/stratum_v2/sv2_pubkey.c components/stratum_v2/base58.c \
  main/stratum_v2_client.c \
  components/libsecp256k1/libsecp256k1/src/secp256k1.c \
  components/libsecp256k1/libsecp256k1/src/precomputed_ecmult.c \
  components/libsecp256k1/libsecp256k1/src/precomputed_ecmult_gen.c \
  -lcrypto -lpthread -lm -o "$tmp/test_sv2"
"$tmp/test_sv2"

python3 test/test_tls_stratum.py

cc -DCOSTEAN_HOST_TEST -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -Imain \
  test/test_event_log.c main/event_log.c -o "$tmp/test_event_log"
"$tmp/test_event_log"

cc -DCOSTEAN_HOST_TEST -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -Imain   test/test_chip_tuning.c main/chip_tuning.c main/config_store.c main/led_core.c main/bm1373_core.c -lm -o "$tmp/test_chip_tuning"
"$tmp/test_chip_tuning"

cc -DCOSTEAN_HOST_TEST -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -Imain test/test_net_core.c main/net_core.c -lm -o "$tmp/test_net_core"
"$tmp/test_net_core"

if [ -z "${CJSON_DIR:-}" ] && [ -n "${IDF_PATH:-}" ]; then
  CJSON_DIR="${IDF_PATH}/components/json/cJSON"
fi
if [ -z "${CJSON_DIR:-}" ] || [ ! -f "${CJSON_DIR}/cJSON.c" ]; then
  echo "cJSON not found: set IDF_PATH to your ESP-IDF directory, or CJSON_DIR to a directory containing cJSON.c and cJSON.h." >&2
  exit 1
fi
cc -std=gnu11 -g -fsanitize=address,undefined -D_DEFAULT_SOURCE -c "$CJSON_DIR/cJSON.c" -o "$tmp/cJSON.o"
cc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
  -Itest/stubs -Imain -I"$CJSON_DIR" \
  test/test_b30_8.c main/block_core.c main/block_found.c main/discord_core.c main/restart_core.c \
  "$tmp/cJSON.o" -lm -o "$tmp/test_b30_8"
"$tmp/test_b30_8"

cc -DCOSTEAN_HOST_TEST -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -Imain \
  test/test_sched.c main/sched_core.c main/net_core.c -lm -o "$tmp/test_sched"
"$tmp/test_sched"

cc -DCOSTEAN_HOST_TEST -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -Imain -Icomponents/qrcodegen \
  test/test_setup.c main/setup_core.c main/lcd_setup.c components/qrcodegen/qrcodegen.c -o "$tmp/test_setup"
# -Werror applies to the third-party encoder too; it builds cleanly.
if command -v zbarimg >/dev/null 2>&1; then
  "$tmp/test_setup" "$tmp"
else
  echo "zbarimg not installed: skipping QR decode check"
  "$tmp/test_setup"
fi

if ! command -v node >/dev/null 2>&1; then
  echo "node is required for the Logs UI tests" >&2
  exit 1
fi
TZ=America/Toronto node test/test_logs_ui.js
cc -DCOSTEAN_HOST_TEST -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -Imain -Icomponents/qrcodegen \
  test/test_b30_11.c main/touch_ui_core.c main/led_core.c main/config_store.c main/setup_core.c components/qrcodegen/qrcodegen.c -lm -o "$tmp/test_b30_11"
"$tmp/test_b30_11"


LVGL_LIB="${LVGL_HOST_LIB:-}"
LVGL_INC="${LVGL_HOST_INC:-}"
if [ -f "$LVGL_LIB" ]; then
  cc -DCOSTEAN_HOST_TEST -std=gnu11 -Wall -Wextra -Werror -g \
    -DLV_CONF_INCLUDE_SIMPLE -Imain -Icomponents/qrcodegen -I"$LVGL_INC" -I"$LVGL_INC/lvgl" \
    test/test_lvgl_ui.c main/lcd_ui_lvgl.c main/lcd_setup.c main/setup_core.c components/qrcodegen/qrcodegen.c \
    "$LVGL_LIB" -lm -o "$tmp/test_lvgl_ui"
  if command -v zbarimg >/dev/null 2>&1; then
    "$tmp/test_lvgl_ui" "$tmp" --zbar
  else
    "$tmp/test_lvgl_ui" "$tmp"
  fi
fi

python3 test/test_ui.py

cc -DCOSTEAN_HOST_TEST -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -Imain \
  test/test_chip_temp.c main/chip_temp.c main/bm1373_core.c main/safety_ctrl.c -lm -o "$tmp/test_chip_temp"
"$tmp/test_chip_temp"

cc -DCOSTEAN_HOST_TEST -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -Imain   test/test_chip_health.c main/chip_health.c main/chip_tuning.c main/bm1373_core.c main/config_store.c main/led_core.c -lm -o "$tmp/test_chip_health"
"$tmp/test_chip_health"

cc -DCOSTEAN_HOST_TEST -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -Imain   test/test_safe_start.c main/safe_start_core.c main/chip_health.c main/chip_tuning.c main/bm1373_core.c main/config_store.c main/led_core.c -lm -o "$tmp/test_safe_start"
"$tmp/test_safe_start"

node test/test_safe_start_ui.js
