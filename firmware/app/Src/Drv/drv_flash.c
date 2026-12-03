/**
 * drv_flash.c - 内部 flash 寄存器级驱动。设计依据见 drv_flash.h。
 *
 * 本文件是全项目**唯一**允许触碰 FLASH 寄存器的地方。
 */
#include "drv_flash.h"

#include "stm32f1_reg.h"

/* ---------------- 写保护 ---------------- */

static void flash_unlock(void)
{
    if (FLASH->CR & FLASH_CR_LOCK) {
        FLASH->KEYR = 0x45670123U;
        FLASH->KEYR = 0xCDEF89ABU;
    }
}

static void flash_lock(void)
{
    FLASH->CR |= FLASH_CR_LOCK;
}

/**
 * 等待 flash 操作完成。
 *
 * 必须有超时:如果 flash 真的坏了(擦写失败),无限等待会让 IWDG
 * 复位,表现成"改个设置就重启",极难排查。超时返回错误更诚实。
 *
 * 72000 次循环在 72MHz 下约 1ms,flash 单次操作远快于此。
 */
static bool flash_wait_ready(void)
{
    uint32_t guard = 72000U;
    while (FLASH->SR & FLASH_SR_BSY) {
        if (--guard == 0U) return false;
    }
    return (FLASH->SR & (FLASH_SR_PGERR | FLASH_SR_WRPRTERR)) == 0U;
}

/* ---------------- 对外接口 ---------------- */

bool drv_flash_erase_page(uintptr_t addr)
{
    bool ok;

    flash_unlock();
    FLASH->CR |= FLASH_CR_PER;
    FLASH->AR  = (uint32_t)addr;
    FLASH->CR |= FLASH_CR_STRT;
    ok = flash_wait_ready();
    FLASH->CR &= ~FLASH_CR_PER;
    flash_lock();
    return ok;
}

/** 按半字(16 位)写入。F1 的 flash 只能半字编程。 */
static bool flash_program_halfword(uintptr_t addr, uint16_t value)
{
    bool ok;

    flash_unlock();
    FLASH->CR |= FLASH_CR_PG;
    *(volatile uint16_t *)addr = value;
    ok = flash_wait_ready();
    FLASH->CR &= ~FLASH_CR_PG;
    flash_lock();
    return ok;
}

bool drv_flash_write(uintptr_t addr, const uint8_t *data, uint32_t len)
{
    uint32_t i;

    for (i = 0; i + 1U < len; i += 2U) {
        uint16_t hw = (uint16_t)data[i] | ((uint16_t)data[i + 1U] << 8);
        if (!flash_program_halfword(addr + i, hw)) return false;
    }
    if (i < len) {
        uint16_t hw = (uint16_t)data[i] | 0xFF00U;
        if (!flash_program_halfword(addr + i, hw)) return false;
    }
    return true;
}
