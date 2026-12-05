/**
 * hp_ui.c - 加热台业务界面实现。布局见 hp_ui.h 的说明。
 *
 * ===================== 结构 =====================
 *
 * kk_ui 的导航框架负责菜单、翻页动画、输入分发;本文件提供两类页面:
 *
 *   主页(自定义页)  仿原版大字号温度 + 状态,旋转编码器调目标温度
 *   菜单(标准菜单页) 模式选择、目标温度、回流启动、安全复位、信息
 *
 * 主页用自定义页而不是标准 home 页,因为标准 home 页是"图标网格",
 * 而这里要的是原版那种"一个大数字 + 右侧状态"的布局。
 *
 * ===================== 页面 ID 分配 =====================
 *
 * kk_ui 的 PageId 是 u16,Home/Menu/Info/Custom 四种类型各有独立索引,
 * 所以 ID 只需在各自类型内唯一。routes[] 把 ID 映射到(类型,索引)。
 */
#include "hp_ui.h"

#include "hp_text.h"
#include "app_config.h"
#include "protocol.h"
#include "hp_digits.h"
#include "kk_oled.h"
#include "kk_ui_font.h"

#include <stddef.h>
#include <string.h>

/* ===================== 页面 ID ===================== */

/*
 * ==================== 两套 ID,不要混用 ====================
 *
 * kk_ui 的菜单项 ref 字段有两种含义,取决于 type:
 *
 *   KK_UI_MENU_PAGE   ref 是**页面 ID**(必须 <= route_count)
 *   KK_UI_MENU_ACTION ref 是**事件 ID**(入队供应用处理)
 *   KK_UI_MENU_INT    ref 是 int_binding 的下标
 *   KK_UI_MENU_BOOL   ref 是 bool_binding 的下标
 *
 * 第一版把"进入状态详情"写成 MENU_REF_STATUS=4 当作页面 ID,
 * 但路由表里 index 4 是自定义页(主界面),不是状态页;而"关于"
 * 写成 6,直接超出 route_count=5 → kk_ui 校验失败 → KK_UI_Init()
 * 返回错误 → 屏幕全黑。
 *
 * 修改方式:页面跳转项直接用 HP_PAGE_* 常量,动作项用单独的
 * HP_ACT_* 常量,值从 0x100 起,与页面 ID 空间完全隔开。
 */

/* 页面 ID:与 routes[] 的下标 +1 对应,必须 <= route_count */
enum {
    HP_PAGE_MAIN = 1,        /* 自定义页:主界面      → routes[0] */
    HP_PAGE_MENU,            /* 菜单页:主菜单        → routes[1] */
    HP_PAGE_MENU_PROFILE,    /* 菜单页:回流参数      → routes[2] */
    HP_PAGE_INFO_STATUS,     /* 信息页:状态详情      → routes[3] */
    HP_PAGE_INFO_ABOUT,      /* 信息页:关于          → routes[4] */
    HP_PAGE_MENU_DISPLAY,    /* 菜单页:界面设置      → routes[5] */
    HP_PAGE_MENU_LANGUAGE,   /* 菜单页:语言          → routes[6] */
    HP_PAGE_INFO_DEVICE,     /* 信息页:设备信息      → routes[7] */
    HP_PAGE_MENU_BOOT        /* 菜单页:开机页        → routes[8] */
};

/*
 * 动作事件 ID。从 0x100 起,避免与页面 ID、int/bool 绑定下标重叠。
 *
 * 这些值会通过 KK_UI_QueueEvent 入队,由 hp_ui_process_events()
 * 取出并翻译成 hp_ui_cmd_t。
 */
enum {
    HP_ACT_START        = 0x100,  /* 开始加热 */
    HP_ACT_STOP,                  /* 停止加热 */
    HP_ACT_CLEAR_FAULT,           /* 清除安全锁存 */
    HP_ACT_RESTORE_DEFAULT,       /* 恢复默认设置 */
    HP_ACT_SAVE_SETTINGS,         /* 主动保存(预留) */
    HP_ACT_PREHEAT_TEMP_DOWN,     /* 回流参数微调(动作项,便于无编辑器时调) */
    HP_ACT_PREHEAT_TEMP_UP,
    HP_ACT_LANG_ZH,               /* 切到中文 */
    HP_ACT_LANG_EN,               /* 切到英文 */
    HP_ACT_BOOT_MAIN,             /* 开机进主界面 */
    HP_ACT_BOOT_MENU              /* 开机进菜单 */
};

/* int/bool 绑定下标:由 int_bindings[] / bool_bindings[] 的顺序决定 */
enum {
    BIND_PREHEAT_TEMP = 0,
    BIND_PREHEAT_SOAK,
    BIND_REFLOW_TEMP,
    BIND_REFLOW_SOAK
};

enum {
    BIND_MODE_REFLOW = 0,
    BIND_FAN                  /* BOOL:风扇 开/关 */
};

/*
 * 设置项的绑定下标。注意这里有两套下标空间:
 *
 *   INT 绑定(数字编辑器)和 BOOL 绑定(开关)是两张独立的表,
 *   下标各自从 0 开始。菜单项的 ref 按 type 解释,所以同一个
 *   数字 0 在 INT 项和 BOOL 项里指的是不同东西 —— 写错不会
 *   编译报错,只会改错参数。
 */
enum {
    BIND_DISPLAY_BRIGHT = 0     /* INT:亮度 0..255 */
};

enum {
    BIND_DISPLAY_LANG = 0,      /* BOOL:false=中文 true=英文 */
    BIND_DISPLAY_BOOT           /* BOOL:false=主界面 true=菜单 */
};

/* ===================== 运行时数据 ===================== */

static hp_ui_data_t g_data;
static hp_ui_cmd_t  g_cmd;
static int16_t      g_target_dc = 1500;   /* 用户设定,默认 150°C */
static bool         g_mode_is_reflow;     /* 菜单里的模式选择 */
static bool         g_fan_on = false;     /* 风机开关(运行时,不落盘) */
static uint32_t     g_now_ms;

/*
 * 目标温度调节步进。编码器一格 = 5°C。
 *
 * 步进不能太小:编码器一格 5°C,从 25°C 调到 250°C 要 45 格,
 * 转两圈左右,可以接受。若用 1°C 则要 225 格,转十圈,不可用。
 */
#define HP_TARGET_STEP_DC 50

/* 温度上限,与安全层一致。 */
#define HP_TARGET_MIN_DC 0
#define HP_TARGET_MAX_DC 2500

/* ===================== 回流参数(可在菜单里改) ===================== */

static int32_t g_preheat_temp = 1400;    /* 0.1°C */
static int32_t g_preheat_soak = 90;      /* 秒 */
static int32_t g_reflow_temp  = 2500;    /* 0.1°C */
static int32_t g_reflow_soak  = 60;      /* 秒 */

/*
 * ===================== 用户设置 =====================
 *
 * g_cfg 是当前生效的设置(config_get() 的那份的本地副本)。
 * 界面修改时先改这份,再调 config_update() 落盘 —— 只有落盘成功
 * 才把它当作"已生效",否则回滚,避免出现"屏幕上改了但重启就没了"。
 *
 * 为什么用本地副本而不是直接改 config_get() 的返回值:那份是
 * 只读的全局缓存,直接改会让内存和 flash 不一致,一旦保存失败
 * 就没法回滚。
 */
static config_data_t g_cfg;

/*
 * 界面设置的实际值。
 *
 * 语言和开机页用 bool 而不是 int:kk_ui 只有 INT 和 BOOL 两种
 * 编辑器,INT 只能显示数字(用户看到"语言=1"毫无意义),而 BOOL
 * 能显示自定义的开/关文案。两项都只有两个取值,用 BOOL 正好,
 * 而且不用改上游代码去加"下拉框"控件。
 *
 *   g_set_lang_en : false=中文, true=英文
 *   g_set_boot_menu: false=主界面, true=进菜单
 */
static bool    g_set_lang_en   = false;
static int32_t g_set_bright    = 128;
static bool    g_set_boot_menu = false;

/* 保存结果提示:显示在屏幕上,并在若干毫秒后自动清掉。 */
static char        g_txt_toast[20] = "";
static uint32_t    g_toast_until_ms;

/* 信息页用到的文本缓冲。必须静态,因为 InfoPage 存的是指针。 */
static char g_txt_temp[16]     = "--";
static char g_txt_target[16]   = "--";
static char g_txt_mode[16]     = "--";
static char g_txt_stage[16]    = "--";
static char g_txt_duty[16]     = "--";
static char g_txt_safety[24]   = "正常";
static char g_txt_progress[16] = "--";

/* ===================== 用户设置的读写 ===================== */

/**
 * 把 g_set_* 的值应用到生效配置并落盘。
 *
 * 失败时**回滚**:内存里的设置退回 flash 里的旧值。这一步是必要的,
 * 否则界面显示"亮度已改",实际 flash 没写进去,重启后又变回去 ——
 * 用户会认为是固件的 bug,而真正的原因是保存失败了却没人管。
 *
 * 返回 true 表示已落盘并生效。
 */
/** 把 g_cfg(已确认生效的那份)拆到本地绑定变量。 */
static void settings_pull(void)
{
    /*
     * 亮度为 0 视作"用驱动默认值"。为什么不在 config_defaults 里
     * 直接写 128:0 是 flash 被擦除后的自然值,也是"这块板子从没
     * 存过设置"的可靠标志。用一种明确的值表示"未设置",比用
     * 魔法数 128 更诚实 —— 128 恰好等于默认对比度,碰上了分不清。
     */
    g_set_lang_en   = (g_cfg.lang == (uint8_t)LANG_EN);
    /*
     * brightness 存的是百分比(10..100);0 表示"从没存过设置"。
     *
     * 未存过时用 50%:它映射到对比度 128,正好是驱动默认值,用户
     * 看到的和"没有这项设置"一样。之前这里折成 128,而 128 是
     * 百分比口径,被后面的 clamp 截成 100%,结果是满亮度 ——
     * 注释写着"用默认值",代码却给了最亮,两者不一致。
     */
    g_set_bright    = (g_cfg.brightness == 0U) ? 50 : (int32_t)g_cfg.brightness;
    g_set_boot_menu = (g_cfg.boot_page == (uint8_t)BOOT_PAGE_MENU);

    /*
     * 亮度必须在这里就落到 OLED 上。
     *
     * 之前只把 brightness 存进 flash 和 g_set_bright,却没有任何
     * 地方调 OLED_SetContrast —— 设置能存能读,但屏幕亮度永远
     * 不变。这种"存了没用"比"没存"更难发现:用户改了重启,值
     * 还在菜单里显示着,只是画面没变。
     *
     * 对比度用百分比表示(10..100),而 OLED_SetContrast 吃 0..255,
     * 所以按 255/100 映射。g_set_bright 内部也按同口径存百分比,
     * 两边单位一致,不做二次换算。
     */
    {
        /* 百分比范围 10..100,对应对比度 26..255;缺省 50 → 128。 */
        uint32_t pct = (uint32_t)g_set_bright;
        if (pct < 10U)  pct = 10U;
        if (pct > 100U) pct = 100U;
        (void)OLED_SetContrast((uint8_t)((pct * 255U + 50U) / 100U));
    }
}

static bool settings_apply(void)
{
    config_data_t next = g_cfg;

    next.lang       = (uint8_t)(g_set_lang_en ? LANG_EN : LANG_ZH);
    next.brightness = (uint8_t)((g_set_bright < 0) ? 0
                                : ((g_set_bright > 255) ? 255 : g_set_bright));
    next.boot_page  = (uint8_t)(g_set_boot_menu ? BOOT_PAGE_MENU : BOOT_PAGE_MAIN);

    if (!config_update(&next)) {
        /* 落盘失败:界面退回 flash 里的旧值,避免"显示改了但没存"，
         * 导致重启后设置莫名其妙回退。 */
        g_cfg = *config_get();
        settings_pull();
        return false;
    }

    g_cfg = next;
    hp_text_set_lang((ui_lang_t)g_cfg.lang);
    return true;
}

/** 显示一条短提示(几秒后自动消失)。 */
static void toast(const char *text)
{
    /* 不用 snprintf:固件里没链接 stdio,而且这里的语义就是
     * "拷一个短串",strncpy 更直接。手写循环是避免 -Wstringop-truncation
     * 之类的告警 —— 这条路径上没东西可截断。 */
    uint16_t i = 0;
    while (text[i] != '\0' && i + 1u < (uint16_t)sizeof(g_txt_toast)) {
        g_txt_toast[i] = text[i];
        ++i;
    }
    g_txt_toast[i] = '\0';
    g_toast_until_ms = g_now_ms + 2000u;
}

/** 从 flash 里的设置同步到本地绑定变量。 */
static void settings_sync_from_config(void)
{
    g_cfg = *config_get();
    settings_pull();
}

/* ===================== 字符串工具 ===================== */

/**
 * 把 0.1°C 格式化成一位小数的温度串,如 1502 → "150.2"。
 *
 * 状态区只有 56 像素宽,14px 字体下大约放 4 个 ASCII 字符。
 * "150.2" 是 5 个字符,会溢出到右边缘外 —— 所以调用方要确认
 * 数值范围。恒温目标上限 250.0,即最多 "250.0" 五个字符,
 * 实测在 14px 字体下 5 个字符约 35px,放得下。
 *
 * 这里不用位图数字,因为小号数字只需要能读清,不需要原版那种
 * 视觉重量 —— 视觉重量留给左侧当前温度。
 */
static void fmt_temp(char *buf, uint16_t cap, int16_t dc, bool valid)
{
    uint16_t n = 0;
    int16_t v;
    char tmp[8];
    uint16_t k = 0;

    if (buf == NULL || cap < 2) return;

    if (!valid) {
        buf[0] = '-';
        buf[1] = '-';
        buf[2] = '\0';
        return;
    }

    /* 先分离整数部分与小数部分。小数部分取绝对值,避免 -2.5 时
     * 出现 ".-5" 这种拼接错误。 */
    v = (int16_t)(dc < 0 ? -dc : dc);
    {
        int16_t whole = (int16_t)(v / 10);
        int16_t frac  = (int16_t)(v % 10);

        do {
            tmp[k++] = (char)('0' + whole % 10);
            whole /= 10;
        } while (whole != 0 && k < sizeof(tmp));

        if (dc < 0 && n + 1 < cap) buf[n++] = '-';
        while (k > 0 && n + 1 < cap) buf[n++] = tmp[--k];
        if (n + 1 < cap) buf[n++] = '.';
        if (n + 1 < cap) buf[n++] = (char)('0' + frac);
    }
    buf[n] = '\0';
}

static void fmt_int(char *buf, uint16_t cap, int32_t v, const char *suffix)
{
    char tmp[12];
    uint16_t k = 0, n = 0;
    bool neg = v < 0;
    if (neg) v = -v;
    do {
        tmp[k++] = (char)('0' + v % 10);
        v /= 10;
    } while (v != 0 && k < sizeof(tmp));
    if (neg && n + 1 < cap) buf[n++] = '-';
    while (k > 0 && n + 1 < cap) buf[n++] = tmp[--k];
    while (suffix != NULL && *suffix != '\0' && n + 1 < cap) {
        buf[n++] = *suffix++;
    }
    buf[n] = '\0';
}

/* ===================== 主页绘制 ===================== */

/**
 * 画一个大数字。x 是左上角,数字 20 宽 32 高。
 *
 * 原版是每帧重画整屏,这里也一样 —— 128×32 的整屏刷新是 512 字节,
 * 400kHz I2C 下约 13ms,与 60ms 的 UI 帧间隔相比可以接受。
 */
static void draw_digit(int16_t x, uint8_t d)
{
    if (d > 9) d = 0;
    OLED_DrawXBM(x, 0, HP_DIGIT_W, HP_DIGIT_H, hp_digits[d]);
}

/**
 * 画温度读数,右对齐到 x_right。
 *
 * 数字位数按数值决定:小于 100 显示 2 位,小于 10 显示 1 位。
 * 这不是为了省空间,而是为了视觉对齐 —— 原版用 RIGHT 对齐,
 * 温度从 99 变到 100 时数字向左"长"出去,而不是整体偏移。
 *
 * 无效读数显示 "---" 而不是 "0":读数故障时显示 0 会让人误以为
 * 凉了可以摸,而实际情况可能正在加热。
 *
 * dc 是 0.1°C 单位,这里必须先除以 10 —— 曾经漏掉这一步,直接把
 * 1502 当成 1502°C 再钳到 999,于是 100°C 以上全显示 "999"。
 * 这个错在纯逻辑测试里看不出来(数字确实在 0..999 范围内合法),
 * 只有把帧渲染出来才看得见。
 */
static void draw_temperature(int16_t x_right, int16_t dc, bool valid)
{
    int16_t v;

    if (!valid) {
        /* 三个横杠表示无读数。与数字一样右对齐:三个位各占一个步进,
         * 起点是 x_right - 3*步进,从左往右画。 */
        int16_t x = (int16_t)(x_right - 3 * HP_DIGIT_ADVANCE);
        for (int i = 0; i < 3; ++i) {
            OLED_DrawBox((int16_t)(x + 4), 14, 14, 4);
            x = (int16_t)(x + HP_DIGIT_ADVANCE);
        }
        return;
    }

    /* 0.1°C → 整数 °C,四舍五入。负温度取绝对值显示(加热台正常工作
     * 不会低于 0°C,真出现负值说明是冷启动或传感器问题,显示绝对值
     * 比显示一个 "-" 更不容易被误解为读数错误)。 */
    if (dc < 0) {
        v = (int16_t)((-dc + 5) / 10);
    } else {
        v = (int16_t)((dc + 5) / 10);
    }
    if (v > 999) v = 999;

    /*
     * 起点固定为 x_right - 3 个步进,再按"有几位"从左往右依次画。
     *
     * 注意这样得到的是**左对齐**:2 位数占 x=0 和 x=22,右侧 x=44 空着;
     * 1 位数只占 x=0。颜色/可读性上没问题,但数字位数变化时左边不动、
     * 右边出现空隙。若将来要改成真正的右对齐,把起点改成
     *   x = x_right - 位数 * HP_DIGIT_ADVANCE
     * 并同步更新 tests/test_ui_layout.py 里的坐标断言。
     * 这里先不改行为,只把注释改成与实际代码一致 —— 原注释写的是
     * "右对齐、短数字左边空着",与代码相反。
     *
     * 不能像第一版那样"从右往左、每画一位减一个步进":
     *   x = 66; x -= 22 → 44 画百位; x -= 22 → 22 画十位;
     *   x -= 22 → 0 画个位
     * 结果个位跑到最左边,150 被画成 051 —— 左右镜像了。
     * 这个错误在像素统计测试里完全看不出来(像素数一样),
     * 只有把字模逐位识别出来才暴露。
     */
    {
        int16_t x = (int16_t)(x_right - 3 * HP_DIGIT_ADVANCE);

        if (v >= 100) {
            draw_digit(x, (uint8_t)(v / 100));
            x = (int16_t)(x + HP_DIGIT_ADVANCE);
        }
        if (v >= 10) {
            draw_digit(x, (uint8_t)((v / 10) % 10));
            x = (int16_t)(x + HP_DIGIT_ADVANCE);
        }
        draw_digit(x, (uint8_t)(v % 10));
    }
}

/**
 * 画加热图标。一个简单的"热度"符号:三条向上的波纹。
 *
 * 原版用 32 帧动图(heating[] 位图数组),这里用静态图标 ——
 * 32 帧 × 128 字节 = 4KB flash,对 51KB 的可用空间来说不划算,
 * 而且这个图标只在"正在加热"时出现,静态已足够传达信息。
 */
static void draw_heat_icon(int16_t x, int16_t y)
{
    for (int i = 0; i < 3; ++i) {
        int16_t bx = (int16_t)(x + i * 5);
        OLED_DrawVLine(bx, (int16_t)(y + 4), 6);
        OLED_DrawPixel((int16_t)(bx - 1), (int16_t)(y + 2));
        OLED_DrawPixel((int16_t)(bx + 1), (int16_t)(y + 2));
        OLED_DrawPixel(bx, (int16_t)(y + 1));
    }
}

/**
 * 主界面绘制。
 *
 * 布局(128×32):
 *   0..66    温度三位数字
 *   68       竖分隔线
 *   70..127  两行状态
 */
static void draw_main(void)
{
    /* ---- 左:温度 ---- */
    draw_temperature(66, g_data.temp_dc, g_data.temp_valid);

    /* ---- 分隔线 ---- */
    OLED_DrawVLine(68, 2, 28);

    /*
     * ---- 右上:状态 ----
     *
     * 故障时这一行直接显示故障名,而不是"故障"两个字加下面一行原因:
     * 32 行屏只能放两行,把"故障"和"超温"拆成两行是浪费一行。
     */
    OLED_SetFont(kk_font_ui_body);
    if (g_data.safety_latched) {
        OLED_DrawUTF8(71, 0, safety_fault_short(g_data.fault));
    } else if (g_data.mode == CTRL_MODE_REFLOW) {
        OLED_DrawUTF8(71, 0, "回流");
    } else if (g_data.mode == CTRL_MODE_CONSTANT) {
        OLED_DrawUTF8(71, 0, "恒温");
    } else {
        OLED_DrawUTF8(71, 0, "待机");
    }

    if (g_data.heating && !g_data.safety_latched) {
        draw_heat_icon(112, 0);
    }

    /*
     * ---- 右下:目标温度 / 回流进度 / 故障提示 ----
     *
     * 恒温显示目标温度(带一位小数),回流显示进度百分比。
     * 故障时显示"已锁定",提示用户必须复位 —— 这是操作者
     * 最需要知道的一件事,比具体故障码重要。
     */
    if (g_data.safety_latched) {
        OLED_DrawUTF8(71, 16, "已锁定");
        return;
    }

    if (g_data.mode == CTRL_MODE_REFLOW) {
        /*
         * 回流进度:两位数百分比。
         *
         * 不用 sprintf —— 固件里没有 printf 的浮点和大缓冲区,
         * 手动拼两位数字更省空间也更可预测。
         * 10 以下只画一位(前面加空格),避免显示 "05%"。
         */
        char buf[5];
        uint8_t p = g_data.progress_pct;
        if (p > 99) p = 99;
        if (p >= 10) {
            buf[0] = (char)('0' + p / 10);
            buf[1] = (char)('0' + p % 10);
            buf[2] = '%';
            buf[3] = '\0';
            OLED_DrawUTF8(71, 16, buf);
        } else {
            buf[0] = (char)('0' + p);
            buf[1] = '%';
            buf[2] = '\0';
            OLED_DrawUTF8(71, 16, buf);
        }
    } else if (g_data.mode == CTRL_MODE_CONSTANT) {
        char buf[10];
        fmt_temp(buf, sizeof(buf), g_target_dc, true);
        OLED_DrawUTF8(71, 16, buf);
    } else {
        /* 待机时显示用户设定,让操作者知道按下去会加热到多少 */
        char buf[10];
        fmt_temp(buf, sizeof(buf), g_target_dc, true);
        OLED_DrawUTF8(71, 16, buf);
    }
}

/* ===================== 自定义页回调 ===================== */

void KK_UI_CustomOnEnter(KK_UI_PageId page)
{
    (void)page;
}

void KK_UI_CustomOnLeave(KK_UI_PageId page)
{
    (void)page;
}

void KK_UI_CustomOnInput(KK_UI_PageId page, KK_UI_InputEvent event)
{
    (void)page;

    /*
     * 主界面两件事:旋转调目标温度,按下进菜单。
     *
     * 之前这里只处理了旋转,没有处理 OK 键 —— 结果主界面没有任何
     * 进入菜单的入口,菜单、语言、亮度这些页面全都存在但够不着。
     * 屏幕上只能看到数字跳动,用户会以为功能没做。
     *
     * 这就是"自定义页必须自己实现导航"的代价:框架不会替你猜
     * 哪个键该进哪个页。
     */
    if (event.action == KK_UI_INPUT_OK) {
        /* 只在按下那一刻响应一次;重复事件由框架在长按时发出,
         * 这里不接,避免长按一下跳进跳出多次。 */
        if (event.source == KK_UI_INPUT_PRESS) {
            (void)KK_UI_NavigateTo(HP_PAGE_MENU, g_now_ms);
        }
        return;
    }

    if (event.source == KK_UI_INPUT_ENCODER) {
        int16_t delta;
        /* 编码器正转 = Down = 增大(与 kk_ui 的约定一致) */
        delta = (int16_t)(event.steps * HP_TARGET_STEP_DC);
        if (event.action == KK_UI_INPUT_DOWN) {
            hp_ui_adjust_target(delta);
        } else if (event.action == KK_UI_INPUT_UP) {
            hp_ui_adjust_target((int16_t)-delta);
        }
    }
}

bool KK_UI_CustomOnTick(KK_UI_PageId page, uint32_t now_ms)
{
    (void)page;
    g_now_ms = now_ms;
    /* 返回 true 表示"需要重绘"。温度每 100ms 变一次,每次都重绘
     * 会让 I2C 占用偏高;这里跟着数据变化走,由 set_data 触发。 */
    return true;
}

void KK_UI_CustomOnDraw(KK_UI_PageId page, int16_t x_offset,
                        int16_t clip_x, uint16_t clip_width)
{
    (void)page;
    (void)x_offset;
    (void)clip_x;
    (void)clip_width;

    /* 主页用自定义页实现。翻页动画期间 kk_ui 会带 x_offset 平移绘制,
     * 这里忽略偏移量 —— 大数字的平移看起来比淡入更自然,而
     * 实现偏移需要额外裁剪逻辑,收益不大。 */
    draw_main();
}

/* ===================== 菜单页 ===================== */

/*
 * 主菜单。
 *
 * 每一项的 ref 按 type 解释:Bool 项用绑定下标,Action 项用事件 ID,
 * Page 项用页面 ID。这三个值空间互不相干,写错不会编译报错,
 * 只会在运行时表现为"进错页"或"校验失败黑屏"。
 */
/*
 * 菜单标签为什么是"可变指针"而不是字符串常量:
 *
 * kk_ui 的 MenuItem.label 是 const char *,它在绘制时才取这个指针。
 * 语言切换不需要重建整个菜单 —— 只要让这些指针指向当前语言的
 * 字符串即可。所以标签放进一个可写数组,由 menu_labels_sync()
 * 在语言变化后重填。
 *
 * 如果用字符串常量,切语言就必须重建 KK_UI_App 并重新 Init,
 * 那会丢失当前页面和菜单选中位置,体验很差。
 */
#define MAIN_ITEM_COUNT 10u
static const char *main_labels[MAIN_ITEM_COUNT];
static KK_UI_MenuItem main_items[MAIN_ITEM_COUNT];

static const struct {
    KK_UI_MenuItemType type;
    uint16_t ref;
    hp_text_id_t text;
} main_spec[MAIN_ITEM_COUNT] = {
    {KK_UI_MENU_BOOL,   BIND_MODE_REFLOW,    HP_TXT_REFLOW_MODE},
    {KK_UI_MENU_ACTION, HP_ACT_START,        HP_TXT_START_HEAT},
    {KK_UI_MENU_ACTION, HP_ACT_STOP,         HP_TXT_STOP_HEAT},
    {KK_UI_MENU_PAGE,   HP_PAGE_MENU_PROFILE,HP_TXT_PROFILE},
    {KK_UI_MENU_PAGE,   HP_PAGE_MENU_DISPLAY,HP_TXT_UI_SETTINGS},
    {KK_UI_MENU_PAGE,   HP_PAGE_INFO_STATUS, HP_TXT_STATUS_DETAIL},
    {KK_UI_MENU_PAGE,   HP_PAGE_INFO_DEVICE, HP_TXT_DEVICE_INFO},
    {KK_UI_MENU_ACTION, HP_ACT_CLEAR_FAULT,  HP_TXT_CLEAR_FAULT},
    /*
     * 风扇:BOOL 开关,显示 kk_ui 全局的 on/off 文案("开"/"关")。
     *
     * 它是**运行时**开关,故意不落盘:重启后风扇必须回到关闭。
     * 理由是风扇接的是 +5V 独立供电,开机自启会让用户在不知情时
     * 听到风扇转,而且这不是"设置"而是"动作" —— 与亮度、语言这类
     * 用户偏好性质不同。所以它不放进 config,也不进 settings_poll_changes()。
     */
    {KK_UI_MENU_BOOL,   BIND_FAN,            HP_TXT_FAN},
    {KK_UI_MENU_PAGE,   HP_PAGE_INFO_ABOUT,  HP_TXT_ABOUT},
};

/* 回流参数:Bool 不适用,全部是整数编辑器。返回由 kk_ui 自动加在末尾。 */
#define PROFILE_ITEM_COUNT 4u
static const char *profile_labels[PROFILE_ITEM_COUNT];
static KK_UI_MenuItem profile_items[PROFILE_ITEM_COUNT];

static const struct {
    uint16_t ref;
    hp_text_id_t text;
} profile_spec[PROFILE_ITEM_COUNT] = {
    {BIND_PREHEAT_TEMP, HP_TXT_PREHEAT_TEMP},
    {BIND_PREHEAT_SOAK, HP_TXT_PREHEAT_TIME},
    {BIND_REFLOW_TEMP,  HP_TXT_REFLOW_TEMP},
    {BIND_REFLOW_SOAK,  HP_TXT_REFLOW_TIME},
};

/* 界面设置菜单:三行,全部是 INT 编辑器。 */
#define DISPLAY_ITEM_COUNT 3u
static const char *display_labels[DISPLAY_ITEM_COUNT];
static KK_UI_MenuItem display_items[DISPLAY_ITEM_COUNT];

static const struct {
    uint16_t ref;
    hp_text_id_t text;
    bool is_bool;
} display_spec[DISPLAY_ITEM_COUNT] = {
    {0xFFFFU /* 子页:语言 */, HP_TXT_LANGUAGE,   false},
    {BIND_DISPLAY_BRIGHT,      HP_TXT_BRIGHTNESS, false},
    {0xFFFEU /* 子页:开机页 */, HP_TXT_BOOT_PAGE, false},
};

/*
 * 为什么用 0xFFFF/0xFFFE 这种"哨兵值"标记子页项:
 *
 * display_spec 描述的是"界面设置菜单里每一行长什么样"。其中两项
 * 不编辑数字,而是跳进下一层子页。但菜单项类型(INT/BOOL/ACTION/
 * PAGE)是确定的:编辑器项必须是 INT,子页项必须是 PAGE。
 *
 * 用两个不会被任何绑定下标占用的值当哨兵,在 menu_labels_sync()
 * 里据此决定类型和 ref,比在结构体里再加一个枚举字段更省空间 ——
 * 这块屏幕和 flash 都很紧。
 */
#define DISPLAY_REF_SUB_LANG 0xFFFFU
#define DISPLAY_REF_SUB_BOOT 0xFFFEU

/* ===================== 语言 / 开机页 子菜单 ===================== */

#define LANG_ITEM_COUNT 2u
static const char *lang_labels[LANG_ITEM_COUNT];
static KK_UI_MenuItem lang_items[LANG_ITEM_COUNT];
static uint8_t lang_states[(LANG_ITEM_COUNT + 3u) / 4u];

#define BOOT_ITEM_COUNT 2u
static const char *boot_labels[BOOT_ITEM_COUNT];
static KK_UI_MenuItem boot_items[BOOT_ITEM_COUNT];
static uint8_t boot_states[(BOOT_ITEM_COUNT + 3u) / 4u];

/* 菜单项状态表(2 位/项,由 kk_ui 管理)。 */
static uint8_t main_states[(MAIN_ITEM_COUNT + 3u) / 4u];
static uint8_t profile_states[(PROFILE_ITEM_COUNT + 3u) / 4u];
static uint8_t display_states[(DISPLAY_ITEM_COUNT + 3u) / 4u];

/* ===================== 信息页 ===================== */

/*
 * 信息行也是"可变标签":名称随语言变,值由运行数据或常量提供。
 * 这些数组必须是可写的,因为 kk_ui 的 InfoRow 存的是指针,
 * 语言切换时只改 name 指针,不用重建页面。
 */
#define STATUS_ROW_COUNT 7u
static const char *status_names[STATUS_ROW_COUNT];
static KK_UI_InfoRow status_rows[STATUS_ROW_COUNT];

static const hp_text_id_t status_name_ids[STATUS_ROW_COUNT] = {
    HP_TXT_CUR_TEMP, HP_TXT_TARGET_TEMP, HP_TXT_WORK_MODE,
    HP_TXT_STAGE, HP_TXT_DUTY, HP_TXT_PROGRESS, HP_TXT_SAFETY
};

#define ABOUT_ROW_COUNT 7u
static const char *about_names[ABOUT_ROW_COUNT];
static KK_UI_InfoRow about_rows[ABOUT_ROW_COUNT];

static const hp_text_id_t about_name_ids[ABOUT_ROW_COUNT] = {
    HP_TXT_DEVICE_NAME, HP_TXT_BL_VERSION, HP_TXT_APP_VERSION,
    HP_TXT_MCU, HP_TXT_TEMP_RANGE, HP_TXT_HEAT_METHOD, HP_TXT_LICENSE
};

/* 设备信息页:与"关于"合并成一页,显示名称 + 版本 + 硬件信息。 */
#define DEVICE_ROW_COUNT 6u
static const char *device_names[DEVICE_ROW_COUNT];
static KK_UI_InfoRow device_rows[DEVICE_ROW_COUNT];

static const hp_text_id_t device_name_ids[DEVICE_ROW_COUNT] = {
    HP_TXT_DEVICE_NAME, HP_TXT_BL_VERSION, HP_TXT_APP_VERSION,
    HP_TXT_MCU, HP_TXT_TEMP_RANGE, HP_TXT_HEAT_METHOD
};

/* ===================== 设备信息页的静态值 ===================== */

/*
 * 设备信息页的右侧列。这些是常量,只在初始化和语言切换后填一次。
 *
 * 版本号从 protocol.h 的宏拼出来,不手写字符串 —— 手写的版本号
 * 迟早会忘记更新,而"关于页显示的版本和实际固件不一致"是那种
 * 平时没人看、真出问题时又会误导人的错误。
 */
static char s_txt_bl_ver[12];
static char s_txt_app_ver[12];

static void fmt_version(char *buf, uint16_t cap, int major, int minor, int patch)
{
    /* 拼成 "v1.2.3",不用 snprintf(固件没链接 stdio) */
    uint16_t n = 0;
    char digits[4][4];
    int vals[3];
    int i;

    vals[0] = major; vals[1] = minor; vals[2] = patch;

    if (buf == NULL || cap < 6) return;
    buf[n++] = 'v';
    for (i = 0; i < 3; ++i) {
        int v = vals[i];
        uint16_t d = 0;
        do {
            digits[i][d++] = (char)('0' + (v % 10));
            v /= 10;
        } while (v > 0 && d < 3u);
        while (d > 0u && n + 1u < cap) {
            buf[n++] = digits[i][--d];
        }
        if (i < 2 && n + 1u < cap) buf[n++] = '.';
    }
    buf[n] = '\0';
}

/**
 * 填设备信息页的值列。
 *
 * 这个函数在初始化和语言切换后调用。注意"设备名称"是唯一
 * 可能需要用户定制的一项 —— 现在写死,将来可以放进配置结构体
 * 里让用户改(需要更大的配置空间和字符串编辑 UI,暂不做)。
 */
static void info_values_sync(void)
{
    fmt_version(s_txt_bl_ver, sizeof(s_txt_bl_ver),
                BL_VERSION_MAJOR, BL_VERSION_MINOR, BL_VERSION_PATCH);
    fmt_version(s_txt_app_ver, sizeof(s_txt_app_ver),
                APP_VERSION_MAJOR, APP_VERSION_MINOR, APP_VERSION_PATCH);

    device_rows[0].value = "HeatingPlate";     /* 设备名称 */
    device_rows[1].value = s_txt_bl_ver;       /* 引导版本 */
    device_rows[2].value = s_txt_app_ver;      /* 固件版本 */
    device_rows[3].value = "STM32F103C8T6";    /* 主控 */
    device_rows[4].value = "0-250C";           /* 温度范围 */
    device_rows[5].value = "ZERO-CROSS";       /* 加热方式 */

    about_rows[0].value = "HeatingPlate";
    about_rows[1].value = s_txt_bl_ver;
    about_rows[2].value = s_txt_app_ver;
    about_rows[3].value = "STM32F103C8T6";
    about_rows[4].value = "0-250C";
    about_rows[5].value = "ZERO-CROSS";
    about_rows[6].value = "MIT";
}

/**
 * 按当前语言重填所有菜单标签。
 *
 * 必须在 hp_ui_init() 和每次语言变化后调用。菜单项的 label 指针
 * 指向 s_text 里的静态字符串,所以只要重填一次就能整体换语言,
 * 不需要重建 KK_UI_App。
 */
static void menu_labels_sync(void)
{
    uint16_t i;

    for (i = 0U; i < MAIN_ITEM_COUNT; ++i) {
        main_labels[i]    = hp_txt(main_spec[i].text);
        main_items[i].label = main_labels[i];
        main_items[i].type  = main_spec[i].type;
        main_items[i].ref   = main_spec[i].ref;
    }
    for (i = 0U; i < PROFILE_ITEM_COUNT; ++i) {
        profile_labels[i]      = hp_txt(profile_spec[i].text);
        profile_items[i].label = profile_labels[i];
        profile_items[i].type  = KK_UI_MENU_INT;
        profile_items[i].ref   = profile_spec[i].ref;
    }
    for (i = 0U; i < DISPLAY_ITEM_COUNT; ++i) {
        display_labels[i]      = hp_txt(display_spec[i].text);
        display_items[i].label = display_labels[i];
        if (display_spec[i].ref == DISPLAY_REF_SUB_LANG) {
            display_items[i].type = KK_UI_MENU_PAGE;
            display_items[i].ref  = HP_PAGE_MENU_LANGUAGE;
        } else if (display_spec[i].ref == DISPLAY_REF_SUB_BOOT) {
            display_items[i].type = KK_UI_MENU_PAGE;
            display_items[i].ref  = HP_PAGE_MENU_BOOT;
        } else {
            display_items[i].type = KK_UI_MENU_INT;
            display_items[i].ref  = display_spec[i].ref;
        }
    }

    /*
     * 语言子页:两项都是动作项,选中即生效。
     *
     * 为什么不在标签上标"→ 当前"?kk_ui 的菜单项只有 label 一个
     * 文本位,再加标记要拼接字符串;而这两个子页本来就只有两项,
     * 用户一眼能看完,标记的收益不大。将来如果需要,可以在
     * label 后面拼 " *",这里留好位置。
     */
    lang_labels[0]      = hp_txt(HP_TXT_LANG_ZH);
    lang_items[0].label = lang_labels[0];
    lang_items[0].type  = KK_UI_MENU_ACTION;
    lang_items[0].ref   = HP_ACT_LANG_ZH;

    lang_labels[1]      = hp_txt(HP_TXT_LANG_EN);
    lang_items[1].label = lang_labels[1];
    lang_items[1].type  = KK_UI_MENU_ACTION;
    lang_items[1].ref   = HP_ACT_LANG_EN;

    /* 开机页子页:同样是两项动作项。 */
    boot_labels[0]      = hp_txt(HP_TXT_BOOT_MAIN);
    boot_items[0].label = boot_labels[0];
    boot_items[0].type  = KK_UI_MENU_ACTION;
    boot_items[0].ref   = HP_ACT_BOOT_MAIN;

    boot_labels[1]      = hp_txt(HP_TXT_BOOT_MENU);
    boot_items[1].label = boot_labels[1];
    boot_items[1].type  = KK_UI_MENU_ACTION;
    boot_items[1].ref   = HP_ACT_BOOT_MENU;
}

/*
 * 信息页的行名也要跟着语言变。
 *
 * 注意"值"(右侧那列)不用重建:温度、占空比这些是运行数据,
 * 但工作模式、故障名这类是文案,它们由 ui_data_poll 每次刷新时
 * 用当前语言重新生成,所以这里只管行名。
 */
static void info_labels_sync(void)
{
    uint16_t i;

    for (i = 0U; i < STATUS_ROW_COUNT; ++i) {
        status_names[i]        = hp_txt(status_name_ids[i]);
        status_rows[i].name    = status_names[i];
    }
    for (i = 0U; i < ABOUT_ROW_COUNT; ++i) {
        about_names[i]        = hp_txt(about_name_ids[i]);
        about_rows[i].name    = about_names[i];
    }
    for (i = 0U; i < DEVICE_ROW_COUNT; ++i) {
        device_names[i]        = hp_txt(device_name_ids[i]);
        device_rows[i].name    = device_names[i];
    }
}

/* ===================== 设置变更检测与落盘 ===================== */

/**
 * 检测设置是否变化,变化则落盘。
 *
 * 为什么用"轮询比较"而不是"编辑器确认事件":
 *
 * kk_ui 的 INT 编辑器在确认时会把值写进绑定的变量,但**不产生
 * 应用程序可见的事件**(它内部消费掉了)。要给每种设置单独加
 * 事件,就得改 kk_ui 的核心。轮询比较的代价是每次 loop 做三次
 * 整数比较,可以忽略;好处是不用碰上游代码,而且对将来新增的
 * 设置项自动生效。
 *
 * 落盘失败会回滚并在屏幕上提示 —— 用户改设置必须得到明确反馈,
 * 否则重启后变回去会被当成固件 bug。
 */
static void settings_poll_changes(void)
{
    static int32_t last_bright = -1;
    static int     last_lang   = -1;
    static int     last_boot   = -1;
    bool changed;

    /* 首次调用只记录基线,不触发保存 */
    if (last_bright < 0) {
        last_bright = g_set_bright;
        last_lang   = g_set_lang_en ? 1 : 0;
        last_boot   = g_set_boot_menu ? 1 : 0;
        return;
    }

    changed = (g_set_bright != last_bright) ||
              ((g_set_lang_en ? 1 : 0) != last_lang) ||
              ((g_set_boot_menu ? 1 : 0) != last_boot);
    if (!changed) return;

    {
        ui_lang_t old_lang = hp_text_lang();
        bool ok = settings_apply();

        if (ok) {
            toast(hp_txt(HP_TXT_SAVED));
            /* 语言变了就重填所有标签 —— 包括菜单项和信息页行名。
             * 必须在 apply 成功之后做,失败时界面保持原语言。 */
            if (hp_text_lang() != old_lang) {
                menu_labels_sync();
                info_labels_sync();
            }
        } else {
            toast(hp_txt(HP_TXT_SAVE_FAILED));
        }

        /* 无论成功失败,都同步基线到"当前实际值"。失败时
         * settings_apply 已经把 g_set_* 回滚了,所以这里记录的
         * 是回滚后的值,不会反复重试保存。 */
        last_bright = g_set_bright;
        last_lang   = g_set_lang_en ? 1 : 0;
        last_boot   = g_set_boot_menu ? 1 : 0;
    }
}

/* ===================== 状态名(双语) ===================== */

/*
 * 控制层和安全层各自有中文名称函数(ctrl_stage_name 等),
 * 但它们是给日志和调试用的中文常量,不适合直接显示在多语言
 * 界面里。所以界面层自己维护一份双语映射。
 *
 * 为什么不把控制层改成双语:那会让控制模块依赖 UI 的语言状态,
 * 分层就乱了。控制层只负责逻辑,文案属于界面。
 */
static const char *fault_text(int fault)
{
    switch (fault) {
    case SAFETY_FAULT_OVERTEMP:     return hp_txt(HP_TXT_FAULT_OVERTEMP);
    case SAFETY_FAULT_CRITICAL:     return hp_txt(HP_TXT_FAULT_CRITICAL);
    case SAFETY_FAULT_SENSOR_OPEN:  return hp_txt(HP_TXT_FAULT_OPEN);
    case SAFETY_FAULT_SENSOR_SHORT: return hp_txt(HP_TXT_FAULT_SHORT);
    case SAFETY_FAULT_STALE:        return hp_txt(HP_TXT_FAULT_STALE);
    default:                        return hp_txt(HP_TXT_FAULT_GENERIC);
    }
}

/** 回流阶段名。32 行屏一行只放得下 4 个字,所以用短名。 */
static void fmt_stage(char *buf, uint16_t cap, int stage)
{
    const char *name;
    uint16_t i = 0;

    if (buf == NULL || cap < 2) return;

    switch (stage) {
    case REFLOW_STAGE_PREHEAT_RAMP: name = "预热"; break;
    case REFLOW_STAGE_PREHEAT_SOAK: name = "恒温1"; break;
    case REFLOW_STAGE_REFLOW_RAMP:  name = "回流"; break;
    case REFLOW_STAGE_REFLOW_SOAK:  name = "恒温2"; break;
    case REFLOW_STAGE_DONE:         name = "--"; break;
    default:                        name = "?"; break;
    }
    while (name[i] != '\0' && i + 1u < cap) {
        buf[i] = name[i];
        ++i;
    }
    buf[i] = '\0';
}


/* ===================== 绑定 ===================== */

/*
 * 整数绑定:菜单里的数字编辑器直接写这些变量。
 * min/max 是硬边界,step 是编码器一格的步进。
 */
static const KK_UI_IntBinding int_bindings[] = {
    /*
     * 温度绑定的值是 0.1°C(600 = 60.0°C),与固件内部单位一致,
     * 避免在 UI 层做乘 10 的换算 —— 那类换算最容易出 off-by-10 的错。
     * 显示时由 kk_ui 直接打数字,所以单位串写 "dC"(0.1°C 的缩写),
     * 而不是 "C",否则用户会以为 600 是 600°C。
     */
    {"预热温度", &g_preheat_temp, 600, 2000, 10U, "dC",
     (KK_UI_EventId)0},
    {"预热时间", &g_preheat_soak, 10, 300, 5U, "s",
     (KK_UI_EventId)0},
    {"回流温度", &g_reflow_temp, 1800, 2500, 10U, "dC",
     (KK_UI_EventId)0},
    {"回流时间", &g_reflow_soak, 10, 180, 5U, "s",
     (KK_UI_EventId)0},

    /*
     * 界面设置三项。
     *
     * 语言:0=中文 1=英文。范围锁在 0..1,避免出现"语言=7"这种
     * 无效状态 —— 无效枚举会让文案表越界。
     * 亮度:0..255,0 表示用驱动默认值。
     * 开机页:0=主界面 1=菜单。
     *
     * 这三项改变后需要落盘,但 kk_ui 的 INT 编辑器不会告诉我们
     * "什么时候改完了"。做法是在 hp_ui_process_events 之外,
     * 每次 ui_data_poll 时比较一次,有变化就保存 —— 见
     * settings_poll_changes()。
     */
    {"亮度", &g_set_bright, 0, 255, 8U, "", (KK_UI_EventId)0}
};

static const KK_UI_BoolBinding bool_bindings[] = {
    {"回流模式", &g_mode_is_reflow,   (KK_UI_EventId)0},
    {"Fan",      &g_fan_on,           (KK_UI_EventId)0},
    {"语言",     &g_set_lang_en,      (KK_UI_EventId)0},
    {"开机页",   &g_set_boot_menu,    (KK_UI_EventId)0}
};

/* ===================== 页面表 ===================== */

/*
 * 一个极小的占位图标(16×16 XBM):一个方框。
 *
 * 为什么需要它:kk_ui 在校验配置时会遍历 home 页,若某页的
 * items == NULL 或 item_count == 0 就直接返回配置错误,
 * KK_UI_Init() 失败 → 整个 UI 不工作 → 屏幕全黑(实测就是这样)。
 * 也就是说 home 页不能为空,即使用不到。
 *
 * 本项目的界面全部从主界面经菜单进入,不用图标网格,所以这里放
 * 一个最小可用的条目:一个方框图标,指向主界面自己。用户看不到它,
 * 它只是为了让校验通过。
 */
static const uint8_t hp_placeholder_icon[32] = {
    0xFF, 0xFF, 0x01, 0x80, 0x01, 0x80, 0x01, 0x80,
    0x01, 0x80, 0x01, 0x80, 0x01, 0x80, 0x01, 0x80,
    0x01, 0x80, 0x01, 0x80, 0x01, 0x80, 0x01, 0x80,
    0x01, 0x80, 0x01, 0x80, 0xFF, 0xFF, 0x00, 0x00
};

static const KK_UI_HomeItem home_items[] = {
    {"主界面", hp_placeholder_icon, HP_PAGE_MAIN}
};

static const KK_UI_HomePage home_pages[] = {
    {home_items, 1U}
};

/*
 * 语言和开机页为什么用"子菜单 + 动作项"而不是 BOOL 开关:
 *
 * kk_ui 的 BOOL 项显示的是全局的 on_text/off_text("开"/"关"),
 * 没有办法给单个项定制文案。语言项显示"关/开"用户根本看不懂
 * 现在选的是哪种语言。INT 编辑器又只能显示数字。
 *
 * 所以改成:菜单项进入一个只有两行的子页(中文 / 英文),
 * 选中哪行就切到哪种语言。显示清晰,也不需要改上游控件。
 * 当前选中的那行用 kk_ui 的菜单项状态表标出来 —— 见
 * display_states 的维护。
 */

static const KK_UI_MenuPage menu_pages[] = {
    {"菜单",     main_items,    main_states,    (uint16_t)MAIN_ITEM_COUNT},
    {"回流参数", profile_items, profile_states, (uint16_t)PROFILE_ITEM_COUNT},
    {"界面设置", display_items, display_states, (uint16_t)DISPLAY_ITEM_COUNT},
    {"语言",     lang_items,    lang_states,    (uint16_t)LANG_ITEM_COUNT},
    {"开机页",   boot_items,    boot_states,    (uint16_t)BOOT_ITEM_COUNT}
};

static const KK_UI_InfoPage info_pages[] = {
    {"状态详情", status_rows, (uint16_t)STATUS_ROW_COUNT},
    {"关于",     about_rows,  (uint16_t)ABOUT_ROW_COUNT},
    {"设备信息", device_rows, (uint16_t)DEVICE_ROW_COUNT}
};

/*
 * 路由表:PageId = 下标 + 1。
 *
 *   routes[0] → HP_PAGE_MAIN(1)         自定义页 index 0
 *   routes[1] → HP_PAGE_MENU(2)         菜单页 index 0
 *   routes[2] → HP_PAGE_MENU_PROFILE(3) 菜单页 index 1
 *   routes[3] → HP_PAGE_INFO_STATUS(4)  信息页 index 0
 *   routes[4] → HP_PAGE_INFO_ABOUT(5)   信息页 index 1
 *
 * route_count 必须 >= 所有菜单项引用的页面 ID,否则 kk_ui 校验
 * 失败、界面全黑 —— 这个错误在实际硬件上不会有任何提示。
 */
static const KK_UI_PageRoute routes[] = {
    {KK_UI_PAGE_CUSTOM, 0U},   /* 1 HP_PAGE_MAIN          */
    {KK_UI_PAGE_MENU,   0U},   /* 2 HP_PAGE_MENU          */
    {KK_UI_PAGE_MENU,   1U},   /* 3 HP_PAGE_MENU_PROFILE  */
    {KK_UI_PAGE_INFO,   0U},   /* 4 HP_PAGE_INFO_STATUS   */
    {KK_UI_PAGE_INFO,   1U},   /* 5 HP_PAGE_INFO_ABOUT    */
    {KK_UI_PAGE_MENU,   2U},   /* 6 HP_PAGE_MENU_DISPLAY  */
    {KK_UI_PAGE_MENU,   3U},   /* 7 HP_PAGE_MENU_LANGUAGE */
    {KK_UI_PAGE_INFO,   2U},   /* 8 HP_PAGE_INFO_DEVICE   */
    {KK_UI_PAGE_MENU,   4U}    /* 9 HP_PAGE_MENU_BOOT     */
};

static const KK_UI_App app = {
    .root_page   = HP_PAGE_MAIN,
    .routes      = routes,
    .route_count = (uint16_t)(sizeof(routes) / sizeof(routes[0])),
    .home_pages  = home_pages,
    .home_page_count = 1U,
    .menu_pages  = menu_pages,
    .menu_page_count = (uint16_t)(sizeof(menu_pages) / sizeof(menu_pages[0])),
    .info_pages  = info_pages,
    .info_page_count = (uint16_t)(sizeof(info_pages) / sizeof(info_pages[0])),
    .custom_page_count = 1U,
    .int_bindings = int_bindings,
    .int_binding_count = (uint16_t)(sizeof(int_bindings) / sizeof(int_bindings[0])),
    .bool_bindings = bool_bindings,
    .bool_binding_count = (uint16_t)(sizeof(bool_bindings) / sizeof(bool_bindings[0])),
    .confirm_descs = NULL,
    .confirm_desc_count = 0U,
    /* home_font 一般用于图标网格页;本项目主界面是自定义绘制,
     * 不经过那条路径,所以直接复用 body 字体,不额外维护字库。 */
    .fonts = {kk_font_ui_body, kk_font_ui_title, kk_font_ui_body},
    .texts = {"返回", "取消", "确定", "开", "关", "提示"}
};

/* ===================== 对外接口 ===================== */

void hp_ui_init(void)
{
    g_data.temp_dc     = 0;
    g_data.temp_valid  = false;
    g_data.mode        = CTRL_MODE_IDLE;
    g_data.stage       = REFLOW_STAGE_DONE;
    g_data.setpoint_dc = 0;
    g_data.target_dc   = g_target_dc;
    g_data.duty        = 0;
    g_data.progress_pct = 0;
    g_data.heating     = false;
    g_data.safety_latched = false;
    g_data.fault       = SAFETY_FAULT_NONE;
    g_cmd              = HP_UI_CMD_NONE;
    g_now_ms           = 0;

    strcpy(g_txt_temp, "--");
    strcpy(g_txt_target, "--");
    strcpy(g_txt_mode, "--");
    strcpy(g_txt_stage, "--");
    strcpy(g_txt_duty, "--");
    strcpy(g_txt_progress, "--");
    strcpy(g_txt_safety, hp_txt(HP_TXT_FAULT_GENERIC));

    /*
     * 载入用户设置并应用到界面。
     *
     * 顺序:先读 flash → 设当前语言 → 重填所有标签 → 刷新信息页值。
     * 语言必须在填标签之前设好,否则会先用旧语言填一遍再重填,
     * 虽然结果正确但多做一次无用功,也容易在将来引入显示闪烁。
     */
    settings_sync_from_config();
    hp_text_set_lang((ui_lang_t)g_cfg.lang);
    menu_labels_sync();
    info_labels_sync();
    info_values_sync();

    /*
     * 应用"开机页"设置。
     *
     * KK_UI_App.root_page 是 const 结构体里的字段,改不了 —— 它是
     * 上电默认值。所以开机页设置必须在 Init 之后用导航接口跳一次。
     *
     * 注意这里传 now=0:Init 刚完成,还没有 tick,导航在下一帧
     * 生效,不会因为 now 落后于页面时间戳而被忽略。
     */
    if (g_cfg.boot_page == (uint8_t)BOOT_PAGE_MENU) {
        (void)KK_UI_NavigateTo(HP_PAGE_MENU, 0U);
    }
}

const KK_UI_App *hp_ui_app(void)
{
    return &app;
}

void hp_ui_set_data(const hp_ui_data_t *data)
{
    if (data == NULL) return;
    g_data = *data;

    /*
     * 检测设置变更并落盘。放在这里而不是主循环里,是因为
     * set_data 本来就是"界面数据刷新"的入口,设置属于界面状态。
     * 主循环只需要关心业务,不必知道设置什么时候该保存。
     */
    settings_poll_changes();

    /* 同步更新信息页的文本。InfoPage 存的是指针,所以必须写进
     * 静态缓冲区,不能传栈上的临时数组。 */
    fmt_temp(g_txt_temp, sizeof(g_txt_temp), data->temp_dc, data->temp_valid);
    fmt_temp(g_txt_target, sizeof(g_txt_target), g_target_dc, true);
    /* 模式和阶段名也要随语言变,所以不用 controller 里的中文常量,
     * 而是按当前语言取文案。 */
    switch (data->mode) {
    case CTRL_MODE_REFLOW:   strcpy(g_txt_mode, hp_txt(HP_TXT_MODE_REFLOW));   break;
    case CTRL_MODE_CONSTANT: strcpy(g_txt_mode, hp_txt(HP_TXT_MODE_CONSTANT)); break;
    default:                 strcpy(g_txt_mode, hp_txt(HP_TXT_MODE_IDLE));     break;
    }
    fmt_stage(g_txt_stage, sizeof(g_txt_stage), data->stage);
    fmt_int(g_txt_duty, sizeof(g_txt_duty), data->duty / 10, "%");
    fmt_int(g_txt_progress, sizeof(g_txt_progress),
            (int32_t)data->progress_pct, "%");

    if (data->safety_latched) {
        strcpy(g_txt_safety, fault_text(data->fault));
    } else {
        strcpy(g_txt_safety, hp_txt(HP_TXT_ON));
    }
}

hp_ui_cmd_t hp_ui_take_cmd(void)
{
    hp_ui_cmd_t c = g_cmd;
    g_cmd = HP_UI_CMD_NONE;
    return c;
}

int16_t hp_ui_adjust_target(int16_t delta_dc)
{
    int32_t v = (int32_t)g_target_dc + delta_dc;
    if (v < HP_TARGET_MIN_DC) v = HP_TARGET_MIN_DC;
    if (v > HP_TARGET_MAX_DC) v = HP_TARGET_MAX_DC;
    g_target_dc = (int16_t)v;
    return g_target_dc;
}

int16_t hp_ui_target_dc(void)
{
    return g_target_dc;
}

bool hp_ui_fan_on(void)
{
    return g_fan_on;
}

/** 故障短名,给 32 行小屏用(长名放不下)。 */
const char *safety_fault_short(safety_fault_t f)
{
    switch (f) {
    case SAFETY_FAULT_OVERTEMP:     return "超温";
    case SAFETY_FAULT_CRITICAL:     return "超温!";
    case SAFETY_FAULT_SENSOR_OPEN:  return "测温断";
    case SAFETY_FAULT_SENSOR_SHORT: return "测温短";
    case SAFETY_FAULT_STALE:        return "采样停";
    default:                        return "故障";
    }
}

/* ===================== 事件翻译 ===================== */

/**
 * 把 kk_ui 的事件 ID 翻译成业务动作。
 *
 * 为什么要这一层:kk_ui 的菜单项被激活时只往队列里塞一个
 * KK_UI_EventId(就是菜单项的 ref 字段)。应用必须自己轮询这个队列
 * 并把 ID 解释成具体动作。把解释逻辑集中在这里,业务层(main)
 * 就只需要处理 hp_ui_cmd_t 这几个明确的命令,不必知道 UI 内部
 * 用了哪些 ID。
 *
 * 事件 ID 用的是 HP_ACT_* 这一套,从 0x100 起,与页面 ID 完全隔开。
 */
void hp_ui_process_events(void)
{
    KK_UI_EventId ev;

    while (KK_UI_PollEvent(&ev)) {
        switch ((int)ev) {
        case HP_ACT_START:
            /*
             * 开始加热。模式由菜单里的"模式"开关决定:
             * 回流模式启动曲线,恒温模式启动定温。
             *
             * 注意目标温度用 g_target_dc(主页旋转设定),
             * 不用 int_binding 里的回流参数 —— 回流参数只在
             * 回流模式下有意义。
             */
            if (g_mode_is_reflow) {
                g_cmd = HP_UI_CMD_START_REFLOW;
            } else {
                g_cmd = HP_UI_CMD_START_CONSTANT;
            }
            break;

        case HP_ACT_STOP:
            g_cmd = HP_UI_CMD_STOP;
            break;

        case HP_ACT_CLEAR_FAULT:
            g_cmd = HP_UI_CMD_CLEAR_FAULT;
            break;

        /*
         * 语言选择。
         *
         * 这里只改 g_set_lang_en,真正的落盘由 settings_poll_changes()
         * 在下一轮 set_data 里做 —— 动作事件在中断/轮询上下文里,
         * 直接写 flash 会让主循环卡住十几毫秒(擦页期间),界面会
         * 明显卡顿。把"记录意图"和"执行落盘"分开,落盘发生在
         * 主循环的安全点。
         *
         * 这样也统一了路径:菜单里改的和编辑器里改的,最终都走
         * 同一个保存流程,不会出现两套逻辑。
         */
        case HP_ACT_LANG_ZH:
            g_set_lang_en = false;
            break;

        case HP_ACT_LANG_EN:
            g_set_lang_en = true;
            break;

        case HP_ACT_BOOT_MAIN:
            g_set_boot_menu = false;
            break;

        case HP_ACT_BOOT_MENU:
            g_set_boot_menu = true;
            break;

        /*
         * 回流参数微调:编码器在参数页里转动时,由 kk_ui 的 INT
         * 编辑器直接写绑定变量,不经过这里。这两个动作留给
         * "没有编辑器也能调"的场景(比如长按快捷键),现在不绑定
         * 到任何菜单项 —— 保留 ID 是为了将来加手势时不用再改
         * 事件空间。
         */
        case HP_ACT_PREHEAT_TEMP_UP:
            if (g_preheat_temp + HP_TARGET_STEP_DC <= 2000) {
                g_preheat_temp += HP_TARGET_STEP_DC;
            }
            break;

        case HP_ACT_PREHEAT_TEMP_DOWN:
            if (g_preheat_temp - HP_TARGET_STEP_DC >= 600) {
                g_preheat_temp -= HP_TARGET_STEP_DC;
            }
            break;

        default:
            /*
             * 其余事件(进入子页、INT/BOOL 编辑器的内部事件)由
             * kk_ui 自己处理,应用无需响应。
             *
             * 注意"回流模式"是 BOOL 绑定项,它的值变化由 kk_ui
             * 直接写进 g_mode_is_reflow,不产生这里需要处理的事件。
             */
            break;
        }
    }
}
