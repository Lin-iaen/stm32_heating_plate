/**
 * drv_flash.h - 内部 flash 寄存器级驱动(F1,1 KB 页,半字编程)。
 *
 * ===================== 为什么单独一层 =====================
 *
 * 擦除页、解写保护、半字编程、等忙这些动作全是寄存器操作,和"双备份
 * 槽怎么轮换、CRC 怎么校验"是两件完全不同的事。混在一起的后果很具体:
 * App/app_config.c 第一版就是这么写的,结果主机测试完全写不出来 ——
 * 想测"擦除中途掉电"必须伪造 FLASH->SR 的忙位行为,而那是普通内存,
 * 读多少次都不会变,桩只能写成死循环。
 *
 * 拆开之后 App 层只剩纯逻辑(槽头、序号、CRC32、回读校验),测试用
 * CONFIG_HOST_TEST 把本层的三个原语换成内存数组即可。
 *
 * ===================== 调用约定 =====================
 *
 * 所有函数都不设超时之外的副作用:不打印、不复位、不静默重试。
 * 失败就返回 false,由 App 层决定怎么处理。
 */
#ifndef DRV_FLASH_H
#define DRV_FLASH_H

#include <stdbool.h>
#include <stdint.h>

/**
 * 擦除 addr 所在的整页(1 KB)。
 *
 * @param addr 页内任意地址
 * @return true 表示擦除完成且无 PGERR/WRPRTERR
 *
 * 等待忙有超时:flash 真坏了时无限等待会触发 IWDG 复位,表现成
 * "改个设置就重启",极难排查。
 */
bool drv_flash_erase_page(uintptr_t addr);

/**
 * 从 addr 起写入 len 字节。
 *
 * F1 只能按半字(16 位)编程,所以奇数长度末尾补一个 0xFF —— 补 0xFF
 * 而不是 0x00,因为全 0xFF 是"未编程"状态,回读时不会看起来像有数据。
 *
 * @return true 表示全部写入成功
 */
bool drv_flash_write(uintptr_t addr, const uint8_t *data, uint32_t len);

#endif /* DRV_FLASH_H */
