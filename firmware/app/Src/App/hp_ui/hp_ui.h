/**
 * hp_ui.h - 加热台业务界面,布局仿原版 QF-HP。
 *
 * ===================== 与原版的关系 =====================
 *
 * 原版用 1110 行 Oled.cpp + 1562 行 ui.cpp 手写像素。本项目不复制
 * 它的代码(AGPL-3.0),但**照它的信息布局做**:用户在两个界面之间
 * 切换时不必重新学。
 *
 * 原版主界面(128×32):
 *
 *     ┌────────────────────────────────────┐
 *     │  ┌──┐┌──┐┌──┐          回流        │
 *     │  │ 2││ 5││ 0│          [图标]      │
 *     │  └──┘└──┘└──┘                      │
 *     └────────────────────────────────────┘
 *      0        68    95
 *
 *   - 0..68:三个 20×32 的大号数字,显示当前温度(整数)
 *   - 69..  :模式文字「回流」/「恒温」
 *   - 95..  :加热中图标(动图),不加热时不显示
 *
 * 本实现保留这个布局,但数字用字模位图而非手绘,并把右侧改成
 * 信息量更大的两行:模式 + 目标温度/进度。
 *
 * ===================== 128×32 的空间分配 =====================
 *
 *   温度区   0..67   3 位数字,每位 22px 宽(含 2px 间距)
 *   分隔线   68      1px 竖线,视觉区分
 *   状态区   70..127 两行 14px
 *     第 1 行:「恒温」/「回流」+ 加热图标
 *     第 2 行:目标温度,或回流进度
 *
 * 32 行只能放两行 14px 文字,所以状态信息必须压缩到这个程度。
 * 这是屏幕的硬限制,不是设计选择。
 */
#ifndef HP_UI_H
#define HP_UI_H

#include <stdbool.h>
#include <stdint.h>

#include "kk_ui.h"
#include "controller.h"
#include "safety.h"

/** 界面用到的所有运行时数据,由 main 填充,UI 只读。 */
typedef struct {
    int16_t       temp_dc;      /**< 当前温度,0.1°C */
    bool          temp_valid;   /**< 温度读数是否有效(传感器故障时为 false) */
    ctrl_mode_t   mode;
    reflow_stage_t stage;
    int16_t       setpoint_dc;  /**< 当前设定值(斜坡输出) */
    int16_t       target_dc;    /**< 用户设定的目标 */
    int32_t       duty;         /**< 当前占空比千分数 */
    uint8_t       progress_pct; /**< 回流进度 0..100 */
    bool          heating;      /**< 是否在加热(占空比 > 0) */
    bool          safety_latched;
    safety_fault_t fault;
} hp_ui_data_t;

/** 界面要发回给业务层的动作。 */
typedef enum {
    HP_UI_CMD_NONE = 0,
    HP_UI_CMD_START_CONSTANT,   /**< 开始恒温,目标在 target_dc */
    HP_UI_CMD_START_REFLOW,     /**< 开始回流 */
    HP_UI_CMD_STOP,             /**< 停止加热 */
    HP_UI_CMD_CLEAR_FAULT,      /**< 清除安全锁存 */
} hp_ui_cmd_t;

/** 初始化界面模块。在 OLED_Init() 之后、KK_UI_Init() 之前调用。 */
void hp_ui_init(void);

/** 返回注册给 kk_ui 的 App 描述。 */
const KK_UI_App *hp_ui_app(void);

/** 由 main 每周期填充数据。 */
void hp_ui_set_data(const hp_ui_data_t *data);

/** 取一次待处理命令(取走即清除)。 */
hp_ui_cmd_t hp_ui_take_cmd(void);

/** 目标温度调整(编码器在主页旋转时调用),返回新值 0.1°C。 */
int16_t hp_ui_adjust_target(int16_t delta_dc);

/** 当前用户设定的目标温度。 */
int16_t hp_ui_target_dc(void);

/**
 * 风机当前是否被用户打开。
 *
 * 菜单里的 BOOL 项由 kk_ui 直接改绑定变量,**不产生事件** —— 所以
 * main 要主动轮询这个值再下推到硬件。与语言/亮度不同,风机是运行时
 * 开关,不落盘:重启后回到关闭。
 */
bool hp_ui_fan_on(void);

/** 故障短名(4 字内),给 128×32 小屏显示用。 */
const char *safety_fault_short(safety_fault_t f);

/**
 * 处理菜单动作事件。由 main 的 UI 轮询调用,把 KK_UI 事件翻译成
 * hp_ui_cmd_t 并挂起,供业务层取走。
 *
 * 单独抽出来是因为 kk_ui 的事件队列是异步的:菜单项被激活时
 * 只入队一个事件 ID,真正的动作要由应用在下一轮轮询里执行。
 */
void hp_ui_process_events(void);

#endif /* HP_UI_H */
