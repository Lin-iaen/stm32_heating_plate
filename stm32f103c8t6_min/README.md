# STM32F103C8T6 最小系统板原理图

使用 KiCad 绘制的 STM32F103C8T6 最小系统板原理图。**仅包含原理图，不包含 PCB。**

![原理图预览](preview.png)

## 文件说明

| 文件 | 说明 |
| --- | --- |
| `stm32f103c8t6_min.kicad_sch` | KiCad 原理图（主文件，KiCad 7 格式，KiCad 7/8/9 均可打开） |
| `stm32f103c8t6_min.kicad_pro` | KiCad 工程文件 |
| `stm32f103c8t6_min.pdf` | 原理图 PDF（A3） |
| `preview.png` | 原理图预览图 |
| `svg/stm32f103c8t6_min.svg` | 原理图 SVG |
| `stm32f103c8t6_min.net` | KiCad 网表，用于连接性验证 |
| `bom.csv` | 物料清单（按 Value/Footprint 分组） |
| `gen_sch.py` | 原理图生成脚本（可重新生成 `.kicad_sch`） |
| `verify_schematic.py` | 网表自动检查脚本 |

## 打开方式

1. 使用 KiCad 7.0 或更高版本打开 `stm32f103c8t6_min.kicad_pro`；
2. 或直接打开 `stm32f103c8t6_min.kicad_sch`；
3. 符号已内嵌在原理图缓存中，不依赖外部符号库即可正常显示。

## 设计规格

- **MCU**：STM32F103C8T6，LQFP-48，64KB Flash / 20KB RAM，最高 72MHz；
- **供电**：
  - USB Micro-B 5V 输入；
  - 2.54mm 排针 J7 外部 5V 输入（可选）；
  - AMS1117-3.3 LDO 将 5V 转为 3.3V；
  - 输入 10uF，输出 10uF + 100nF；
  - VDD ×3、VDDA、VBAT 均接 3.3V，并配置 100nF 去耦；VDDA 另加 1uF；
- **复位**：NRST 10k 上拉、100nF 对地、轻触按键 SW1 拉低复位；
- **时钟**：8MHz HSE 晶振 Y1 + 2×20pF 负载电容（PD0 = OSC_IN，PD1 = OSC_OUT）；
- **启动模式**：
  - BOOT0 通过 R2 10k 下拉，默认从 Flash 启动；
  - J6 短接可将 BOOT0 接 3.3V，进入系统存储器（串口）下载模式；
  - BOOT1 = PB2，通过 R3 10k 下拉；
- **USB**：USB Micro-B 的 D-/D+ 经 22R 串联电阻接 PA11/PA12，D+ 通过 R8 1.5k 上拉到 3.3V（STM32F103 枚举所需），VBUS 接 5V；
- **调试**：J5 为 5 针 SWD 接口（3V3、SWDIO=PA13、SWCLK=PA14、GND、NRST）；
- **指示**：
  - D1 电源指示灯（3.3V → 1k → LED → GND）；
  - D2 用户指示灯（3.3V → 1k → LED → PC13，低电平点亮）；
- **扩展排针**：
  - J3（1×20）：PA0–PA15、PB0–PB3；
  - J4（1×20）：3V3、5V、GND、PB4–PB15、PC13–PC15、PD0、PD1。

## 接口引脚定义

### J3（GPIO-A，1×20）

| 引脚 | 网络 | 引脚 | 网络 |
| --- | --- | --- | --- |
| 1 | PA0 | 11 | PA10 |
| 2 | PA1 | 12 | PA11 |
| 3 | PA2 | 13 | PA12 |
| 4 | PA3 | 14 | PA13 |
| 5 | PA4 | 15 | PA14 |
| 6 | PA5 | 16 | PA15 |
| 7 | PA6 | 17 | PB0 |
| 8 | PA7 | 18 | PB1 |
| 9 | PA8 | 19 | PB2 |
| 10 | PA9 | 20 | PB3 |

### J4（GPIO-B，1×20）

| 引脚 | 网络 | 引脚 | 网络 |
| --- | --- | --- | --- |
| 1 | +3V3 | 11 | PB11 |
| 2 | +5V | 12 | PB12 |
| 3 | GND | 13 | PB13 |
| 4 | PB4 | 14 | PB14 |
| 5 | PB5 | 15 | PB15 |
| 6 | PB6 | 16 | PC13 |
| 7 | PB7 | 17 | PC14 |
| 8 | PB8 | 18 | PC15 |
| 9 | PB9 | 19 | PD0 |
| 10 | PB10 | 20 | PD1 |

### J5（SWD，1×05）

| 引脚 | 网络 | 说明 |
| --- | --- | --- |
| 1 | +3V3 | 3.3V |
| 2 | PA13 | SWDIO |
| 3 | PA14 | SWCLK |
| 4 | GND | 地 |
| 5 | NRST | 复位 |

### J6 / J7

| 接口 | 引脚 | 网络 | 说明 |
| --- | --- | --- | --- |
| J6 | 1 | BOOT0 | 启动模式选择 |
| J6 | 2 | +3V3 | 短接 J6 时 BOOT0=1 |
| J7 | 1 | +5V | 外部 5V 输入 |
| J7 | 2 | GND | 外部地 |

## 物料清单

| 数量 | 位号 | 值 | 封装 |
| --- | --- | --- | --- |
| 1 | U1 | STM32F103C8Tx | LQFP-48 7×7mm P0.5mm |
| 1 | U2 | AMS1117-3.3 | SOT-223-3 |
| 2 | C1, C2 | 10uF | 0805 |
| 1 | C3 | 100nF | 0805 |
| 6 | C4–C7, C9, C10 | 100nF | 0603 |
| 1 | C8 | 1uF | 0603 |
| 2 | C11, C12 | 20pF | 0603 |
| 1 | Y1 | 8MHz 晶振 | HC-49 直插/贴片 |
| 3 | R1–R3 | 10k | 0603 |
| 2 | R4, R5 | 1k | 0603 |
| 2 | R6, R7 | 22R | 0603 |
| 1 | R8 | 1.5k | 0603 |
| 1 | D1 | 电源 LED | 0603 |
| 1 | D2 | 用户 LED | 0603 |
| 1 | SW1 | 复位按键 | TL3342 |
| 1 | J1 | USB Micro-B | Molex 105017-0001 |
| 2 | J3, J4 | 1×20 排针 | 2.54mm |
| 1 | J5 | 1×05 排针 | 2.54mm |
| 2 | J6, J7 | 1×02 排针 | 2.54mm |

> 封装仅用于原理图标注和后续 PCB 设计参考；本工程不包含 PCB。

## 验证结果

### 网表检查

```text
$ python3 verify_schematic.py
PASS: 47 nets, 48/48 MCU pins connected, all expected nets verified
```

检查内容包括：

- U1 的 48 个引脚全部连接；
- +5V、+3V3、GND 电源网络成员正确；
- NRST、BOOT0、PB2、PD0/PD1、USB、LED、SWD 网络正确；
- J3/J4/J5 每个引脚对应的网络正确；
- 除 USB ID 引脚（已放置 no-connect 标记）外，没有悬空引脚。

### ERC

使用 KiCad 9.0.7 执行 ERC：

- **电气规则错误：0**；
- 仅有若干 `lib_symbol_mismatch` 警告，原因是本原理图内嵌了 KiCad 7 格式的符号缓存，而执行 ERC 的 KiCad 9 使用了较新的符号库格式。该警告不影响电气连接，也不影响在 KiCad 7 中打开和编辑。

## 重新生成原理图

```bash
python3 gen_sch.py
kicad-cli sch export pdf -o stm32f103c8t6_min.pdf stm32f103c8t6_min.kicad_sch
```

`gen_sch.py` 会从系统 KiCad 符号库读取符号定义并内嵌到原理图中，因此生成的 `.kicad_sch` 是自包含的。

## 备注

- 本设计为最小系统板，未包含 USB ESD 保护、电源防反接、LSE 32.768kHz 晶振等可选电路；
- 如需量产，建议补充 USB ESD、保险丝、TVS 和电源滤波；
- 原理图仅用于学习/验证，PCB 需另行设计。
