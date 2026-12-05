# 加热台 app 构建。寄存器级,无 HAL、无 CubeMX、无 RTOS。
# 依赖:arm-none-eabi-gcc (已在 13.2.1 上验证)
#
#   make                     # 默认 128x32 屏
#   make PANEL_H=64          # 128x64 屏(回归用)
#   make release             # 复制一份带版本号的 .bin/.hex 到 app_hex/
#
# 产物链接在 APP_BASE = 0x08003000,前面 12KB 是 bootloader。

CC      = arm-none-eabi-gcc
OBJCOPY = arm-none-eabi-objcopy
SIZE    = arm-none-eabi-size
CPU     = -mcpu=cortex-m3 -mthumb -mfloat-abi=soft

# ---------------------------------------------------------------- 屏参数
#
# 本板实测(2026-12-03):0.91 寸 128x32 SSD1306,I2C 地址 0x3C,列偏移 0。
# 三个事实全部由固件自检报告确认过,不是推测:
#   scan(7bit ACK): 3C / configured addr=0x3C col_offset=0 -> ACK
#   selftest=2 drawn=yes i2c_errors=0
#
# OLED_INIT: 1 = CH1116, 2 = SSD1306(0x8D 0x14 电荷泵), 3 = SH1106
# 换屏只改这三个参数,不改源码:
#   make OLED_ADDR7=0x3D OLED_COL_OFFSET=2 OLED_INIT=3
OLED_ADDR7     ?= 0x3C
OLED_COL_OFFSET ?= 0
OLED_INIT      ?= 2

PANEL_W        ?= 128
PANEL_H        ?= 32

# 32 行的 COM 接法。空 = 由 PANEL_H 推导(32 行 0x02,64 行 0x12)。
# 若换到另一种接法的 32 行模组,用 make OLED_COM_PINS=0x12 覆盖。
OLED_COM_PINS  ?=

# 帧间隔。60ms 而非库默认 20ms:400kHz 下一整帧约 24ms 阻塞总线,
# 20ms 会要求 130% 的循环时间,把业务逻辑饿死。60ms 时 UI 占约 40%。
# 总线若回落到 100kHz(约 94ms/帧),把它提到 120。
UI_FRAME_MS    ?= 60

# ---------------------------------------------------------------- 输入
#
# 本板 EC11(SW2,Alps EC11L1525G01)接在:
#   A 相 = PA2, B 相 = PA1, 按键 = PA3, 公共端 C/D = GND
#
# 这是从嘉立创最新网表(Netlist_Schematic1_2026-12-03.tel)逐个引脚核对的,
# 不是猜测:SW2.A→PA2, SW2.B→PA1, SW2.E→PA3, SW2.C/D→GND。
#
# 注意 PA1/PA2/PA3 各挂一个 100nF 到地(C10/C11/C9),那是给二选一的机械
# 拨动开关消抖的。对 EC11 而言 100nF × 内部上拉 40k = τ≈4ms,边沿需要约
# 12ms 才到 95%,快转时会丢步(实测 230 边沿只出 46 格,理论应为 57)。
# 拆掉这三个电容,或各加 4.7k 上拉到 3.3V,都能解决。
INPUT_GPIO     ?= A
EC11_STEPS     ?= 4
EC11_DIR       ?= 1

ifeq ($(INPUT_GPIO),A)
INPUT_DEFS = -DAPP_INPUT_GPIO_A=1 -DEC11_CLK_PIN=2 -DEC11_DT_PIN=1 -DEC11_SW_PIN=3
else ifeq ($(INPUT_GPIO),B)
INPUT_DEFS = -DAPP_INPUT_GPIO_A=0 -DEC11_CLK_PIN=5 -DEC11_DT_PIN=4 -DEC11_SW_PIN=3
else
$(error INPUT_GPIO must be A (this board) or B (workbench wiring))
endif
INPUT_DEFS += -DEC11_TRANSITIONS_PER_STEP=$(EC11_STEPS) -DEC11_DIRECTION=$(EC11_DIR)

# ---------------------------------------------------------------- 诊断
# 1 = 白屏  2 = 边框+十字+"KK-OLED OK"(屏点亮的验收入口)
# 生产固件保持 0。
OLED_SELFTEST  ?= 0
# 1 = 每 5 秒在 USART1 打印循环间隔/帧耗时/按键边沿/编码器计数
APP_UI_METRICS ?= 0

# ---------------------------------------------------------------- 编译选项

# 分层 include 路径。只把"对外接口"目录暴露给上层,各层源文件自己的
# 私有头不放进来 —— 这样跨层误引用在编译期就会失败,而不是靠约定。
UI_INC  = -IInc -I../common -ISrc/Main \
          -ISrc/App -ISrc/App/hp_ui \
          -ISrc/Bsp \
          -ISrc/Drv \
          -ISrc/Lib -ISrc/Lib/fonts \
          -ISrc/Lib/kk_ui/include \
          -ISrc/Lib/kk_ui_demo/include -ISrc/Lib/kk_ui_demo/src \
          -ISrc/Lib/kk_oled/include -ISrc/Lib/kk_oled/driver -ISrc/Lib/kk_oled/graphics

# 分层源文件。依赖方向只允许:Lib <- Drv <- Bsp <- App <- Main。
# Lib 不得引用其上层;Drv 只能碰寄存器;App 不碰寄存器。
APP_SRC = Src/Main/main.c ../common/crc.c \
          Src/Lib/lib_ec11.c Src/Lib/lib_ntc_table.c \
          Src/Lib/fonts/kk_fonts.c \
          Src/Lib/kk_oled/graphics/kk_oled.c \
          Src/Lib/kk_oled/graphics/kk_oled_draw.c \
          Src/Lib/kk_oled/graphics/kk_oled_font.c \
          Src/Lib/kk_oled/graphics/kk_oled_bitmap.c \
          Src/Lib/kk_oled/driver/kk_oled_driver.c \
          Src/Lib/kk_ui/src/kk_ui.c \
          Src/Lib/kk_ui/src/kk_ui_anim.c \
          Src/Lib/kk_ui/src/kk_ui_dialog.c \
          Src/Lib/kk_ui/src/kk_ui_draw.c \
          Src/Lib/kk_ui/src/kk_ui_home.c \
          Src/Lib/kk_ui/src/kk_ui_menu.c \
          Src/Lib/kk_ui/src/kk_ui_nav.c \
          Src/Lib/kk_ui/src/kk_ui_page.c \
          Src/Drv/drv_i2c1.c Src/Drv/drv_uart1.c \
          Src/Drv/drv_flash.c Src/Drv/drv_bkp.c \
          Src/Bsp/bsp_system.c Src/Bsp/bsp_display.c \
          Src/Bsp/bsp_ntc.c Src/Bsp/bsp_heater.c Src/Bsp/bsp_fan.c \
          Src/App/app_config.c Src/App/app_ota.c Src/App/uart_proto.c \
          Src/App/heater.c Src/App/safety.c Src/App/controller.c \
          Src/App/hp_ui/hp_ui.c Src/App/hp_ui/hp_digits.c Src/App/hp_ui/hp_text.c

DEFS = $(INPUT_DEFS) -DKK_UI_REFRESH_MODE=0 \
       -DKK_UI_FRAME_INTERVAL_MS=$(UI_FRAME_MS) \
       -DKK_UI_SCREEN_WIDTH=$(PANEL_W) -DKK_UI_SCREEN_HEIGHT=$(PANEL_H) \
       -DOLED_PANEL_WIDTH=$(PANEL_W) -DOLED_PANEL_HEIGHT=$(PANEL_H) \
       -DOLED_I2C_ADDR7=$(OLED_ADDR7) -DOLED_COLUMN_OFFSET=$(OLED_COL_OFFSET) \
       -DOLED_INIT_VARIANT=$(OLED_INIT) \
       -DAPP_OLED_SELFTEST=$(OLED_SELFTEST) -DAPP_UI_METRICS=$(APP_UI_METRICS)

ifneq ($(strip $(OLED_COM_PINS)),)
DEFS += -DOLED_COM_PINS=$(OLED_COM_PINS)
endif

CFLAGS = $(CPU) -O2 -Wall -Wextra -fno-common \
         -ffunction-sections -fdata-sections $(UI_INC) $(DEFS) -MMD -MP

LDFLAGS = $(CPU) -TSTM32F103C8Tx_FLASH.ld -Wl,-Map=app.map -Wl,--gc-sections

STARTUP = startup_stm32f103xb_app.s
OBJ     = $(APP_SRC:.c=.o)
DEPS    = $(OBJ:.o=.d)

VERSION = $(shell sed -n 's/^#define APP_VERSION_MAJOR *//p' ../common/protocol.h).$(shell sed -n 's/^#define APP_VERSION_MINOR *//p' ../common/protocol.h).$(shell sed -n 's/^#define APP_VERSION_PATCH *//p' ../common/protocol.h)

# 构建变体后缀。同名版本号下产生不同镜像时必须区分,否则诊断镜像会
# 悄悄覆盖正式镜像,OTA 上去就变成测试画面 —— 这个错误真实发生过。
BUILD_SUFFIX ?=
ifneq ($(OLED_SELFTEST),0)
BUILD_SUFFIX := $(BUILD_SUFFIX)-selftest$(OLED_SELFTEST)
endif
ifneq ($(APP_UI_METRICS),0)
BUILD_SUFFIX := $(BUILD_SUFFIX)-metrics
endif

all: app.elf app.bin app.hex

app.elf: $(OBJ) $(STARTUP) STM32F103C8Tx_FLASH.ld
	$(CC) $(LDFLAGS) -o $@ $(STARTUP) $(OBJ) -lm

app.bin: app.elf
	$(OBJCOPY) -O binary $< $@
	$(SIZE) $<

app.hex: app.elf
	$(OBJCOPY) -O ihex $< $@

# 编译选项不是 .o 的依赖:make 不知道 -DKK_UI_SCREEN_HEIGHT=32 与 =64 不同。
# 没有这个戳,改 PANEL_H 后会复用旧 .o 重新链接,产出一个名字标着 128x32、
# 内容却是 128x64 的镜像 —— 只有上屏才会发现是花屏。
FLAGS_STAMP = .build-flags
$(shell mkdir -p . ; \
        printf '%s\n' '$(CC) $(CFLAGS) $(LDFLAGS)' > $(FLAGS_STAMP).tmp ; \
        cmp -s $(FLAGS_STAMP).tmp $(FLAGS_STAMP) || \
            mv -f $(FLAGS_STAMP).tmp $(FLAGS_STAMP) ; \
        rm -f $(FLAGS_STAMP).tmp)

$(OBJ): $(FLAGS_STAMP)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

-include $(DEPS)

release: app.hex app.bin
	@mkdir -p ../app_hex
	cp app.hex ../app_hex/app-v$(VERSION)-$(PANEL_W)x$(PANEL_H)$(BUILD_SUFFIX).hex
	cp app.bin ../app_hex/app-v$(VERSION)-$(PANEL_W)x$(PANEL_H)$(BUILD_SUFFIX).bin
	@echo "release: ../app_hex/app-v$(VERSION)-$(PANEL_W)x$(PANEL_H)$(BUILD_SUFFIX).{hex,bin}"

clean:
	rm -f app.elf app.bin app.hex app.map $(OBJ) $(DEPS) $(FLAGS_STAMP)

.PHONY: all clean release
