#!/usr/bin/env bash
# 烧录 STM32F103C8T6 自检固件
# 用法: ./flash.sh              -> 烧 build/selftest.bin 并复位运行
#       ./flash.sh verify       -> 只校验不清写
set -eu
cd "$(dirname "$0")"

FIRMWARE="${1:-build/selftest.bin}"
[ "$FIRMWARE" = "verify" ] && FIRMWARE="build/selftest.bin"
[ -f "$FIRMWARE" ] || { echo "固件不存在: $FIRMWARE，先跑 ./build.sh"; exit 1; }

/usr/bin/openocd \
  -f interface/cmsis-dap.cfg \
  -c "transport select swd" \
  -f target/stm32f1x.cfg \
  -c "adapter speed 1000" \
  -c "init" \
  -c "halt" \
  -c "echo \"--- 目标已连接，芯片标识 ---\"" \
  -c "mdw 0xE0042000 1" \
  -c "flash probe 0" \
  -c "echo \"--- 擦除 ---\"" \
  -c "flash erase_sector 0 0 last" \
  -c "echo \"--- 写入 ---\"" \
  -c "flash write_image erase ${FIRMWARE} 0x08000000" \
  -c "echo \"--- 回读校验 ---\"" \
  -c "verify_image ${FIRMWARE} 0x08000000" \
  -c "echo \"--- 复位运行 ---\"" \
  -c "reset run" \
  -c "shutdown"

echo
echo "烧录完成。板上 PC13 状态灯应开始 1 秒闪一次；PA9 串口 115200 每秒发 STM32 OK。"
