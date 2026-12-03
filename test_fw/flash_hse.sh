#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")"
/usr/bin/openocd -f interface/cmsis-dap.cfg \
  -c "transport select swd" -f target/stm32f1x.cfg -c "adapter speed 1000" \
  -c "init" -c "halt" \
  -c "flash write_image erase build/hse_test.bin 0x08000000" \
  -c "verify_image build/hse_test.bin 0x08000000" \
  -c "reset run" -c "shutdown"
