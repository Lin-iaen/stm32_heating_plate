# STM32F103C8T6 恒温加热台（ESP8266 开源方案迁移版）

本目录是在工作区已有的开源加热台原理图（`../heating_plate_schematic/`，主控 ESP8266 / ESP-12F）
基础上，把主控 **移植替换为 STM32F103C8T6** 后的完整原理图工程。

迁移目标（对应需求）：

| 需求 | 实现 |
| --- | --- |
| 主控换成 STM32F103C8T6 | `U1 = STM32F103C8Tx`（LQFP-48，72MHz，64KB Flash / 20KB RAM） |
| **PA9 / PA10 引出接蓝牙模块** | `PA9 = USART1_TX`、`PA10 = USART1_RX` → 4 脚蓝牙模块排针 `CN2`（含 `JP1` 3.3V/5V 供电选择） |
| **四脚 0.96 寸 OLED** | 4 脚 I2C OLED 排针 `CN1`（GND / 3V3 / SCL / SDA）接 `PB6`/`PB7`，替换原 0.91" OLED |
| **3 脚拨轮开关** | 3 脚旋转编码器 `SW2`（A / B / C），A=`PA0`、B=`PA1`、C=GND，替换原 EC11 |
| 引脚合理分配 | 按外设复用分配（I2C1 / USART1 / ADC / 定时器 PWM / SWD / EXTI），见下文引脚表 |
| 理解核心电路并做合理改动 | 保留市电输入、可控硅加热驱动、风扇驱动、NTC 测温、DC 电源树，按 3.3V MCU 特性改写 ADC 前端与 USB/下载部分 |

![原理图预览](preview.png)

## 目录结构

```text
stm32_heating_plate/
├── README.md                         # 本文件
├── heating_plate_stm32.kicad_sch     # 原理图（主文件，KiCad 7 格式，KiCad 7/8/9 均可打开）
├── heating_plate_stm32.kicad_pro     # KiCad 工程文件
├── heating_plate_stm32.pdf           # 原理图 PDF（A2）
├── heating_plate_stm32.net           # KiCad 网表（用于连接性验证）
├── preview.png                       # 原理图预览图
├── svg/heating_plate_stm32.svg       # 原理图 SVG
├── bom.csv                           # 物料清单（按位号）
├── gen_sch.py                        # 原理图生成脚本（可重新生成 .kicad_sch）
├── verify_schematic.py               # 网表自动检查脚本
├── sim_net.py                        # 本地连接性模拟（短路/未命名网络检查）
├── audit_pins.py                     # 检查引脚落在导线中间的情况
├── make_bom.py                       # 从网表生成 bom.csv
└── erc.rpt                           # ERC 报告
```

打开命令（KiCad 7/8/9 均可）：

```bash
kicad ~/加热台复刻/stm32_heating_plate/heating_plate_stm32.kicad_pro
```

## 1. 原开源方案（ESP8266）单元电路理解

原工程 `../heating_plate_schematic/` 的 v2.0 版以 **ESP-12F（ESP8266MOD，U20）** 为主控，
使用 EDA 网络表分析后，其单元电路如下：

| 单元 | 关键器件 | 连接与作用 |
| --- | --- | --- |
| 市电输入 | `AC2`(L/N/E 端子)、`F2`(2A 自恢复保险)、`S2`(船型开关) | L→保险→开关→“开关后火线 L”；N、E 直接引出 |
| AC-DC 供电 | `U19` 5V/700mA 隔离模块 | L/N → +5V / GND，给可控硅光耦、风扇、LDO 供电 |
| 3.3V 稳压 | `U14` RT9013-33GB | +5V → 3.3V，供 ESP、OLED、编码器等 |
| 加热驱动 | `Q16` BT138-600 可控硅、`U17` MOC3041 过零光耦、`Q15` AO3400、`R48/R50`(360Ω)、`R49`+`C12` RC 吸收 | ESP GPIO14(PWM)→AO3400→MOC3041→BT138 控制加热片；过零触发，软件按周期数/通断调功（非相位斩波） |
| NTC 测温 | 外部 NTC(`J8`)、`R41/R42/R43` 分压、`Q13/Q14` AO3401 P-MOS 量程切换 | ESP 单 ADC 脚(0–1V) 自动量程测量加热片温度 |
| 风扇驱动 | `Q12` AO3400、`D7` 续流、`J7` 风扇座 | ESP GPIO15 → 低边 PWM 调速 |
| 显示 | `U16` 0.91" OLED（4 脚 I2C） | ESP GPIO12/13(SCL/SDA) |
| 人机交互 | `SW3` EC11 旋转编码器（A/B/C 三信号） | ESP GPIO4/5/2 |
| 下载/调试 | `U18` CH340C USB 转串口、USB-C、自动下载三极管 | 给 ESP 烧录程序 |

## 2. 迁移后的整机架构（STM32F103C8T6）

改造后各单元仍然保留，主控相关的改动：

```text
市电 L/N/E ──保险 F1──开关 S1──┬── AC-DC 5V 模块 PS1 ── +5V ──┬── MOC3041 光耦 LED
                               │                              └── AMS1117-3.3 (U2) ── +3V3
                               └── 可控硅 Q1(BT138) ── 加热片 P1
USB Type-C ── VBUS ──D2(SS34)── +5V        (肖特基 ORing，防止倒灌)

STM32F103C8T6 (U1)
 ├─ PA8  ── R5/Q2 ── U3(MOC3041) ── Q1(BT138) ── 加热片   加热 PWM / 过零调功
 ├─ PB0  ── R11/Q3 ── D1/CN4                              风扇 PWM（低边）
 ├─ PA4  ── R15 ── NTC 分压节点 ── CN3(NTC)               NTC 温度 ADC
 ├─ PA5/PA6 ── Q4/Q5(P-MOS)                                NTC 量程切换
 ├─ PB6/PB7 ── I2C1 ── CN1(0.96" OLED)                    显示
 ├─ PA0/PA1 ── SW2(A/B), C=GND                            3 脚拨轮开关
 ├─ PA9/PA10 ─ USART1 ── CN2(蓝牙模块)                    蓝牙通信
 ├─ PA13/PA14 ─ SWDIO/SWCLK ── CN5                        下载/调试
 ├─ PB2/BOOT1 ── R27(10k) ── GND                          BOOT1 下拉（串口 ISP）
 └─ PC13 ── D3 状态灯；NRST/BOOT0/8MHz 晶振 等最小系统电路
```

## 3. STM32F103C8T6 引脚分配表（全部 48 脚）

| 脚 | 名称 | 网络 | 功能 / 说明 |
| --- | --- | --- | --- |
| 1 | VBAT | +3V3 | 备份电源接 3.3V |
| 2 | PC13 | STATUS_LED | 状态指示灯（低点亮） |
| 3 | PC14 | — | 未用（no-connect） |
| 4 | PC15 | — | 未用（no-connect） |
| 5 | PD0/OSC_IN | OSC_IN | 8MHz 晶振 |
| 6 | PD1/OSC_OUT | OSC_OUT | 8MHz 晶振 |
| 7 | NRST | NRST | 复位（10k 上拉 + 100nF + 按键） |
| 8 | VSSA | GND | 模拟地 |
| 9 | VDDA | +3V3 | 模拟电源（100nF + 1uF） |
| 10 | PA0 | ENC_A | 拨轮开关 A（TIM2_CH1 / EXTI0） |
| 11 | PA1 | ENC_B | 拨轮开关 B（TIM2_CH2 / EXTI1） |
| 12 | PA2 | — | 未用 |
| 13 | PA3 | — | 未用 |
| 14 | PA4 | NTC_ADC | NTC 温度 ADC（ADC1_IN4） |
| 15 | PA5 | NTC_R1 | NTC 量程开关 1（P-MOS 栅极） |
| 16 | PA6 | NTC_R2 | NTC 量程开关 2（P-MOS 栅极） |
| 17 | PA7 | — | 未用 |
| 18 | PB0 | FAN_PWM | 风扇 PWM（TIM3_CH3） |
| 19 | PB1 | — | 未用 |
| 20 | PB2/BOOT1 | BOOT1 | 10k 下拉；BOOT0=1 时确保从系统存储器启动串口 ISP |
| 21 | PB10 | — | 未用 |
| 22 | PB11 | — | 未用 |
| 23 | VSS | GND | 数字地 |
| 24 | VDD | +3V3 | 数字电源 |
| 25 | PB12 | — | 未用 |
| 26 | PB13 | — | 未用 |
| 27 | PB14 | — | 未用 |
| 28 | PB15 | — | 未用 |
| 29 | PA8 | HEATER_PWM | 加热 PWM（TIM1_CH1） |
| 30 | **PA9 / USART1_TX** | **BT_RXD** | **接蓝牙模块 RXD** |
| 31 | **PA10 / USART1_RX** | **BT_TXD** | **接蓝牙模块 TXD** |
| 32 | PA11 | — | 未用（USB_DM，预留） |
| 33 | PA12 | — | 未用（USB_DP，预留） |
| 34 | PA13 | SWDIO | SWD 数据 |
| 35 | VSS | GND | 数字地 |
| 36 | VDD | +3V3 | 数字电源 |
| 37 | PA14 | SWCLK | SWD 时钟 |
| 38 | PA15 | — | 未用 |
| 39 | PB3 | — | 未用 |
| 40 | PB4 | — | 未用 |
| 41 | PB5 | — | 未用 |
| 42 | PB6 | OLED_SCL | OLED I2C1_SCL |
| 43 | PB7 | OLED_SDA | OLED I2C1_SDA |
| 44 | BOOT0 | BOOT0 | 10k 下拉，JP2 短接进串口下载 |
| 45 | PB8 | — | 未用 |
| 46 | PB9 | — | 未用 |
| 47 | VSS | GND | 数字地 |
| 48 | VDD | +3V3 | 数字电源 |

> 共使用 28 脚（GPIO 14 + 电源 9 + 复位/BOOT0/BOOT1/晶振 5），其余 20 脚标记 no-connect。
> 相比 ESP-12F 仅约 11 个可用 GPIO，STM32F103C8T6 引脚余量充足，因此可把
> 显示、编码器、蓝牙、ADC、PWM 全部独立分配，不再需要像 ESP 那样把下载串口
> 与功能引脚复用。

## 4. 迁移时做的“合理改动”

1. **ADC 前端（ESP 0–1V → STM32 12-bit 3.3V）**
   原方案 ESP8266 的 ADC 只有 0–1V、10 bit，必须用 `620k/18k/1.5k` 大分压并用
   `Q13/Q14` 切换量程；STM32F103 的 ADC 为 12 bit、量程 0–3.3V。这里把量程电阻网络
   改为 `91k / 9.1k / 1k` 三级（全关≈101k、Q4 开≈10k、Q5 开≈1k），覆盖低温/中温/高温
   三段，充分利用 12-bit 分辨率；ADC 节点加 `100nF` 滤波。
2. **USB / 下载接口**
   原方案的 USB-C + CH340C 是给 ESP8266 做串口烧录用的。迁移后：
   - USB-C 只保留 **5V 供电 + CC 5.1k**（数据脚 no-connect），经 `D2(SS34)` 肖特基
     ORing 到 +5V 母线；
   - 程序下载改用 **SWD（`CN5`）**；
   - `PA9/PA10` 作为蓝牙通道，同时兼作 STM32 内置串口 ISP（配合 `BOOT0`/`JP2`）；
   - **注意**：D2 正向压降约 0.4V，USB 单独供电时 +5V 母线约 4.6V，仍在 AMS1117-3.3
     的压差范围内；若需要更低损耗，可改用理想二极管 ORing。
3. **显示 0.91" → 0.96"**：接口完全一致（4 脚 I2C），仅更换 4 脚座 `CN1` 并加 I2C 上拉。
4. **人机交互 EC11 → 3 脚拨轮开关**：保留 A/B/C 三线接法（`PA0`/`PA1`/GND），加
   10k 上拉与 10nF 消抖，支持定时器编码器模式或 EXTI 中断 quadrature 解码。
5. **蓝牙供电选择**：蓝牙模块（HC-05/JDY 等）VCC 常见 3.6–6V 或 3.3V，这里用
   3 脚跳线 `JP1` 选择 3.3V 或 5V，逻辑电平始终跟随 3.3V MCU。
6. **驱动级适配 3.3V**：加热与风扇低边 MOSFET 选用 `AO3400A`（Vgs(th)≈1.4V，
   3.3V 可完全导通）；P-MOS 量程开关用 `AO3401A`，栅极默认上拉到 3.3V 保证复位期间关断。
7. **电源去耦与最小系统**：补齐 VDD/VDDA/VBAT 去耦（每脚 100nF，VDDA 另加 1uF，
   总储能 10uF）、NRST 复位、BOOT0、8MHz HSE 晶振、SWD。
8. **BOOT1 下拉**：STM32F1 在 `BOOT0=1` 时还会采样 `BOOT1`（PB2）。本设计在 PB2 加
   `R27=10k` 下拉，确保串口 ISP 进入系统存储器；PB2 不再作为普通 GPIO 使用。
9. **关键器件/封装修正**：`Q1` 使用 `TO-220-3_Vertical`（BT138-600 为 TO-220AB，
   不是 2 脚 D2PAK）；`F1` 使用 5×20mm 保险丝座；`AC1`/`P1`/`PS1` 使用 5.08mm
   端子；`S1` 只保留两个焊盘，实际接外部 250VAC 开关；`R7` 改为 180Ω
   （MOC3041 LED 约 21mA，兼顾触发门限与寿命）；`D1`/`D2` 均改为 SS34 肖特基二极管
   （D1 风扇续流，D2 USB/PS1 ORing）。
10. **调功方式**：MOC3041 是过零触发光耦，不能做相位斩波；加热控制应采用周期数
    或通断时间比例（burst / time-proportional）方式，避免误导为 phase dimming。

### ESP8266 → STM32 对应关系

| 原 ESP8266 信号 | 原引脚 | 迁移后 STM32 引脚 | 说明 |
| --- | --- | --- | --- |
| PWM（加热） | GPIO14 | PA8 / TIM1_CH1 | 经 AO3400 + MOC3041 驱动 BT138 |
| FAN（风扇） | GPIO15 | PB0 / TIM3_CH3 | 低边 PWM |
| ADC（NTC） | ADC(TOUT) | PA4 / ADC1_IN4 | 12-bit，配合量程开关 |
| 量程 1 | GPIO16 | PA5 | P-MOS 栅极 |
| 量程 2 | IO0 | PA6 | P-MOS 栅极 |
| SCL（OLED） | GPIO12 | PB6 / I2C1_SCL | 4 脚 0.96" OLED |
| SDA（OLED） | GPIO13 | PB7 / I2C1_SDA | 4 脚 0.96" OLED |
| SWA（编码器 A） | IO4 | PA0 | 3 脚拨轮开关 |
| SWB（编码器 B） | IO5 | PA1 | 3 脚拨轮开关 |
| SW（编码器 C） | IO2 | GND | 拨轮开关公共端 |
| TXD0 / RXD0 | GPIO1/3 | **PA9 / PA10 (USART1)** | 接蓝牙模块 |
| 复位 | RST | NRST | 10k+100nF+按键 |
| 晶振 | —— | PD0/PD1 + 8MHz | 原 ESP 用内部/无源晶振，STM32 用 8MHz HSE |

## 5. 原理图生成与验证

重新生成原理图：

```bash
cd ~/加热台复刻/stm32_heating_plate
python3 gen_sch.py
kicad-cli sch export netlist --format kicadsexpr -o heating_plate_stm32.net heating_plate_stm32.kicad_sch
kicad-cli sch export pdf -o heating_plate_stm32.pdf heating_plate_stm32.kicad_sch
```

`gen_sch.py` 会从系统 KiCad 符号库读取符号定义并内嵌到原理图中，因此生成的
`.kicad_sch` 自包含，不依赖外部符号库。已用 KiCad 7.0.11 和 KiCad 9.0.7
分别成功导出网表与 PDF；`erc.rpt` 由 KiCad 9.0.7 生成。

### 网表检查

```text
$ python3 verify_schematic.py
PASS: 73 nets, 48/48 MCU pins accounted for, all functional blocks verified
      PA9/PA10 -> Bluetooth(CN2); 4-pin OLED(CN1) on PB6/PB7; 3-pin rotary(SW2) on PA0/PA1/GND
```

检查内容包括：

- U1 的 48 个引脚全部出现（连接或显式 no-connect）；
- `PA9`→`CN2`(蓝牙 RXD)、`PA10`→`CN2`(蓝牙 TXD)，且未被其它网络占用；
- `CN1` 为 4 脚 OLED，`PB6`/`PB7` 为 I2C，带 4.7k 上拉；
- `SW2` 为 3 脚（A/B/C），A=`PA0`、B=`PA1`、C=GND，带 10k 上拉和 10nF 消抖；
- 市电输入 / 可控硅加热 / 风扇 / NTC / 电源树每个网络的成员正确；
- 无多余的单节点（悬空）网络；
- `bom.csv` 共 69 个位号，所有封装均能在 KiCad 库中找到。

### ERC

使用 KiCad 9.0.7 执行 ERC（`erc.rpt`）：

- **电气规则错误：0**；
- 63 条 `lib_symbol_mismatch` 警告，原因是本原理图内嵌的是 KiCad 7 格式的符号缓存，
  而执行 ERC 的 KiCad 9 使用较新的符号库格式；该警告不影响电气连接，也不影响在
  KiCad 7 中打开编辑（与 `../stm32f103c8t6_min/` 的情况一致）；
- 使用 `--severity-error --exit-code-violations` 复跑时 **0 条违规，退出码 0**。

> `erc.rpt` 底部显示的“63 个错误 0 个警告”是 `--severity-all` 把 warning 一并
> 计入总数后的统计文本，并不是 63 个电气错误；按 severity-error 过滤后为 0。

## 6. 注意事项

- 本页含 **220V 市电** 与可控硅强电部分，调试务必使用隔离变压器并注意安全间距；
- 市电侧已改用 5.08mm 端子、5×20mm 保险丝座和外接开关焊盘；实际 PCB 仍必须按
  250VAC 加强绝缘设计，保险丝、开关、端子应选用有安规认证的器件；
- 工程**仅包含原理图，不包含 PCB**；PCB 需按强/弱电分区另行设计（爬电距离、开槽、阻焊等）；
- USB 与 PS1 通过 D2 肖特基 ORing，可同时接入而不倒灌；但 USB 单独供电时 5V 母线
  约 4.6V，若风扇/蓝牙模块对 5V 要求严格，请以 PS1 供电为准；
- `Q1` BT138 需按加热片功率加散热片；MOC3041 为过零型，软件调功请用周期数/通断比例；
- `bom.csv` 中蓝牙模块、OLED、NTC、AC-DC 模块、端子/开关等为规格描述，采购时需按
  电压/电流/安规/尺寸选型；
- 蓝牙模块、OLED、NTC、风扇均通过排针/端子外接，具体引脚定义见原理图丝印与本文档；
- 若使用带按键的 5 脚编码器，可把按键两端接到空闲 GPIO（如 `PA2`）与 GND，
  但本设计按需求使用 **3 脚拨轮开关**，不占用按键引脚。
