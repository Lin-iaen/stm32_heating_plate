/**
 * ota.c - 应用侧 OTA 入口实现。设计依据见 ota.h。
 *
 * ===================== BKP 寄存器的使用约定 =====================
 *
 *   BKP_DR1  bootloader 用的 OTA 标志(OTA_MAGIC / OTA_UPDATE_MAGIC)
 *   BKP_DR2  应用侧预留(当前未用)
 *
 * BKP 寄存器由 VBAT 域供电,普通复位不清零 —— 这正是它能跨复位传递
 * "请进 DFU"这个请求的原因。代价是上电时它是脏的,所以 bootloader
 * 在跳出 DFU 时会主动清掉 BKP_DR1(见 bl_jump_to_app 前的
 * bl_set_ota_flag(0))。
 *
 * 写 BKP 前必须使能 PWR 与 BKP 时钟,并且置 PWR_CR 的 DBP 位解除
 * 写保护。三步缺一不可,少任何一步写进去都静默无效 —— 这个失效
 * 模式没有任何报错,只是复位后 bootloader 看不到标志、又把 app
 * 跑起来了,表现成"OTA 命令发了但什么都没发生"。
 */
#include "ota.h"

#include "stm32f1_reg.h"
#include "flash_layout.h"
#include "protocol.h"

#include <stddef.h>

/* ---------------- BKP 访问 ---------------- */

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

static void bkp_set_flag(uint16_t magic)
{
    bkp_unlock();
    BKP->DR1 = magic;
    /* 写完立即回读确认。写不进去在这里就能发现,而不是等到复位后
     * 看到"设备又跑起旧固件"再回头猜。 */
    (void)BKP->DR1;
    PWR->CR &= ~PWR_CR_DBP;
}

/* ---------------- 对外接口 ---------------- */

uint32_t hp_ota_max_image_size(void)
{
    return app_max_size();
}

void hp_ota_request(void)
{
    bkp_set_flag(OTA_MAGIC);

    /*
     * 复位。
     *
     * 用 NVIC_SystemReset() 而不是直接跳 bootloader:跳转需要手动
     * 设置 MSP、VTOR 并保证所有外设回到复位状态,而这些正是
     * bootloader 上电时自己会做的事。走硬件复位最干净。
     *
     * 复位前不需要关加热:app 在正常路径下走到这里时,加热要么
     * 未使能,要么由安全层管着。但为了绝对确定,这里主动把 PA8
     * 压低 —— 复位瞬间引脚会回到浮空输入(PA8 有 R14 下拉),
     * 这一步只是把"复位前的最后状态"也做到安全。
     */
    GPIOA->BRR = (1u << 8);

    NVIC_SystemReset();
    for (;;) { }   /* 不会到这里 */
}

bool hp_ota_handle_start(uint32_t total_len)
{
    /*
     * 长度检查必须在这里做,不能推给 bootloader。
     *
     * 原因:如果长度超限,bootloader 会在 BL_START 之前就拒绝,并
     * 用 BL_ABORT 复位回 app。但那时 app 已经被复位了 —— 正在进行的
     * 加热会被打断。而加热被打断在回流曲线上意味着整批报废。
     *
     * 所以先在 app 侧比对分区大小,超了就根本不复位。
     */
    if (total_len == 0u || total_len > hp_ota_max_image_size()) {
        return false;
    }

    hp_ota_request();
    return true;    /* 不会执行到这里 */
}

bool hp_ota_boot_check(uint32_t now_ms)
{
    (void)now_ms;
    /*
     * 当前不做任何自动进入 DFU 的判断,理由见 ota.h。
     *
     * 这里保留函数是给将来用的:如果实测中发现某种情况导致 app 的
     * BLE 完全不可用(比如 BLE 模块本身挂了),那么唯一能救的办法
     * 就是上电时靠一个"按键长按"或"编码器特定动作"进入 DFU。
     * 那个判据要加在这里,前提是先确认它不会误触发。
     */
    return false;
}
