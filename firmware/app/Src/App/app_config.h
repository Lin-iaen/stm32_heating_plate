/**
 * config.h - 掉电保存的用户设置
 *
 * 为什么单独一层:界面偏好(语言、亮度、开机页)是用户会改的东西,
 * 必须掉电不丢;而这类数据又最容易因为"写 flash 时断电"而损坏。
 * 把"怎么存"和"存什么"分开,后续加可调参数(回流曲线、温控系数)
 * 只需要往 config_data_t 里加字段,不用碰存储逻辑。
 */
#ifndef CONFIG_H
#define CONFIG_H

#include <stdint.h>
#include <stdbool.h>

/** 界面语言。 */
typedef enum {
    LANG_ZH = 0,
    LANG_EN = 1
} ui_lang_t;

/** 开机显示哪一页。 */
typedef enum {
    BOOT_PAGE_MAIN = 0,   /**< 主界面(默认) */
    BOOT_PAGE_MENU = 1,   /**< 直接进菜单 */
} boot_page_t;

/**
 * 全部可保存设置。
 *
 * 加字段的注意事项:这个结构体是直接序列化进 flash 的,所以
 *   - 只能在末尾追加,不能删除或重排已有字段(否则旧数据会被错误解读);
 *   - CRC 覆盖整份数据,结构变了 CRC 就对不上,会安全地回退到默认值;
 *   - 字段变化后 CONFIG_VERSION 要加一,让旧数据被明确识别为旧版本。
 */
typedef struct {
    uint32_t   magic;        /**< 结构标识,防止把随机 flash 内容当配置 */
    uint16_t   version;      /**< 结构版本 */
    uint8_t    lang;         /**< ui_lang_t */
    uint8_t    brightness;   /**< OLED 对比度 0..255,0 表示用默认值 */
    uint8_t    boot_page;    /**< boot_page_t */
    uint8_t    reserved[11]; /**< 预留,补到 24 字节对齐 */
} config_data_t;

#define CONFIG_MAGIC   0x4843504CU  /* "HPCL" */
#define CONFIG_VERSION 1U

/**
 * 从 flash 读取设置。
 *
 * 返回 true 表示读到了有效配置;false 表示没有有效配置(首次上电、
 * 数据损坏、或验证失败),此时 out 被填为默认值。调用方不需要区分
 * "首次"和"损坏" —— 两种情况都应该用默认值继续跑。
 */
bool config_load(config_data_t *out);

/** 把设置写入 flash。返回 true 表示写入并回读校验通过。 */
bool config_save(const config_data_t *cfg);

/** 填入默认设置。 */
void config_defaults(config_data_t *cfg);

/** 当前生效的配置(只读)。上电时由 config_load 填充。 */
const config_data_t *config_get(void);

/**
 * 修改并保存设置。
 *
 * 这是界面层唯一需要的入口:传入修改后的副本,内部负责序列化、
 * 双备份轮换、回读校验,并更新全局缓存。返回 false 时全局缓存
 * **不会**改变,界面应该提示保存失败。
 */
bool config_update(const config_data_t *cfg);

#endif /* CONFIG_H */
