/**
 * drv_bkp.h - 备份域寄存器(BKP/PWR/RCC)与系统复位。
 *
 * ===================== 为什么单独一层 =====================
 *
 * 写一个 BKP 寄存器需要三步:开 PWR 与 BKP 时钟、置 PWR_CR 的 DBP 位
 * 解除写保护、再写 DR。三步缺一不可,少任何一步写进去都静默无效 ——
 * 这个失效模式没有任何报错,只是复位后 bootloader 看不到标志、又把
 * app 跑起来了,表现成"OTA 命令发了但什么都没发生"。
 *
 * 这种"必须按顺序碰三个外设寄存器、失败还静默"的代码正是应该待在
 * 驱动层的:App 层只需要说"请把进 DFU 的请求记下来",不该知道 DBP
 * 是什么。
 *
 * 同样地,NVIC_SystemReset() 需要 SCB 寄存器访问 —— App 层一旦调用它,
 * 就再也不能在 PC 上编译测试了。所以复位也放在这里。
 */
#ifndef DRV_BKP_H
#define DRV_BKP_H

#include <stdint.h>

/**
 * 写 BKP_DR1 然后立即回读确认。
 *
 * 回读是刻意的:写不进去在这里就能发现,而不是等到复位后看到
 * "设备又跑起旧固件"再回头猜。
 *
 * @param magic 要写入的标志值(OTA_MAGIC / OTA_UPDATE_MAGIC)
 */
void drv_bkp_set_flag(uint16_t magic);

/** 读 BKP_DR1。供诊断确认标志确实落盘了。 */
uint16_t drv_bkp_get_flag(void);

/**
 * 请求一次系统复位(不返回)。
 *
 * 用硬件复位而不是直接跳 bootloader:跳转需要手动设置 MSP、VTOR 并
 * 保证所有外设回到复位状态,而这些正是 bootloader 上电时自己会做的
 * 事。走硬件复位最干净。
 */
void drv_system_reset(void);

#endif /* DRV_BKP_H */
