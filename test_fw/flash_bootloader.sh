#!/usr/bin/env bash
# 烧录 OTA bootloader 到 0x08000000（12 KB），供后续蓝牙 OTA 使用
# 来源: /home/lin/stm32f103c8t6-OTA-tool
# 用法:
#   ./flash_bootloader.sh          -> 烧 release/bootloader-v0.1.4.bin
#   ./flash_bootloader.sh verify   -> 只回读校验，不写
#   ./flash_bootloader.sh <bin>    -> 烧指定镜像
set -eu
cd "$(dirname "$0")"

OTA_DIR="/home/lin/stm32f103c8t6-OTA-tool"
RELEASE_BIN="$OTA_DIR/release/bootloader-v0.1.4.bin"
BUILT_BIN="$OTA_DIR/firmware/bootloader/bl.bin"

ARG="${1:-}"
MODE="flash"
FIRMWARE="$RELEASE_BIN"
case "$ARG" in
  "")      ;;
  verify)  MODE="verify" ;;
  *)       FIRMWARE="$ARG" ;;
esac

[ -f "$FIRMWARE" ] || { echo "镜像不存在: $FIRMWARE"; exit 1; }

OPENOCD_ARGS=(
  -f interface/cmsis-dap.cfg
  -c "transport select swd"
  -f target/stm32f1x.cfg
  -c "adapter speed 1000"
  -c "init" -c "halt"
  -c "flash probe 0"
)

if [ "$MODE" = "verify" ]; then
  /usr/bin/openocd "${OPENOCD_ARGS[@]}" \
    -c "echo \"--- 回读校验 ---\"" \
    -c "verify_image ${FIRMWARE} 0x08000000" \
    -c shutdown
  exit 0
fi

echo "镜像: $FIRMWARE ($(stat -c%s "$FIRMWARE") 字节)"
/usr/bin/openocd "${OPENOCD_ARGS[@]}" \
  -c "echo \"--- 全片擦除 ---\"" \
  -c "flash erase_sector 0 0 last" \
  -c "echo \"--- 写入 bootloader @ 0x08000000 ---\"" \
  -c "flash write_image erase ${FIRMWARE} 0x08000000" \
  -c "echo \"--- 回读校验 ---\"" \
  -c "verify_image ${FIRMWARE} 0x08000000" \
  -c "echo \"--- 复位运行 ---\"" \
  -c "reset run" \
  -c shutdown

cat <<'EOF'

烧录完成。此时 0x08003000 处没有 App，bootloader 会停在 DFU 模式等待蓝牙 OTA。
注意：DFU 模式下 PC13 只在上电瞬间翻转一次后保持常亮（心跳周期约 54 分钟），
这不是故障。USART1(PA9/PA10) 已配好 115200 8N1，等 BLE 模块的 OTA 帧。
EOF
