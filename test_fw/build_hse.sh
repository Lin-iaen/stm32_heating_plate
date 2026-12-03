#!/usr/bin/env bash
# 编译 HSE 晶振验证固件
set -eu
cd "$(dirname "$0")"
CC=arm-none-eabi-gcc
OBJCOPY=arm-none-eabi-objcopy
SIZE=arm-none-eabi-size
mkdir -p build
CFLAGS="-mcpu=cortex-m3 -mthumb -O1 -g -Wall -Wextra -ffunction-sections -fdata-sections -nostdlib"
LDFLAGS="-T stm32f103c8t6.ld -Wl,--gc-sections -Wl,-Map=build/hse.map"
$CC $CFLAGS -c startup.s    -o build/startup_hse.o
$CC $CFLAGS -c main_hse.c   -o build/main_hse.o
$CC $CFLAGS $LDFLAGS build/startup_hse.o build/main_hse.o -o build/hse_test.elf
$OBJCOPY -O binary build/hse_test.elf build/hse_test.bin
$OBJCOPY -O ihex   build/hse_test.elf build/hse_test.hex
echo "--- 体积 ---"
$SIZE build/hse_test.elf
