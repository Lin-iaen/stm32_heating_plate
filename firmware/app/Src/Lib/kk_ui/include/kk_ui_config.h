#ifndef KK_UI_CONFIG_H
#define KK_UI_CONFIG_H

/* Fixed-capacity runtime configuration. Projects may override any value from
 * their build system or from a project-local copy of this file. */

/* Logical panel geometry. The UI has one compile-time layout per build; it
 * never scales at runtime. Upstream ships and verifies 128x64. A 128x32 panel
 * selects KK_UI_COMPACT_LAYOUT below, and the project copy adjusts the layout
 * literals accordingly (see kk_ui_internal.h). */
#ifndef KK_UI_SCREEN_WIDTH
#define KK_UI_SCREEN_WIDTH 128
#endif
#ifndef KK_UI_SCREEN_HEIGHT
#define KK_UI_SCREEN_HEIGHT 64
#endif
#if KK_UI_SCREEN_HEIGHT <= 32
#define KK_UI_COMPACT_LAYOUT 1
#else
#define KK_UI_COMPACT_LAYOUT 0
#endif
#ifndef KK_UI_NAV_DEPTH
#define KK_UI_NAV_DEPTH 8U
#endif

#ifndef KK_UI_EVENT_QUEUE_LENGTH
#define KK_UI_EVENT_QUEUE_LENGTH 4U
#endif

/*
 * 按键消抖窗口。
 *
 * 原来是 20ms。仿真(tests/test_ec11_decode.py)量出:电平必须连续
 * 保持 20ms 不变才算一次按下,25ms 才勉强识别 —— 轻点很容易掉进
 * 不认的区间,这就是"按键不灵敏"。
 *
 * 降到 8ms:EC11 触点典型抖动 1~5ms,8ms 仍有余量;同时把需要的最短
 * 按住时间从 25ms 拉到约 10ms,轻点能正常识别。
 *
 * 不要再往上调:这颗 100nF(C9)配内部 40k 上拉的 tau=4ms,上升沿到
 * 95% 要 12ms —— 消抖窗口若超过 ~12ms,反而会把真实的慢边沿当成抖动
 * 丢弃。8ms 与 12ms 之间留了余量,是这两个约束的交点。
 */
#ifndef KK_UI_KEY_DEBOUNCE_MS
#define KK_UI_KEY_DEBOUNCE_MS 8U
#endif

#ifndef KK_UI_KEY_REPEAT_DELAY_MS
#define KK_UI_KEY_REPEAT_DELAY_MS 450U
#endif

#ifndef KK_UI_FRAME_INTERVAL_MS
#define KK_UI_FRAME_INTERVAL_MS 20U
#endif

#ifndef KK_UI_DISPLAY_TIMEOUT_MS
#define KK_UI_DISPLAY_TIMEOUT_MS 250U
#endif

#define KK_UI_REFRESH_BLOCKING 0
#define KK_UI_REFRESH_IT       1
#define KK_UI_REFRESH_DMA      2

#ifndef KK_UI_REFRESH_MODE
#define KK_UI_REFRESH_MODE KK_UI_REFRESH_DMA
#endif

#ifndef KK_UI_ENABLE_HOME
#define KK_UI_ENABLE_HOME 1
#endif
#ifndef KK_UI_ENABLE_MENU
#define KK_UI_ENABLE_MENU 1
#endif
#ifndef KK_UI_ENABLE_INFO
#define KK_UI_ENABLE_INFO 1
#endif
#ifndef KK_UI_ENABLE_CUSTOM
#define KK_UI_ENABLE_CUSTOM 1
#endif
#ifndef KK_UI_ENABLE_INT_EDITOR
#define KK_UI_ENABLE_INT_EDITOR 1
#endif
#ifndef KK_UI_ENABLE_BOOL_EDITOR
#define KK_UI_ENABLE_BOOL_EDITOR 1
#endif
#ifndef KK_UI_ENABLE_CONFIRM
#define KK_UI_ENABLE_CONFIRM 1
#endif
#ifndef KK_UI_ENABLE_MESSAGE
#define KK_UI_ENABLE_MESSAGE 1
#endif
#ifndef KK_UI_ENABLE_TOAST
#define KK_UI_ENABLE_TOAST 1
#endif
#ifndef KK_UI_ENABLE_DRAW_HELPERS
#define KK_UI_ENABLE_DRAW_HELPERS 1
#endif

#ifndef KK_UI_TOAST_DEFAULT_MS
#define KK_UI_TOAST_DEFAULT_MS 1500U
#endif

#if KK_UI_NAV_DEPTH < 1U
#error "KK_UI_NAV_DEPTH must be at least 1"
#endif
#if KK_UI_NAV_DEPTH > 255U
#error "KK_UI_NAV_DEPTH must fit the runtime uint8_t stack count"
#endif
#if KK_UI_EVENT_QUEUE_LENGTH < 1U
#error "KK_UI_EVENT_QUEUE_LENGTH must be at least 1"
#endif
#if KK_UI_EVENT_QUEUE_LENGTH > 255U
#error "KK_UI_EVENT_QUEUE_LENGTH must fit the runtime uint8_t queue count"
#endif
#if KK_UI_FRAME_INTERVAL_MS < 1U
#error "KK_UI_FRAME_INTERVAL_MS must be at least 1"
#endif

#endif
