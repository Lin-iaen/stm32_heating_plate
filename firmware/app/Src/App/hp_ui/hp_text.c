/**
 * hp_text.c - 双语文案表
 *
 * 表的结构是 [条目][语言]。用一个二维数组而不是两条 switch:
 * 加文案时只要在表里加一行,不会漏掉某一列 —— 而漏一列的表现是
 * 某种语言下显示空白,很难在代码审查里看出来。
 *
 * 注意英文列尽量短:128×32 的屏一行只有 16 个 ASCII 字符左右,
 * 中文大约是 9 个。超长的文案会被裁掉(不会报错),所以
 * tests/test_ui_layout.py 里对每帧都做了边界检查。
 */
#include "hp_text.h"

/* 语言列的顺序必须与 ui_lang_t 一致。 */
#define COL_ZH 0
#define COL_EN 1

static const char *const s_text[HP_TXT_COUNT][2] = {
    /* 对话框通用 */
    [HP_TXT_RETURN]          = {"返回", "Back"},
    [HP_TXT_CANCEL]          = {"取消", "Cancel"},
    [HP_TXT_CONFIRM]         = {"确定", "OK"},
    [HP_TXT_ON]              = {"开", "On"},
    [HP_TXT_OFF]             = {"关", "Off"},
    [HP_TXT_TITLE_MESSAGE]   = {"提示", "Notice"},

    /* 页面标题 / 菜单项 */
    [HP_TXT_MENU]            = {"菜单", "Menu"},
    [HP_TXT_PROFILE]         = {"回流参数", "Profile"},
    [HP_TXT_UI_SETTINGS]     = {"界面设置", "Display"},
    [HP_TXT_DEVICE_INFO]     = {"设备信息", "Device"},
    [HP_TXT_STATUS_DETAIL]   = {"状态详情", "Status"},

    [HP_TXT_REFLOW_MODE]     = {"回流模式", "Reflow"},
    [HP_TXT_START_HEAT]      = {"开始加热", "Start"},
    [HP_TXT_STOP_HEAT]       = {"停止加热", "Stop"},
    [HP_TXT_CLEAR_FAULT]     = {"清除故障", "Clear"},
    [HP_TXT_ABOUT]           = {"关于设备", "About"},

    [HP_TXT_PREHEAT_TEMP]    = {"预热温度", "Preheat"},
    [HP_TXT_PREHEAT_TIME]    = {"预热时间", "PreTime"},
    [HP_TXT_REFLOW_TEMP]     = {"回流温度", "ReflowT"},
    [HP_TXT_REFLOW_TIME]     = {"回流时间", "ReflowS"},

    /* 界面设置 */
    [HP_TXT_LANGUAGE]        = {"语言", "Language"},
    [HP_TXT_BRIGHTNESS]      = {"亮度", "Bright"},
    [HP_TXT_BOOT_PAGE]       = {"开机页", "BootPage"},
    [HP_TXT_LANG_ZH]         = {"中文", "Chinese"},
    [HP_TXT_LANG_EN]         = {"英文", "English"},
    [HP_TXT_BOOT_MAIN]       = {"主界面", "Main"},
    [HP_TXT_BOOT_MENU]       = {"菜单", "Menu"},
    [HP_TXT_RESTORE_DEFAULT] = {"恢复默认", "Restore"},
    [HP_TXT_SAVED]           = {"已保存", "Saved"},
    [HP_TXT_SAVE_FAILED]     = {"保存失败", "SaveFail"},

    /* 状态详情 */
    [HP_TXT_CUR_TEMP]        = {"当前温度", "Temp"},
    [HP_TXT_TARGET_TEMP]     = {"目标温度", "Target"},
    [HP_TXT_WORK_MODE]       = {"工作模式", "Mode"},
    [HP_TXT_STAGE]           = {"回流阶段", "Stage"},
    [HP_TXT_DUTY]            = {"占空比", "Duty"},
    [HP_TXT_PROGRESS]        = {"回流进度", "Progress"},
    [HP_TXT_SAFETY]          = {"安全状态", "Safety"},

    /* 设备信息 */
    [HP_TXT_DEVICE]          = {"设备", "Device"},
    [HP_TXT_MCU]             = {"主控", "MCU"},
    [HP_TXT_TEMP_RANGE]      = {"温度范围", "TempRange"},
    [HP_TXT_HEAT_METHOD]     = {"加热方式", "HeatMode"},
    [HP_TXT_SOFTWARE]        = {"软件", "Software"},
    [HP_TXT_LICENSE]         = {"授权", "License"},
    [HP_TXT_BL_VERSION]      = {"引导版本", "BL Ver"},
    [HP_TXT_APP_VERSION]     = {"固件版本", "AppVer"},
    [HP_TXT_DEVICE_NAME]     = {"设备名称", "DevName"},

    /* 运行状态 */
    [HP_TXT_MODE_IDLE]       = {"待机", "Idle"},
    [HP_TXT_MODE_CONSTANT]   = {"恒温", "Constant"},
    [HP_TXT_MODE_REFLOW]     = {"回流", "Reflow"},
    [HP_TXT_STANDBY]         = {"待机", "Standby"},
    [HP_TXT_HEATING]         = {"正在加热", "Heating"},

    /* 故障短名 */
    [HP_TXT_FAULT_OVERTEMP]  = {"超温", "OverTemp"},
    [HP_TXT_FAULT_CRITICAL]  = {"超温!", "Critical"},
    [HP_TXT_FAULT_OPEN]      = {"测温断", "SensorOpen"},
    [HP_TXT_FAULT_SHORT]     = {"测温短", "SensorShort"},
    [HP_TXT_FAULT_STALE]     = {"采样停", "NoSample"},
    [HP_TXT_FAULT_GENERIC]   = {"故障", "Fault"},

    [HP_TXT_NOT_AVAILABLE]   = {"--", "--"},

    /*
     * 风机。中英两列都是 "Fan":字库子集里没有"风""扇"等字形,
     * 而"风机"里的"风"同样缺(实测 kk_font_ui_body)。唯一可用的
     * 中文候选只有"机"一个字,凑不出词。
     *
     * 要显示中文需把缺的字补进 tools/font_charset.txt 并重新生成
     * kk_fonts.c —— 但仓库里没有字体生成脚本,docs/界面与字体.md
     * 也从未落地,所以这里先用英文。缺字不会报错,只会画空白,
     * tests/test_font_coverage.py 就是为了拦住这种情况。
     */
    [HP_TXT_FAN]             = {"Fan", "Fan"},
};

static ui_lang_t s_lang = LANG_ZH;

const char *hp_text(hp_text_id_t id, ui_lang_t lang)
{
    if ((unsigned)id >= (unsigned)HP_TXT_COUNT) {
        return "--";
    }
    if (lang != LANG_EN) {
        lang = LANG_ZH;   /* 越界一律按中文:宁可中文,不要空指针 */
    }
    return s_text[id][lang == LANG_EN ? COL_EN : COL_ZH];
}

const char *hp_txt(hp_text_id_t id)
{
    return hp_text(id, s_lang);
}

void hp_text_set_lang(ui_lang_t lang)
{
    s_lang = (lang == LANG_EN) ? LANG_EN : LANG_ZH;
}

ui_lang_t hp_text_lang(void)
{
    return s_lang;
}
