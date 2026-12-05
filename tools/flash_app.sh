#!/usr/bin/env bash
# 逐页烧录 app 镜像到 STM32F103C8T6。
#
# ===================== 为什么不能整片写 =====================
#
# IWDG 约 1 秒超时,且跑在独立的 LSI 上 —— 内核被调试器 halt 时它照样
# 在数。整片 write_image 要几秒,中途必然被看门狗复位,表现为:
#
#     Error: flash write algorithm aborted by target
#     Error: timed out while waiting for target halted
#     [stm32f1x.cpu] halted due to debug-request, current mode: Handler HardFault
#
# 单页(1 KB)写入约 74 ms,远小于超时。所以在**每页**擦/写前踢一次
# IWDG(KR = 0xAAAA),就能安全写完整片。
#
# ===================== 为什么不用 verify_image =====================
#
# openocd 0.12 的 verify_image 只接受 <image> [address],**不支持** offset
# 与 length —— 多传的参数会被忽略,它总是校验整个镜像。所以这里改为
# "写单页临时文件 → dump_image 回读该页 → 逐字节比对",既能做到按页
# 校验,也能在失败时精确指出是哪一页。
#
# 用法:
#   ./tools/flash_app.sh firmware/app/app.bin          # 擦写并校验
#   ./tools/flash_app.sh verify firmware/app/app.bin   # 只校验不擦写
set -eu

APP_BASE=0x08003000
PAGE=1024
SPEED="${SWD_SPEED:-100}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

FIRMWARE="${1:-firmware/app/app.bin}"
VERIFY_ONLY=0
if [ "$FIRMWARE" = "verify" ]; then
  VERIFY_ONLY=1
  FIRMWARE="${2:-firmware/app/app.bin}"
fi

[ -f "$FIRMWARE" ] || { echo "固件不存在: $FIRMWARE" >&2; exit 1; }
FIRMWARE="$(readlink -f "$FIRMWARE")"

SIZE=$(stat -c %s "$FIRMWARE")
PAGES=$(( (SIZE + PAGE - 1) / PAGE ))
echo "镜像 $FIRMWARE: $SIZE 字节, $PAGES 页, 基址 $APP_BASE"

OCD=(/usr/bin/openocd -f interface/cmsis-dap.cfg -c "transport select swd"
     -f target/stm32f1x.cfg -c "adapter speed ${SPEED}")

# 踢 IWDG:KR 写 0xAAAA 重装计数器。内核 halt 时 LSI 仍在跑,不踢会被复位。
KICK="mww 0x40003000 0xAAAA"

fail=0
for i in $(seq 0 $(( PAGES - 1 ))); do
  offset=$(( i * PAGE ))
  len=$PAGE
  [ $(( offset + len )) -gt "$SIZE" ] && len=$(( SIZE - offset ))
  addr=$(printf "0x%08X" $(( APP_BASE + offset )))
  # 扇区号 = (地址 - 0x08000000) / 1024;app 在 0x08003000 即扇区 12 起。
  sector=$(( (APP_BASE + offset - 0x08000000) / PAGE ))

  page_bin="$WORK/page.bin"
  page_dump="$WORK/page.dump"
  python3 -c "
import sys
d=open(sys.argv[1],'rb').read()
open(sys.argv[2],'wb').write(d[int(sys.argv[3]):int(sys.argv[3])+int(sys.argv[4])])
" "$FIRMWARE" "$page_bin" "$offset" "$len"

  if [ "$VERIFY_ONLY" = "0" ]; then
    timeout 60 "${OCD[@]}" -c init -c halt \
      -c "$KICK" \
      -c "flash erase_sector 0 ${sector} ${sector}" \
      -c "$KICK" \
      -c "flash write_image ${page_bin} ${addr}" \
      -c shutdown >"$WORK/log" 2>&1 || true
    if grep -qE "^Error" "$WORK/log"; then
      echo "第 $i 页写入失败 (${addr})" >&2
      grep -E "^Error" "$WORK/log" | head -5 >&2
      fail=1
      break
    fi
  fi

  # 回读该页并逐字节比对。
  timeout 60 "${OCD[@]}" -c init -c halt -c "$KICK" \
    -c "dump_image ${page_dump} ${addr} ${len}" \
    -c shutdown >"$WORK/log" 2>&1 || true

  if ! python3 -c "
import sys
want=open(sys.argv[1],'rb').read(); got=open(sys.argv[2],'rb').read()
if len(want)!=len(got):
    print(f'长度不符: 期望 {len(want)} 实际 {len(got)}'); sys.exit(1)
bad=[k for k in range(len(want)) if want[k]!=got[k]]
if bad:
    k=bad[0]
    print(f'{len(bad)} 字节不同,首个在 +0x{k:X}: 期望 {want[k]:02X} 实际 {got[k]:02X}')
    sys.exit(1)
" "$page_bin" "$page_dump"; then
    echo "第 $i 页校验失败 (${addr}, ${len} 字节)" >&2
    fail=1
    break
  fi
  printf "  页 %2d/%d  ok  (%d 字节)\n" "$i" "$(( PAGES - 1 ))" "$len"
done

if [ "$fail" -ne 0 ]; then
  echo "烧录失败。" >&2
  exit 1
fi

echo
echo "全部 $PAGES 页校验通过。"
echo "复位内核用 SYSRESETREQ(不要用 reset halt,原因见 docs/硬件验证记录.md):"
echo "  openocd ... -c init -c halt -c 'mww 0xE000ED0C 0x05FA0004' -c shutdown"
