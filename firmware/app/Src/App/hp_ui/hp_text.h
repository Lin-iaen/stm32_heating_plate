/**
 * hp_text.h - 界面文案的双语表
 *
 * ================== 为什么集中在一张表里 ==================
 *
 * 直接散布在绘制代码里的字符串没法切换语言:改语言要重写整个 UI,
 * 或者到处写 if (lang == EN) "中文" else "English"。两者都不好维护。
 *
 * 这里把文案收进一张表,每条有中英两份。切换语言只改变"取哪一列",
 * 界面结构完全不动。
 *
 * ================== 与字体的关系 ==================
 *
 * 英文不需要单独的 ASCII 字库:文泉驿字体本身包含全部 95 个可打印
 * ASCII 字符(生成字体时一并请求了),所以中英两列共用同一套字模。
 *
 * 加新文案时:
 *   1. 在这里加一条枚举和两种语言;
 *   2. 把中文和英文的字符都补进 tools/font_charset.txt;
 *   3. 重新生成字体(见 docs/界面与字体.md)。
 *
 * 第 2、3 步忘了做不会编译报错,只会在屏幕上画空白 ——
 * tests/test_font_coverage.py 会拦住这种情况。
 */
#ifndef HP_TEXT_H
#define HP_TEXT_H

#include <stdint.h>

#include "app_config.h"

/** 界面文案的条目。加内容时加在 HP_TXT_COUNT 之前。 */
typedef enum {
    HP_TXT_RETURN = 0,
    HP_TXT_CANCEL,
    HP_TXT_CONFIRM,
    HP_TXT_ON,
    HP_TXT_OFF,
    HP_TXT_TITLE_MESSAGE,

    HP_TXT_MENU,
    HP_TXT_PROFILE,
    HP_TXT_UI_SETTINGS,
    HP_TXT_DEVICE_INFO,
    HP_TXT_STATUS_DETAIL,

    HP_TXT_REFLOW_MODE,
    HP_TXT_START_HEAT,
    HP_TXT_STOP_HEAT,
    HP_TXT_CLEAR_FAULT,
    HP_TXT_ABOUT,

    HP_TXT_PREHEAT_TEMP,
    HP_TXT_PREHEAT_TIME,
    HP_TXT_REFLOW_TEMP,
    HP_TXT_REFLOW_TIME,

    HP_TXT_LANGUAGE,
    HP_TXT_BRIGHTNESS,
    HP_TXT_BOOT_PAGE,
    HP_TXT_LANG_ZH,
    HP_TXT_LANG_EN,
    HP_TXT_BOOT_MAIN,
    HP_TXT_BOOT_MENU,
    HP_TXT_RESTORE_DEFAULT,
    HP_TXT_SAVED,
    HP_TXT_SAVE_FAILED,

    HP_TXT_CUR_TEMP,
    HP_TXT_TARGET_TEMP,
    HP_TXT_WORK_MODE,
    HP_TXT_STAGE,
    HP_TXT_DUTY,
    HP_TXT_PROGRESS,
    HP_TXT_SAFETY,

    HP_TXT_DEVICE,
    HP_TXT_MCU,
    HP_TXT_TEMP_RANGE,
    HP_TXT_HEAT_METHOD,
    HP_TXT_SOFTWARE,
    HP_TXT_LICENSE,
    HP_TXT_BL_VERSION,
    HP_TXT_APP_VERSION,
    HP_TXT_DEVICE_NAME,

    HP_TXT_MODE_IDLE,
    HP_TXT_MODE_CONSTANT,
    HP_TXT_MODE_REFLOW,
    HP_TXT_STANDBY,
    HP_TXT_HEATING,

    HP_TXT_FAULT_OVERTEMP,
    HP_TXT_FAULT_CRITICAL,
    HP_TXT_FAULT_OPEN,
    HP_TXT_FAULT_SHORT,
    HP_TXT_FAULT_STALE,
    HP_TXT_FAULT_GENERIC,

    HP_TXT_NOT_AVAILABLE,

    /*
     * 风机。
     *
     * 中英两列都是 "Fan":字库里没有"风""扇"等字形,凑不出中文词。
     * 要中文需补字符集并重新生成字体(仓库里没有字体生成脚本,
     * docs/界面与字体.md 也尚未落地)。缺字不报错,只画空白 ——
     * tests/test_font_coverage.py 负责拦住。
     */
    HP_TXT_FAN,

    HP_TXT_COUNT
} hp_text_id_t;

/**
 * 取一条文案。
 *
 * 返回的指针指向静态数据,永远有效,调用方不需要释放。
 * lang 越界时按中文处理 —— 宁可显示中文也不能显示空指针,
 * 后者会让 OLED_DrawUTF8 直接返回,屏幕上什么都没有。
 */
const char *hp_text(hp_text_id_t id, ui_lang_t lang);

/** 当前语言下的文案。界面代码用这个,少传一个参数。 */
const char *hp_txt(hp_text_id_t id);

/** 设置当前语言(只影响取文案,不负责保存)。 */
void hp_text_set_lang(ui_lang_t lang);

/** 当前语言。 */
ui_lang_t hp_text_lang(void);

#endif /* HP_TEXT_H */
