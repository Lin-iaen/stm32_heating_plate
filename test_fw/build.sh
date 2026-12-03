#!/usr/bin/env bash
# 编译 STM32F103C8T6 烧录自检固件
# 产物: build/selftest.bin / build/selftest.hex / build/selftest.elf
set -eu
cd "$(dirname "$0")"

CC=arm-none-eabi-gcc
OBJCOPY=arm-none-eabi-objcopy
SIZE=arm-none-eabi-size

mkdir -p build

CFLAGS="-mcpu=cortex-m3 -mthumb -O1 -g -Wall -Wextra -ffunction-sections -fdata-sections -nostdlib"
LDFLAGS="-T stm32f103c8t6.ld -Wl,--gc-sections -Wl,-Map=build/selftest.map"

$CC $CFLAGS -c startup.s -o build/startup.o
$CC $CFLAGS -c main.c   -o build/main.o
$CC $CFLAGS $LDFLAGS build/startup.o build/main.o -o build/selftest.elf
$OBJCOPY -O binary build/selftest.elf build/selftest.bin
$OBJCOPY -O ihex   build/selftest.elf build/selftest.hex

echo "--- 体积 ---"
$SIZE build/selftest.elf
echo "--- 向量表首 8 字节（应为 栈顶 0x20005000 + 复位入口 0x0800xxxx）---"
arm-none-eabi-objdump -s -j .isr_vector build/selftest.elf | head -5
