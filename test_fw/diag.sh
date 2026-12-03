#!/usr/bin/env bash
# SWD 连接状态判定 —— 区分「没连上」「连上了但内核在复位」「一切正常」三种情况
# 用法: ./diag.sh
set -u
cd "$(dirname "$0")"

OUT=$(timeout 30 /usr/bin/openocd -f interface/cmsis-dap.cfg \
        -c "transport select swd" -f target/stm32f1x.cfg -c "adapter speed 100" \
        -c "init" -c "mdw 0xE000EDF0 1" -c "mdw 0xE000ED00 1" \
        -c "mdw 0x08000000 1" -c "mdw 0x1FFFF7E0 1" -c "shutdown" 2>&1)

echo "$OUT" | grep -E 'DPIDR|Cortex-M|^0x|external reset|Error' | sed 's/^/  /'
echo

if echo "$OUT" | grep -q 'cannot read IDR\|unable to find a matching CMSIS-DAP'; then
    echo "判定: SWD 物理层不通"
    echo "  -> 查 3V3 / GND / SWDIO(PA13) / SWCLK(PA14) 四根线是否真正接到芯片引脚"
    exit 2
fi

DHCSR=$(echo "$OUT" | grep -oE '^0xe000edf0: [0-9a-f]{8}' | awk '{print "0x"$2}' | head -1)
FLASH=$(echo "$OUT" | grep -oE '^0x08000000: [0-9a-f]{8}' | awk '{print "0x"$2}' | head -1)
HALTED=$(echo "$OUT" | grep -c 'S_HALT')

echo "DHCSR = ${DHCSR:-读不到}   Flash首字 = ${FLASH:-读不到}"
echo

# DHCSR bit25 = S_RESET_ST，bit17 = S_HALT
RESET_BIT=$(( (16#${DHCSR#0x}) >> 25 & 1 ))
HALT_BIT=$(( (16#${DHCSR#0x}) >> 17 & 1 ))

if [ "$RESET_BIT" = "1" ] && [ "$FLASH" = "0x00000000" ]; then
    echo "判定: SWD 通了、芯片认出来了，但内核一直处于复位态"
    echo "  证据: DHCSR.S_RESET_ST=1；Flash/UID/FlashSize 全部读 0（总线没起来）"
    echo "  -> 查 NRST 是否被拉住、VDD 是否真的到了 3.3V"
    exit 3
elif [ "$HALT_BIT" = "1" ]; then
    echo "判定: 正常，内核已停住，可以烧录 -> ./flash.sh"
    exit 0
else
    echo "判定: 不可归类，把上面输出完整发出来"
    exit 1
fi
