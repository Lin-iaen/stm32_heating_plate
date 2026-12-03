#!/usr/bin/env bash
# SWD 连通自检 —— 烧录前先确认 DAPLink 能读到目标芯片
# 用法: ./probe_swd.sh [kHz]      默认 100 kHz，连上后可以改 4000
set -u
SPEED="${1:-100}"

/usr/bin/openocd \
  -f interface/cmsis-dap.cfg \
  -c "transport select swd" \
  -f target/stm32f1x.cfg \
  -c "adapter speed ${SPEED}" \
  -c "init" \
  -c "halt" \
  -c "echo \"--- DPIDR / 芯片标识 ---\"" \
  -c "mdw 0xE0042000 1" \
  -c "echo \"--- flash 容量 ---\"" \
  -c "flash probe 0" \
  -c "echo \"--- flash 首 4 字（判断是否空片 0xFFFFFFFF）---\"" \
  -c "mdw 0x08000000 4" \
  -c "shutdown"
