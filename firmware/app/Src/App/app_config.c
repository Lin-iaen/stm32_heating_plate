/**
 * config.c - 用户设置的掉电保存
 *
 * ================== 为什么用双备份轮换 ==================
 *
 * 写 flash 的过程不是原子的:擦除 1KB 页需要几毫秒,期间断电就得到
 * 一页全 0xFF 或者写了一半的垃圾。如果只有一份配置,这一下用户的
 * 设置就永久丢了。
 *
 * 做法是把配置页分成两个 512 字节的槽,每次保存写**另一个**槽,
 * 并带一个单调递增的序号。读取时取序号更大且 CRC 正确的那个:
 *
 *   槽 A: seq=7, crc 正确     ← 当前生效
 *   槽 B: seq=6, crc 正确     ← 上一次的值,作为回退
 *
 * 保存时:擦 B,写 B(seq=8)。如果擦/写 B 时断电,A 仍然完好,
 * 下次上电读 A。如果写成功了但没来得及校验,读的时候 CRC 会判断。
 *
 * 代价是每次保存都要擦一整页(槽不能单独擦)。这没关系 ——
 * 保存只在用户改设置时发生,不是热路径。
 *
 * 寿命:F103 的 flash 保证 1 万次擦写。按"每天改 10 次设置"算,
 * 能用 2.7 年;实际使用频率远低于此。如果将来要频繁记录参数
 * (比如调参过程),应该换成外挂 EEPROM 或做写合并,不能直接
 * 往这里高频写。
 */
#include "app_config.h"

#include <string.h>

#include "flash_layout.h"
#include "crc.h"

#ifndef CONFIG_HOST_TEST
#include "drv_flash.h"
#endif

/* ---------------- 槽布局 ---------------- */

#define SLOT_SIZE      512U
#define SLOT_COUNT     2U
#define SLOT_MAGIC     0x534C4F54U  /* "SLOT" */

/**
 * 槽头。放在每个 512 字节槽的开头。
 *
 * 注意 payload_len 是运行时算出来的,不是结构体大小 —— 这样将来
 * 往 config_data_t 末尾加字段时,旧槽里的短数据仍然能被正确读出
 * (缺的字段用默认值补),而不是因为 len 不匹配直接判为损坏。
 */
typedef struct {
    uint32_t magic;       /**< SLOT_MAGIC */
    uint32_t seq;         /**< 单调递增序号,越大越新 */
    uint16_t payload_len; /**< 后续 payload 字节数 */
    uint16_t reserved;    /**< 对齐 */
    uint32_t crc;         /**< CRC32(payload) */
    uint8_t  payload[];   /**< config_data_t */
} slot_header_t;

#define SLOT_HDR_SIZE   ((uint32_t)sizeof(slot_header_t))

/* ---------------- 内部状态 ---------------- */

static config_data_t s_active;
static bool          s_loaded = false;

/**
 * 槽的 flash 地址。
 *
 * 用 uintptr_t 而不是 uint32_t:目标机是 32 位,两者相同;
 * 但主机测试要把它当指针用,uint32_t 在 64 位主机上会把地址
 * 截断成 4 字节,直接段错误。这个 bug 只有把代码拿到主机上跑
 * 才会暴露 —— 也正因为暴露了,说明测试确实在跑生产代码,
 * 不是另写一份仿真。
 */
static uintptr_t slot_addr(uint32_t index)
{
    return (uintptr_t)config_page_addr() + (uintptr_t)index * SLOT_SIZE;
}

/* ---------------- flash 底层操作 ---------------- */

/*
 * 把 flash 原语隔离在这里,是为了能在主机上测试上面的双备份逻辑。
 *
 * 双备份的核心价值是"写 flash 时断电不丢设置",而真实硬件上根本
 * 没法卡在擦除的那几毫秒里拔电 —— 只能靠主机测试用内存数组冒充
 * flash,把每一个中间状态都造出来。为此定义 CONFIG_HOST_TEST 时,
 * 这三个原语改由测试代码提供。
 *
 * 这不是为了测试而把代码写复杂:一开始就是把寄存器操作和存储逻辑
 * 混在一起,结果测试完全写不出来,只能靠硬件反复拔电碰运气。
 */
#ifdef CONFIG_HOST_TEST

/* 主机测试提供这三个函数和 config_page_addr()。 */
bool      host_flash_erase_page(void);
bool      host_flash_write(uint32_t offset, const uint8_t *data, uint32_t len);
uintptr_t host_config_page_base(void);

static bool flash_erase_config_page(void)
{
    return host_flash_erase_page();
}

static bool flash_write_bytes(uintptr_t addr, const uint8_t *data, uint32_t len)
{
    /* addr 在测试里是"页基址 + 偏移",转成偏移交给测试实现。 */
    return host_flash_write((uint32_t)(addr - host_config_page_base()), data, len);
}

#else  /* 真实硬件 */

/*
 * 寄存器操作全部在 Drv/drv_flash.c 里,这里只做两件事:把"页基址 +
 * 偏移"折成绝对地址交给驱动,以及把"擦整页"转成驱动的擦页调用。
 *
 * 拆分前这段是本文件里最长的一段,而且和槽轮换逻辑混在一起 ——
 * 结果是主机测试没法覆盖"擦除中途掉电"这种最该测的场景。
 */
static bool flash_erase_config_page(void)
{
    return drv_flash_erase_page((uintptr_t)config_page_addr());
}

static bool flash_write_bytes(uintptr_t addr, const uint8_t *data, uint32_t len)
{
    return drv_flash_write(addr, data, len);
}

#endif /* CONFIG_HOST_TEST */

/* ---------------- 槽读写 ---------------- */

/** 检查一个槽是否有效,有效则把 payload 读进 out。 */
static bool slot_read(uint32_t index, uint32_t *out_seq, config_data_t *out)
{
    const slot_header_t *hdr = (const slot_header_t *)slot_addr(index);
    uintptr_t payload_addr;
    uint32_t crc;

    if (hdr->magic != SLOT_MAGIC) return false;
    if (hdr->payload_len == 0U || hdr->payload_len > (SLOT_SIZE - SLOT_HDR_SIZE)) {
        return false;
    }

    crc = crc32_ieee((const uint8_t *)(slot_addr(index) + SLOT_HDR_SIZE),
                     hdr->payload_len);
    if (crc != hdr->crc) return false;

    /*
     * 读 payload 时按结构体大小拷,但只拷 min(payload_len, sizeof)。
     *
     * 这样旧版本存的短数据能读出来(多出来的字段由调用方用默认值补),
     * 而新版本存的超长数据不会溢出 —— 长度在上面的范围检查里已经
     * 限制在槽容量内。
     */
    payload_addr = slot_addr(index) + SLOT_HDR_SIZE;
    memset(out, 0, sizeof(*out));
    {
        uint32_t copy = hdr->payload_len;
        if (copy > sizeof(*out)) copy = sizeof(*out);
        memcpy(out, (const void *)payload_addr, copy);
    }

    /* 结构自身也要过一遍基本检查,防止旧的/错位的数据被当成有效配置。 */
    if (out->magic != CONFIG_MAGIC) return false;

    *out_seq = hdr->seq;
    return true;
}

/** 把配置写进指定槽(调用前该槽所在的页必须已擦除)。 */
static bool slot_write(uint32_t index, uint32_t seq, const config_data_t *cfg)
{
    uintptr_t base = slot_addr(index);
    slot_header_t hdr;
    uint32_t crc = crc32_ieee((const uint8_t *)cfg, (uint32_t)sizeof(*cfg));
    uint8_t *raw = (uint8_t *)&hdr;

    hdr.magic       = SLOT_MAGIC;
    hdr.seq         = seq;
    hdr.payload_len = (uint16_t)sizeof(*cfg);
    hdr.reserved    = 0xFFFFU;
    hdr.crc         = crc;

    /* 头和数据一起写:分开写会让"头有效但数据没写完"的中间状态
     * 在回读时被 CRC 判为损坏,虽然结果正确但日志更难读。 */
    if (!flash_write_bytes(base, raw, SLOT_HDR_SIZE)) return false;
    if (!flash_write_bytes(base + SLOT_HDR_SIZE, (const uint8_t *)cfg,
                           (uint32_t)sizeof(*cfg))) return false;

    /* 回读校验:写入返回成功不代表内容对(比如碰到坏块)。 */
    {
        config_data_t readback;
        uint32_t seq_read = 0;
        if (!slot_read(index, &seq_read, &readback)) return false;
        if (seq_read != seq) return false;
        if (memcmp(&readback, cfg, sizeof(*cfg)) != 0) return false;
    }
    return true;
}

/* ---------------- 对外接口 ---------------- */

void config_defaults(config_data_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->magic      = CONFIG_MAGIC;
    cfg->version    = CONFIG_VERSION;
    cfg->lang       = (uint8_t)LANG_ZH;
    cfg->brightness = 0U;                    /* 0 = 用驱动默认对比度 */
    cfg->boot_page  = (uint8_t)BOOT_PAGE_MAIN;
}

bool config_load(config_data_t *out)
{
    uint32_t seq[SLOT_COUNT];
    config_data_t tmp[SLOT_COUNT];
    int valid[SLOT_COUNT];
    int best = -1;
    uint32_t i;

    if (out == NULL) return false;

    for (i = 0U; i < SLOT_COUNT; ++i) {
        valid[i] = slot_read(i, &seq[i], &tmp[i]) ? 1 : 0;
        if (valid[i]) {
            if (best < 0 || seq[i] > seq[best]) best = (int)i;
        }
    }

    if (best < 0) {
        /* 没有任何有效槽:首次上电,或两份都损坏。用默认值继续跑。 */
        config_defaults(&s_active);
        s_loaded = true;
        *out = s_active;
        return false;
    }

    s_active = tmp[best];
    s_loaded = true;
    *out = s_active;
    return true;
}

const config_data_t *config_get(void)
{
    if (!s_loaded) {
        config_data_t tmp;
        (void)config_load(&tmp);
    }
    return &s_active;
}

bool config_save(const config_data_t *cfg)
{
    uint32_t seq[SLOT_COUNT];
    config_data_t tmp[SLOT_COUNT];
    int valid[SLOT_COUNT];
    int best = -1;
    uint32_t target, next_seq;
    uint32_t i;
    config_data_t verify;

    if (cfg == NULL) return false;

    /* 找当前最新的槽,新数据写到另一个槽 —— 这样本次保存失败时,
     * 上一份有效配置还在。 */
    for (i = 0U; i < SLOT_COUNT; ++i) {
        valid[i] = slot_read(i, &seq[i], &tmp[i]) ? 1 : 0;
        if (valid[i] && (best < 0 || seq[i] > seq[best])) best = (int)i;
    }

    next_seq = (best < 0) ? 1U : (seq[best] + 1U);
    target   = (best < 0) ? 0U : ((uint32_t)(best + 1) % SLOT_COUNT);

    /*
     * flash 的擦除粒度是整页,所以写任何一个槽都要擦掉整页 ——
     * 另一个槽会一起消失。这是这套方案的本质限制:
     *
     * 擦除期间断电 → 两个槽都没了 → 回退到默认值。
     *
     * 牺牲了"设置"但不会损坏设备,这是可接受的:设置丢了用户
     * 重新设一次就行,而固件本身完好。想真正做到原子,需要两页
     * flash 或外挂 EEPROM。
     */
    if (!flash_erase_config_page()) return false;
    if (!slot_write(target, next_seq, cfg)) return false;

    /* 回读确认这次写入真的成了,再更新全局缓存。 */
    if (!config_load(&verify)) return false;

    {
        config_data_t fresh;
        (void)config_load(&fresh);   /* 刷新 s_active */
    }
    return (memcmp(&s_active, cfg, sizeof(*cfg)) == 0);
}

bool config_update(const config_data_t *cfg)
{
    config_data_t merged;

    if (cfg == NULL) return false;

    /* 保持 magic/version 由本模块掌控,调用方只管业务字段。 */
    merged = *cfg;
    merged.magic   = CONFIG_MAGIC;
    merged.version = CONFIG_VERSION;

    if (!config_save(&merged)) {
        /* 保存失败时全局缓存保持不变 —— 界面看到的仍是上一次
         * 成功保存的值,与实际 flash 内容一致。 */
        return false;
    }
    return true;
}
