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
    HP_PAGE_INFO_ABOUT       /* 信息页:关于          → routes[4] */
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
    HP_ACT_CLEAR_FAULT            /* 清除安全锁存 */
};

/* int/bool 绑定下标:由 int_bindings[] / bool_bindings[] 的顺序决定 */
enum {
    BIND_PREHEAT_TEMP = 0,
    BIND_PREHEAT_SOAK,
    BIND_REFLOW_TEMP,
    BIND_REFLOW_SOAK
};

enum {
    BIND_MODE_REFLOW = 0
};

/* ===================== 运行时数据 ===================== */

static hp_ui_data_t g_data;
static hp_ui_cmd_t  g_cmd;
static int16_t      g_target_dc = 1500;   /* 用户设定,默认 150°C */
static bool         g_mode_is_reflow;     /* 菜单里的模式选择 */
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

/* 信息页用到的文本缓冲。必须静态,因为 InfoPage 存的是指针。 */
static char g_txt_temp[16]     = "--";
static char g_txt_target[16]   = "--";
static char g_txt_mode[16]     = "--";
static char g_txt_stage[16]    = "--";
static char g_txt_duty[16]     = "--";
static char g_txt_safety[24]   = "正常";
static char g_txt_progress[16] = "--";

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
     * 右对齐:先算出总共几位,再从左到右依次数位画。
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

    /* 主页:旋转调目标温度,按下进入菜单 */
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
static const KK_UI_MenuItem main_items[] = {
    {"回流模式",  KK_UI_MENU_BOOL,   BIND_MODE_REFLOW},
    {"开始加热",  KK_UI_MENU_ACTION, HP_ACT_START},
    {"停止加热",  KK_UI_MENU_ACTION, HP_ACT_STOP},
    {"回流参数",  KK_UI_MENU_PAGE,   HP_PAGE_MENU_PROFILE},
    {"状态详情",  KK_UI_MENU_PAGE,   HP_PAGE_INFO_STATUS},
    {"清除故障",  KK_UI_MENU_ACTION, HP_ACT_CLEAR_FAULT},
    {"关于设备",  KK_UI_MENU_PAGE,   HP_PAGE_INFO_ABOUT}
};

/* 回流参数:Bool 不适用,全部是整数编辑器。返回由 kk_ui 自动加在末尾。 */
static const KK_UI_MenuItem profile_items[] = {
    {"预热温度", KK_UI_MENU_INT, BIND_PREHEAT_TEMP},
    {"预热时间", KK_UI_MENU_INT, BIND_PREHEAT_SOAK},
    {"回流温度", KK_UI_MENU_INT, BIND_REFLOW_TEMP},
    {"回流时间", KK_UI_MENU_INT, BIND_REFLOW_SOAK}
};

/* 菜单项状态表(2 位/项,由 kk_ui 管理)。 */
static uint8_t main_states[(sizeof(main_items) / sizeof(main_items[0]) + 3) / 4];
static uint8_t profile_states[(sizeof(profile_items) / sizeof(profile_items[0]) + 3) / 4];

/* ===================== 信息页 ===================== */

static const KK_UI_InfoRow status_rows[] = {
    {"当前温度", g_txt_temp},
    {"目标温度", g_txt_target},
    {"工作模式", g_txt_mode},
    {"回流阶段", g_txt_stage},
    {"占空比",   g_txt_duty},
    {"回流进度", g_txt_progress},
    {"安全状态", g_txt_safety}
};

static const KK_UI_InfoRow about_rows[] = {
    {"设备",     "加热台复刻"},
    {"主控",     "STM32F103C8T6"},
    {"温度范围", "0-250C"},
    {"加热方式", "过零触发"},
    {"软件",     "v0.2.0"},
    {"授权",     "MIT"}
};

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
     (KK_UI_EventId)0}
};

static const KK_UI_BoolBinding bool_bindings[] = {
    {"回流模式", &g_mode_is_reflow, (KK_UI_EventId)0}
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

static const KK_UI_MenuPage menu_pages[] = {
    {"菜单", main_items, main_states,
     (uint16_t)(sizeof(main_items) / sizeof(main_items[0]))},
    {"回流参数", profile_items, profile_states,
     (uint16_t)(sizeof(profile_items) / sizeof(profile_items[0]))}
};

static const KK_UI_InfoPage info_pages[] = {
    {"状态详情", status_rows,
     (uint16_t)(sizeof(status_rows) / sizeof(status_rows[0]))},
    {"关于设备", about_rows,
     (uint16_t)(sizeof(about_rows) / sizeof(about_rows[0]))}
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
    {KK_UI_PAGE_CUSTOM, 0U},
    {KK_UI_PAGE_MENU,   0U},
    {KK_UI_PAGE_MENU,   1U},
    {KK_UI_PAGE_INFO,   0U},
    {KK_UI_PAGE_INFO,   1U}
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
    .fonts = {kk_font_ui_home, kk_font_ui_title, kk_font_ui_body},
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
    strcpy(g_txt_safety, "正常");
}

const KK_UI_App *hp_ui_app(void)
{
    return &app;
}

void hp_ui_set_data(const hp_ui_data_t *data)
{
    if (data == NULL) return;
    g_data = *data;

    /* 同步更新信息页的文本。InfoPage 存的是指针,所以必须写进
     * 静态缓冲区,不能传栈上的临时数组。 */
    fmt_temp(g_txt_temp, sizeof(g_txt_temp), data->temp_dc, data->temp_valid);
    fmt_temp(g_txt_target, sizeof(g_txt_target), g_target_dc, true);
    strcpy(g_txt_mode, ctrl_mode_name(data->mode));
    strcpy(g_txt_stage, ctrl_stage_name(data->stage));
    fmt_int(g_txt_duty, sizeof(g_txt_duty), data->duty / 10, "%");
    fmt_int(g_txt_progress, sizeof(g_txt_progress),
            (int32_t)data->progress_pct, "%");

    if (data->safety_latched) {
        strcpy(g_txt_safety, safety_fault_name(data->fault));
    } else {
        strcpy(g_txt_safety, "正常");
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
