/**
 * ota.h - 应用侧 OTA 入口。
 *
 * ===================== 为什么必须有这个模块 =====================
 *
 * bootloader 的防变砖设计是很周密的(见 firmware/bootloader/Src/main.c):
 *
 *   - 烧写前先置 OTA_UPDATE_MAGIC,再擦除 app 区 → 断电不会变成半截镜像
 *   - BL_JUMP 要求 CRC32 校验通过才允许跳转
 *   - app 区无效时 bootloader 停在 DFU,不会跳进空白区硬故障
 *   - 中断的 OTA 可以通过重新 OTA 恢复,不需要 SWD
 *
 * 但这些保护有一个共同前提:**能进到 bootloader**。而 bootloader 的
 * 上电逻辑是 "app 有效就直接跳 app",只有两种情况才停 DFU:
 *
 *   1. BKP_DR1 == OTA_MAGIC / OTA_UPDATE_MAGIC
 *   2. app 区无效
 *
 * 也就是说,一旦 app 有效且在跑,**唯一的入口就是 app 自己主动置
 * BKP_DR1 然后复位**。这是 OTA 链路的最后一环,必须由 app 提供。
 *
 * 本项目第一版漏了这一环,结果:固件能跑但不响应 BLE,于是既不能
 * OTA(要 app 配合)、又进不了 DFU(bootloader 直接跳 app),只能接
 * SWD 才救回来。防变砖设计没错,是"进 DFU 的钥匙"没交给 app。
 *
 * ===================== 两种触发方式 =====================
 *
 *   1. BLE 收到 APP_OTA_START(0x13) → 置 magic → 复位
 *   2. 上电时检测某个条件(见下面 hp_ota_request_on_boot 的说明)
 *
 * 第一种是正常路径,由 fwb ota 自动发起。第二种是兜底:如果 app 的
 * BLE 通道本身坏了,还能靠重启时的一个时间窗口进去。
 */
#ifndef OTA_H
#define OTA_H

#include <stdbool.h>
#include <stdint.h>

/**
 * 置 OTA 标志并复位,进入 bootloader 的 DFU 模式。
 *
 * 本函数不返回(成功时直接 NVIC_SystemReset)。
 */
void hp_ota_request(void);

/**
 * 上电时的兜底入口。
 *
 * 在 main 里尽早调用。若满足以下任一条件就立即进 DFU:
 *
 *   - BKP_DR2 里存在"上次请求 OTA 但没成功"的标记
 *   - app 启动后若干毫秒内收到 OTA 请求(由 BLE 侧置位)
 *
 * 当前实现只做第一件事,而且默认关闭(BKP_DR2 预留)。
 *
 * 为什么默认关闭:自动进 DFU 是一个"降低可用性换可恢复性"的权衡。
 * 如果兜底条件误触发,设备每次上电都停在 DFU,用户看到的是"设备坏了"。
 * 所以这里只在明确诊断需要时启用,且 README 里写清楚如何触发。
 *
 * @param now_ms  当前时刻
 * @return true 表示已进入 DFU(不会再返回)
 */
bool hp_ota_boot_check(uint32_t now_ms);

/**
 * 处理一次 OTA 请求。由 BLE 命令分发调用(收到 APP_OTA_START 时)。
 *
 * 与 hp_ota_request 的区别:这个函数先检查总长度是否超出分区,
 * 超出就拒绝并返回 false,让当前 app 继续跑 —— 而不是先复位
 * 再让 bootloader 报错。这样一次错误的 OTA 请求不会中断加热过程。
 *
 * @param total_len  主机声明的新固件长度
 * @return true 表示已开始复位流程(不返回);false 表示拒绝
 */
bool hp_ota_handle_start(uint32_t total_len);

/** 当前 app 分区可用空间,供主机查询。 */
uint32_t hp_ota_max_image_size(void);

#endif /* OTA_H */
