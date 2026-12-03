# 加热台复刻 — STM32F103C8T6

把开源 ESP8266 恒温加热台**重做**成 STM32F103C8T6 + 蓝牙 OTA 的版本:
同一套硬件拓扑,重新设计的固件、重新推导的测温和控温算法。

> **当前状态:硬件验证阶段。** 显示、编码器、蓝牙 OTA 已验证通过;
> 测温前端(NTC 分压电阻)和高压段(可控硅、光耦)尚未装配,
> 因此**加热闭环还没有跑过**。见 [进度](#进度) 一节。

---

## 这是什么

一块 68 × 70 mm 的恒温加热台,220 V / 200 W,用于 SMT 回流焊和预热。
原版用 ESP8266;本版换成 STM32F103C8T6,理由是**实时性和安全性**:

- NTC 采样、过零触发、看门狗都需要确定性时序,ESP8266 的 WiFi 协议栈会插队
- 原版没有看门狗。可控硅一旦停在导通态会持续加热到烧红 —— 这是唯一
  会造成火灾的失效模式,本版用 IWDG 兜底
- 无线升级改用 BLE 而不是 WiFi:不需要配网、不需要连路由器、
  出厂就能升级

---

## 硬件

主控板是自绘的,原理图在 `stm32_heating_plate/`。

### 引脚分配(以嘉立创最新网表为准)

来源:`Netlist_Schematic1_2026-12-03.tel`,逐引脚核对。

| MCU | 网络 | 连接 | 用途 |
|---|---|---|---|
| PA1 | `LEFT` | SW2.B | EC11 B 相 |
| PA2 | `PA2` / `SW2.A` | SW2.A | EC11 A 相 |
| PA3 | `PA3` / `SW2.E` | SW2.E | EC11 按键(按下接地) |
| PA4 | `NTC_ADC` | C8 100nF、R9 1K | ADC1_IN4,测 NTC |
| PA5 | `NTC_R1` | R3 1K → Q1 栅极 | NTC 量程开关 1 |
| PA6 | `NTC_R2` | R8 1K → Q2 栅极 | NTC 量程开关 2 |
| PA8 | `HEATER_PWM` | R15 10R → Q5 → MOC3041 | 加热控制 |
| PA9 | `BT_RX` | H1.5 | USART1_TX → 蓝牙 |
| PA10 | `BT_TX` | H1.4 | USART1_RX ← 蓝牙 |
| PB0 | `FAN_PWM` | R22 10R → Q4 → CN5 | 风扇 |
| PB6 | `SCL` | CN4.3、R12 4.7K↑ | OLED I2C1 |
| PB7 | `SDA` | CN4.4、R13 4.7K↑ | OLED I2C1 |
| PC13 | `PC13` | LED1 | 状态灯(低电平亮) |

### 一个关键限制:200 W 最多到 250 °C

这是算出来的结论,不是保守估计。热平衡方程:

```
P_in = (T - T_amb)/Rth + εσA(T⁴ - T_amb⁴)
```

用「200 W 满功率稳在 250 °C」(加热片标称)反解 Rth:

```
辐射 @250 °C = 5e-10 × (523⁴ - 298⁴) = 33.5 W
传导承担     = 200 - 33.5 = 166.5 W
Rth         = (250-25)/166.5 = 1.351 K/W
```

代回方程算各温度所需占空比:

| 目标 | 所需功率 | 占空比 | 可行性 |
|---|---|---|---|
| 140 °C | 95.7 W | 479‰ | ✓ |
| 200 °C | 150.6 W | 753‰ | ✓ |
| 220 °C | 169.9 W | 850‰ | ✓ |
| **250 °C** | **200.0 W** | **1000‰** | **满功率,刚好** |
| 265 °C | 215.6 W | 1078‰ | ✗ 超量程 |
| 280 °C | 231.6 W | 1158‰ | ✗ 超量程 |

三个直接后果:

1. **回流曲线峰值设为 250 °C,不是常规的 265 °C**。设 265 会让状态机
   永远等不到"到达峰值",回流阶段长时间满功率干烧。无铅焊膏要求
   245–260 °C,250 偏低但可用。
2. **安全阈值 265/280 °C 在正常工作时到不了**。这是好事:一旦触发,
   说明测温或控制出了问题,而不是"温度跑高了"。
3. **想要更高温度必须换更大功率的加热片**,改软件没有用。

首次整定时忽略了辐射,得到 Rth=1.125 K/W,于是仿真显示 250 °C 需要
233 W —— 比满功率还高,与标称矛盾。这个矛盾是靠闭环仿真暴露的
(见 `tests/test_closed_loop.py`),不是靠纸面推导。

### 三个必须知道的硬件事实

**1. 加热只能是时间比例控制,不能调相位**

MOC3041 是**过零触发**光耦。它在市电过零点才允许可控硅导通,
所以导通角固定在 0°,无法做相位控制。控制方式只能是:

```
窗口内导通 N 个半周期,关断 M 个半周期
50Hz → 半周期 10ms → 1 秒窗口 = 100 个半周期,分辨率 1%
```

PA8 上跑高频 PWM 没有意义 —— 每个过零点才决定一次通断。

**2. NTC 是三档切换的电阻网络**

```
3V3 —R5 91K— NODEA —R6 9.1K— NODE —R9 1K— NTC_ADC — NTC — GND
         └Q1┘           └Q2┘
```

Q1/Q2 是 P-MOS,导通即短路该段电阻:

| PA5 | PA6 | 串联电阻 | 适用区间 | 灵敏度 @250°C |
|---|---|---|---|---|
| H | H | 101.1 K | −20 ~ 65 °C | 0.2 LSB/°C |
| L | H | 10.1 K | 40 ~ 130 °C | 1.8 LSB/°C |
| H/L | L | 1 K | 110 ~ 300 °C | **11.1 LSB/°C** |

复位后 PA5/PA6 悬空 → 10K 上拉到 3.3V → 两只 P-MOS 全关 →
**默认 101.1K 冷端档**,是安全侧。

`C8 = 100nF`,冷端戴维南电阻约 100 K,τ ≈ 10 ms。
**换档后必须等 ≥50 ms 再采样**,否则读到上一档的残余。

**3. 编码器那三个 100nF 电容对 EC11 有害**

PA1/PA2/PA3 各挂一个 100nF 到地(C10/C11/C9),那是给二选一的
机械拨动开关消抖的。对 EC11 来说,100nF × 内部上拉 40K 给出
τ ≈ 4 ms,边沿要 12 ms 才到 95% —— 快转时必然丢步。

实测:230 个原始边沿只解出 46 格,理论应为 57 格(丢 20%)。

处理:拆掉这三个电容,或各加 4.7K 上拉到 3.3V。

---

## 固件结构

```
firmware/
├── common/          共享:CRC、Flash 分区、通信协议
│   ├── crc.c/h           CRC16-MODBUS + CRC32-IEEE
│   ├── flash_layout.h    12K BL + 51K App + 1K 配置页
│   └── protocol.h        帧格式与命令码(唯一真源)
├── bootloader/      12KB @ 0x08000000,BLE OTA,永久驻留
└── app/             51KB @ 0x08003000,业务固件
    └── Src/
        ├── main.c        时钟、IWDG、PA8 安全锁、主循环
        ├── ui_port.c     输入采样 + 显示刷新 + kk_ui 帧泵
        ├── input/ec11.c  正交解码(1ms 采样,状态转换表)
        ├── kk_ui/        菜单/对话框/页面/动画框架(MIT)
        ├── kk_oled/      SSD1306 驱动 + 图形核心(MIT)
        └── i2c1.c        寄存器级 I2C1 主机
```

### 为什么用两段式 bootloader + app

12KB bootloader 常驻,负责 BLE OTA。app 坏了或者升级中途断电,
bootloader 仍然在,可以重新升级 —— **不会变砖**。

三重校验:流式 CRC32、Flash 回读 CRC32、向量表合法性(SP 在 SRAM 内、
复位向量是 Thumb 且落在 app 区)。

**但"不会变砖"有一个前提:能进到 bootloader。** bootloader 的上电逻辑是
"app 有效就直接跳过去",所以唯一能停进 DFU 的路径是 app 主动设置
`BKP_DR1` 标志后复位。也就是说 app 侧必须实现 OTA 入口 —— 否则固件能跑
却改不了,只能靠 SWD。第一版漏了这一环,实测真的锁死过一次。

链路机制、四种恢复手段、以及实测踩过的坑(接收变 0xAA、应答缺 0x80、
发送缺静默延时、轮询丢字节)都记在
[docs/固件更新与恢复.md](docs/固件更新与恢复.md)。

---

## 构建

```bash
# 默认 128x32 屏(本板实测配置)
make -C firmware/app

# 生成带版本号的发布镜像
make -C firmware/app release
# → firmware/app_hex/app-v0.1.46-128x32.bin
```

屏幕参数可覆盖,不改源码:

```bash
make -C firmware/app OLED_ADDR7=0x3D OLED_COL_OFFSET=2 OLED_INIT=3   # SH1106
make -C firmware/app PANEL_H=64                                       # 128x64
```

编码器引脚组:

```bash
make -C firmware/app INPUT_GPIO=A    # 本板:PA2/PA1/PA3
make -C firmware/app INPUT_GPIO=B    # 工作台旧接线:PB5/PB4/PB3
```

诊断构建:

```bash
make -C firmware/app OLED_SELFTEST=2   # 屏亮起验收画面(边框+十字+文字)
make -C firmware/app APP_UI_METRICS=1  # 每 5 秒打印循环间隔/帧耗时/编码器计数
```

### 烧录

首次(有线,SWD):

```bash
openocd -f interface/cmsis-dap.cfg -f target/stm32f1x.cfg \
        -c "program firmware/bootloader/bl.bin 0x08000000 verify reset exit"
```

之后升级走蓝牙 OTA(见 [stm32f103c8t6-OTA-tool](https://github.com/Lin-iaen/stm32f103c8t6-OTA-tool)):

```bash
fwb ota firmware/app_hex/app-v0.1.46-128x32.bin --ble 33:0B:01:2D:57:59
```

---

## 安全性

按危险程度排序。第一条是唯一会造成火灾的失效模式。

| 机制 | 作用 | 状态 |
|---|---|---|
| **IWDG 1 秒** | 固件跑飞 → 复位 → PA8 回浮空 → 可控硅关断 | ✅ 已实现 |
| **PA8 复位默认安全** | 浮空输入 + R14 10K 下拉 → Q5 关断 | ✅ 硬件保证 |
| **超温硬切断 265°C / 3s** | 独立于 PID,越过即断 | ✅ 已实现 |
| **超温锁存** | 触发后锁死到复位,温度回落也不恢复 | ✅ 已实现 |
| **NTC 断线/短路** | 立即断电并锁存 | ✅ 已实现 |
| **设定上限 250°C** | UI 与控制器都经 `safety_clamp_setpoint()` | ✅ 已实现 |

温度参数依据:加热片商家标称最高 250°C,故软件硬切断取 265°C
(与开源版 `adc_hotbed_max_temp` 一致),留 15°C 余量。

---

## 进度

### 已验证 ✅

| 项 | 证据 |
|---|---|
| OLED 128×32 SSD1306 @ 0x3C | `scan(7bit ACK): 3C`、`selftest=2 drawn=yes i2c_errors=0`,边框/十字/文字均正确 |
| EC11 编码器 PA2/PA1/PA3 | `ab_edges=230 detents=46`,界面可操作 |
| 编码器按键 PA3 | `ok=12` 按键 12 次全部捕获 |
| 蓝牙 OTA | 多次升级成功,CRC32 校验通过 |
| Bootloader v0.1.4 | `fwb info` → `bootloader v0.1.4` |
| 400 kHz I2C | `ccr=30 (FS=1) trise=12`,零错误 |

### 待物料 ⬜

NTC 前端(R5 91K、R6 9.1K、R9 1K)未焊 → **测温和控温无法验证**。
高压段(Q3 BT138、U4 MOC3041、R16/R17/R18、C18)未焊 → **加热无法验证**。

已焊:OLED、EC11、蓝牙、风扇驱动、电源、插座与端子。

### 待实现 ⬜

- NTC 三档采样与 Beta 反算
- 过零 burst 加热控制(10 ms 量子)
- PID + 回流曲线状态机 + 恒温模式
- 仿原版 UI
- 超温切断、断线检测

---

## 与开源版的关系

参考的开源固件 [qf_hp_software_locked](https://gitee.com/deng-hongxiang/qf_hp_software_locked)
是 **AGPL-3.0**。本项目的固件是**基于其逻辑与算法的独立重写**,
不是衍生作品:代码没有复制,只有算法思想被参考(算法本身不受版权保护)。

被参考的部分与逐项取舍见 [docs/上游参考.md](docs/上游参考.md)。

**没有照抄的部分**(换板后这些数值无意义或有害):

| 开源做法 | 为什么不照抄 |
|---|---|
| `KP=4.5, KI=1.0, KIH=3.0, KD=30` | 输出单位是 0–255 的 PWM 计数,和我们的 0–1000 占空比不同量纲;直接抄必炸 |
| `93/86`、`207/202` 修正系数 | 补偿它自己 ESP8266 的运放失调,与我们的分压网络无关 |
| 4 ms burst 时基 | 比 50Hz 半周期(10ms)还短,会漏触发 |
| WiFi / Blinker / 激活码 | 用 BLE + OTA 工具替代,不需要云服务 |
| 无看门狗 | 必须加,见 [安全性](#安全性) |

---

## 许可证

固件为 MIT(见 [LICENSE](LICENSE))。
其中 `kk_ui`、`kk_oled`、`ec11` 与 bootloader 架构来自
[f103-workbench](https://github.com/Lin-iaen/f103-workbench)(MIT),
继承关系见 [ATTRIBUTION.md](ATTRIBUTION.md)。
