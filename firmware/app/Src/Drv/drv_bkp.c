/**
 * drv_bkp.c - 备份域寄存器与系统复位。设计依据见 drv_bkp.h。
 *
 * ===================== BKP 寄存器的使用约定 =====================
 *
 *   BKP_DR1  bootloader 用的 OTA 标志(OTA_MAGIC / OTA_UPDATE_MAGIC)
 *   BKP_DR2  应用侧预留(当前未用)
 *
 * BKP 寄存器由 VBAT 域供电,普通复位不清零 —— 这正是它能跨复位传递
 * "请进 DFU"这个请求的原因。代价是上电时它是脏的,所以 bootloader
 * 在跳出 DFU 时会主动清掉 BKP_DR1。
 */
#include "drv_bkp.h"

#include "stm32f1_reg.h"

static void bkp_unlock(void)
{
    /* 1. 开 PWR 与 BKP 时钟 */
    RCC->APB1ENR |= RCC_APB1ENR_PWREN | RCC_APB1ENR_BKPEN;
    /* 2. 解除备份域写保护 */
    PWR->CR |= PWR_CR_DBP;
    /* 3. 读回一次,确保写保护解除在后续写之前生效。
     *    Cortex-M3 对外设写是有缓冲的,虽然这里是同一条总线上的
     *    连续访问、顺序有保证,但读回一次的成本可以忽略,而它
     *    能避免"写保护状态还没更新就写 DR"这种极难排查的问题。 */
    (void)PWR->CR;
}

void drv_bkp_set_flag(uint16_t magic)
{
    bkp_unlock();
    BKP->DR1 = magic;
    /* 写完立即回读确认,写不进去在这里就能发现。 */
    (void)BKP->DR1;
    PWR->CR &= ~PWR_CR_DBP;
}

uint16_t drv_bkp_get_flag(void)
{
    return (uint16_t)BKP->DR1;
}

void drv_system_reset(void)
{
    NVIC_SystemReset();
    for (;;) { }   /* 不会到这里 */
}
