# 来源声明 (Attribution)

本仓库的固件包含两部分:**继承自 f103-workbench 的通用组件**(MIT)
与**为加热台新写的业务代码**。上游参考的开源加热台固件是 AGPL-3.0,
不作为代码来源,仅作算法参考 —— 详见最后一节。

---

## 一、继承自 f103-workbench(MIT)

[f103-workbench](https://github.com/Lin-iaen/f103-workbench) 的架构又继承自
[curui365/smart-robot-car](https://gitee.com/kurui365/smart-robot-car)(MIT)。

| 组件 | 本仓库路径 | 继承程度 |
|---|---|---|
| CRC16-MODBUS / CRC32-IEEE | `firmware/common/crc.c/h` | 原样保留 |
| Flash 分区(12K+51K+1K) | `firmware/common/flash_layout.h` | 原样保留 |
| 线协议与命令码 | `firmware/common/protocol.h` | 应用区命令重定义 |
| DFU 状态机 / flash 例程 / 启动判定 | `firmware/bootloader/` | 移植(UART3→UART1,LED PB15→PC13) |
| 启动文件(含 .data/.bss 初始化) | `firmware/*/startup_*.s` | 原样保留 |
| OLED 驱动 + 图形核心 | `firmware/app/Src/kk_oled/` | 原样保留,补 128x32 支持 |
| UI 框架(菜单/对话框/页面/动画) | `firmware/app/Src/kk_ui/` | 原样保留 |
| 中文字库(文泉驿 13px/9pt 子集) | `firmware/app/Src/kk_ui_demo/src/kk_ui_fonts.c` | 原样保留 |
| 正交编码器解码 | `firmware/app/Src/input/ec11.c` | 原样保留 |
| 寄存器级 I2C1 主机 | `firmware/app/Src/i2c1.c` | 原样保留 |
| 主循环 / 帧状态机 / SPSC 环形缓冲 | `firmware/app/Src/main.c` | 重写为加热台业务 |

### 上游 MIT 许可证全文

```
MIT License

Copyright (c) kurui365

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

---

## 二、参考的开源加热台固件(AGPL-3.0,**未复制代码**)

被参考的项目:
[qf_hp_software_locked](https://gitee.com/deng-hongxiang/qf_hp_software_locked)
(deng-hongxiang),许可证 **GNU AGPL-3.0**。

### 法律立场

AGPL-3.0 是强 copyleft:复制其代码会使本项目整体受 AGPL 约束,
包括通过网络提供服务时的源码开放义务。

本项目**没有复制该项目的任何代码**。参照的是它的**算法与设计决策**:

- 算法、数学公式、控制策略、状态机流程**不受版权保护**
  (思想与方法的二分原则,同样体现在中国《著作权法》对作品的界定中)
- 受保护的是具体表达:源码文本、注释文字、变量命名、代码结构

因此本仓库的固件是独立实现,可自由选择许可证(本仓库选用 MIT)。
本仓库不包含上游代码,`.gitignore` 排除了 `reference/` 与 `upstream/` 目录,
避免误提交。

### 参考了哪些

| 上游模块 | 参考内容 | 本项目的处理 |
|---|---|---|
| `src/ADC.cpp` | 三档电阻切换的量程思路、Beta 方程反算 | 重写:量程阈值按本板分压重算,加换档稳定延时与断线检测 |
| `src/Tick_IRQ.cpp` | 四段回流状态机(预热升温/预热保温/升温/保温) | 重写:改为标准回流曲线,补 ramp 限速 |
| `include/PID.h` | 分段增益 + 积分限幅的思路 | 重写:改用带 anti-windup 的 PI,增益按热模型重新整定 |
| `src/PWM.cpp` | 时间比例 burst 的思路 | 重写:量子从 4ms 改为 10ms(半周期),避免漏过零点 |
| `src/EC11.cpp` | 正交解码的状态表思路 | 直接使用 f103-workbench 的同源实现(同为 MIT 血统) |
| `src/Oled.cpp`、`src/ui.cpp` | 界面信息布局的取舍 | 用 kk_ui 重做,布局仿原版 |

### 明确**没有**照抄的部分

| 上游数值 | 不照抄的理由 |
|---|---|
| `kp_default 4.5`、`ki_default 1.0`、`ki_high_default 3.0`、`kd_default 30.0` | 输出量纲是 0–255 的 PWM 计数;本项目输出是 0–1000 占空比,直接套用必然震荡 |
| `93/86`、`207/202` 温度修正系数 | 补偿上游 ESP8266 板自己的运放失调与 10bit 量程,与本板 12bit + 不同分压网络无关 |
| `now_temp <= 38` 哨兵值 | 上游用它判断"未开启加热",本项目的等价判据由状态机显式表达,不用魔法数字 |
| 4 ms burst 时基 | 短于 50Hz 半周期(10ms),会漏触发过零光耦 |
| `(now_temp - 38) * 10 / tmp` 百分比插值 | 上游用于进度条;本项目进度由状态机的时间/温度双判据直接给出 |
| WiFi / Blinker / MIOT / 激活码 | 本项目用 BLE 透传 + `fwb` 工具,不需要云服务与账号体系 |
| 无看门狗 | 本项目必须加 IWDG,见 README 安全性一节 |

---

## 三、硬件设计来源

`heating_plate_schematic/` 是上游开源原理图(嘉立创 EDA 导入 KiCad),
仅作对照与追溯保留,不是本项目的设计产出。

`stm32_heating_plate/` 是本项目**自行重绘**的 STM32 版原理图。

---

## 四、工具链

| 工具 | 用途 | 许可证 |
|---|---|---|
| `arm-none-eabi-gcc` | 交叉编译 | GPLv3 + 运行时例外 |
| `openocd` | SWD 烧录与调试 | GPLv2 |
| `fwb`([stm32f103c8t6-OTA-tool](https://github.com/Lin-iaen/stm32f103c8t6-OTA-tool)) | BLE OTA 上位机 | MIT |
| KiCad | 原理图 | GPLv3 |
