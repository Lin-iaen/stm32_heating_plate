# 开源加热台原理图（KiCad 导入版）

本目录是从工作目录中的 `开源原理图.zip` 导入得到的 KiCad 工程，位于工作区 `加热台复刻` 中，与 `stm32f103c8t6_min` 项目并列存放。

## 目录结构

```text
heating_plate_schematic/
├── README.md
├── source/                         # 原始开源文件（未修改）
│   ├── 开源原理图.zip
│   └── 开源原理图/
│       ├── SCH_加热台量产计划_2026-10-21.json
│       └── PCB_PCB_PCB恒温加热台v2.0_2026-10-21.json
└── kicad/                          # KiCad 导入结果
    ├── heating_plate_schematic.kicad_pro
    ├── heating_plate_schematic.kicad_sch   # 层次化根图页
    ├── v2.0 原理图.kicad_sch
    ├── v1.4 原理图.kicad_sch
    ├── heating_plate_schematic.pdf         # 完整 3 页 PDF
    ├── v2.0 原理图.pdf                     # 最新版单独 PDF
    ├── v1.4 原理图.pdf                     # 旧版单独 PDF
    ├── preview_v2.0.png
    ├── preview_v1.4.png
    └── heating_plate_schematic.net         # KiCad 网表
```

## 打开方式

导入文件为 KiCad 9 格式（`version 20250114`），请使用 KiCad 9.0 或更高版本打开。

本机同时安装了 KiCad 7（`/usr/bin/kicad`）和 KiCad 9（`/snap/bin/kicad`），请使用 KiCad 9：

```bash
/snap/bin/kicad ~/加热台复刻/heating_plate_schematic/kicad/heating_plate_schematic.kicad_pro
```

或在 KiCad 9 中打开：

```text
kicad/heating_plate_schematic.kicad_pro
```

工程中包含两个层次图页：

- `v2.0 原理图`：最新版，对应源文件中的 v2.0；
- `v1.4 原理图`：旧版，对应源文件中的 v1.4。

在 KiCad 左侧“原理图层次结构”面板中双击对应图页即可打开。

如果只想查看最新版，可直接打开：

```text
kicad/v2.0 原理图.kicad_sch
```

或直接查看 `kicad/v2.0 原理图.pdf`。

## 导入说明

- 源文件格式：嘉立创 EDA / EasyEDA 标准版备份包（ZIP 内含 SCH 和 PCB 两个 JSON）；
- 导入工具：KiCad 9.0.7 自带 “导入非 KiCad 工程 → EasyEDA（嘉立创 EDA）标准版备份包”；
- 导入结果：原理图符号、连线、网络标签、文本和标题栏均已转换；
- 本次按需求只保存原理图，源包中的 PCB 未保存为 KiCad PCB 文件；
- 原始压缩包和 JSON 文件保留在 `source/` 中，未做修改。

## 注意事项

1. **两个版本位号重复**：源文件同时包含 v2.0 和 v1.4 两版原理图，两版使用相同的位号（如 U1、U2 等）。导入为同一工程的层次图页后，ERC 会提示重复位号，这是源文件本身的结构，不是导入失败。若要单独使用某一版，直接打开对应的 `.kicad_sch` 即可。
2. **字体替换**：打开或导出 PDF 时，KiCad 可能提示 `Arial`、`Times New Roman`、`NotoSerifCJKsc-Medium` 等字体缺失并自动替换。这是源文件使用的字体在当前系统不存在，不影响原理图内容和连接。
3. **ERC 提示**：导入后的原理图可能存在源文件本身的悬空网络、电源标志未驱动、重复位号等 ERC 提示。本次仅做格式导入，未修改原始电路设计。
4. 源包中的 PCB JSON 也已解压保留在 `source/`，如需 PCB 可另行导入 KiCad。

## 验证

- 完整工程导出 PDF：3 页（根图页 + v2.0 + v1.4）；
- v2.0 单独导出：1 页，60 个元件，位号唯一；
- v1.4 单独导出：1 页，74 个元件，位号唯一；
- 完整工程网表：134 个元件实例，132 个唯一位号（U1/U2 因两版重复）。
