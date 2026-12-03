#!/usr/bin/env bash
# 通过 VG6328A(XLBLE) 蓝牙模块做无线 OTA
# 用法:
#   ./ota_ble.sh <firmware.bin|firmware.hex>
#   ./ota_ble.sh info
#   ./ota_ble.sh monitor 10
#
# 模块是 split 布局：ffe1 只写 / ffe2 只通知，fwb 会自动识别。
set -eu

BLE_ADDR="${BLE_ADDR:-33:0B:01:2D:57:59}"
OTA_DIR="/home/lin/stm32f103c8t6-OTA-tool"
FWB="$OTA_DIR/.venv/bin/fwb"

# 这台机器装了 ROS jazzy，PYTHONPATH 里有 /opt/ros/jazzy，会污染 venv 的 import
run_fwb() { env -u PYTHONPATH "$FWB" "$@"; }

[ -x "$FWB" ] || { echo "找不到 fwb: $FWB"; exit 1; }

case "${1:-}" in
  ""|-h|--help)
    sed -n '2,10p' "$0"; exit 0 ;;
  info)
    run_fwb info --ble "$BLE_ADDR" ;;
  monitor)
    run_fwb monitor --ble "$BLE_ADDR" --n "${2:-10}" ;;
  *)
    FW="$1"
    [ -f "$FW" ] || { echo "镜像不存在: $FW"; exit 1; }
    echo "目标: $BLE_ADDR"
    echo "镜像: $FW ($(stat -c%s "$FW") 字节)"
    run_fwb ota "$FW" --ble "$BLE_ADDR"
    echo
    echo "--- 升级后确认 ---"
    run_fwb info --ble "$BLE_ADDR"
    ;;
esac
