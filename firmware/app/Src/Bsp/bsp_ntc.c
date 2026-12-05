/**
 * ntc.c - NTC 三档测量与查表反算。实现说明见 ntc.h。
 *
 * 分成两半:
 *   - ntc_raw_to_temp() 及查表是纯函数,不碰硬件,可在 PC 上单元测试
 *   - ntc_read() 负责换档时序与 ADC 操作
 *
 * 这个分界是有意的:测温数学错了会让整机控制失效,但它是最容易在
 * 没有硬件时验证的部分 —— 所以必须能在主机上跑。
 */
#include "bsp_ntc.h"

#include "stm32f1_reg.h"
#include "platform.h"

/* ================= 查表数据 ================= */

/*
 * 表由 tools/gen_ntc_table.py 生成,单位 0.1 °C,按 ADC code 每
 * NTC_TABLE_STEP 个一项,code 递增的方向对应温度递减(温度越高阻值越小)。
 */
extern const int16_t ntc_table_cold[];
extern const int16_t ntc_table_mid[];
extern const int16_t ntc_table_hot[];

#define NTC_TABLE_STEP 32

typedef struct {
    const int16_t *table;
    uint16_t       count;
    uint16_t       code_lo;    /* 表第一项对应的 ADC code(温度最高端) */
    uint16_t       code_hi;    /* 表最后一项对应的 ADC code(温度最低端) */
    uint16_t       last_span;  /* 末段实际跨度,可能小于 NTC_TABLE_STEP */
    uint32_t       series_ohm;
} table_desc_t;

/* 每档的元数据。table 长度、code 端点与末段跨度都来自 ntc.h 里的生成
 * 常量,与 ntc_table.c 由同一个脚本产出,避免两处手工维护而失配。
 *
 * series_ohm 必须与 tools/gen_ntc_table.py 的 RANGES 保持一致(实际装配值
 * 100k/10k/1k)。它只用于诊断显示,不影响温度换算 —— 换算走的是查表数据,
 * 表本身由生成脚本按同一组阻值算出。但两者不一致仍然要修:诊断打印出
 * 一个与实际电路不符的阻值,会把排查引向错误方向。 */
static const table_desc_t k_tables[NTC_RANGE_COUNT] = {
    { ntc_table_cold, NTC_TABLE_COLD_COUNT, NTC_TABLE_COLD_CODE_LO,
      NTC_TABLE_COLD_CODE_HI, NTC_TABLE_COLD_LAST_SPAN, 111000u },
    { ntc_table_mid,  NTC_TABLE_MID_COUNT,  NTC_TABLE_MID_CODE_LO,
      NTC_TABLE_MID_CODE_HI,  NTC_TABLE_MID_LAST_SPAN,   11000u },
    { ntc_table_hot,  NTC_TABLE_HOT_COUNT,  NTC_TABLE_HOT_CODE_LO,
      NTC_TABLE_HOT_CODE_HI,  NTC_TABLE_HOT_LAST_SPAN,    1000u },
};

/* ================= 故障判据 ================= */

/*
 * 开路与短路的 code 阈值。
 *
 * 开路时 ADC 节点被 R9(1K) 拉到 3V3,读数顶到 4095;实测会落在
 * 4090 以上。短路时节点被拉到地,读数接近 0。
 *
 * 这两条判据对三档都成立,因为无论哪档,串联电阻与 NTC 构成的都是
 * 同一条分压链 —— 断开任何一处,节点都趋向电源轨。
 */
#define NTC_OPEN_CODE   4090u
#define NTC_SHORT_CODE  10u

/* ================= 纯数学部分 ================= */

uint32_t ntc_series_ohm(ntc_range_t range)
{
    if (range >= NTC_RANGE_COUNT) return 0u;
    return k_tables[range].series_ohm;
}

void ntc_table_range(ntc_range_t range, uint16_t *code_lo, uint16_t *code_hi)
{
    if (range >= NTC_RANGE_COUNT) {
        *code_lo = 0u;
        *code_hi = 0u;
        return;
    }
    *code_lo = k_tables[range].code_lo;
    *code_hi = k_tables[range].code_hi;
}

ntc_status_t ntc_raw_to_temp(ntc_range_t range, uint16_t raw, int16_t *out_dc)
{
    const table_desc_t *d;
    uint16_t idx, frac, code_span;
    int32_t lo_dc, hi_dc, result;

    if (range >= NTC_RANGE_COUNT || out_dc == 0) {
        return NTC_ERR_OUT_OF_TABLE;
    }
    d = &k_tables[range];

    /* 先判故障:开路/短路的读数落在所有表的范围之外,但显式判断给出的
     * 错误码比 OUT_OF_TABLE 更能说明问题,现场排查时不用猜。 */
    if (raw >= NTC_OPEN_CODE)  return NTC_ERR_OPEN;
    if (raw <= NTC_SHORT_CODE) return NTC_ERR_SHORT;

    /* 表是按 code 升序排列的,而温度随之递减。落在表外即无法换算。 */
    if (raw < d->code_lo || raw > d->code_hi) {
        return NTC_ERR_OUT_OF_TABLE;
    }

    /* 定位到 [idx, idx+1] 区间。code_lo 对应 table[0]。 */
    idx       = (uint16_t)((raw - d->code_lo) / NTC_TABLE_STEP);
    code_span = NTC_TABLE_STEP;

    /*
     * 末段:最后两项之间的跨度可能不足一个完整步长(生成脚本给出确切值)。
     *
     * 判据是 idx == count-2,即"最后那个区间",不是 idx >= count-1。
     * 这两个条件不等价,而用错的那个更隐蔽:落在末区间内的读数
     * (比如 COLD 档 code 3711..3736)会被当成满步长插值,分母偏大,
     * 表尾温度被系统性算低。测试实测 HOT 档尾端偏差 0.405°C。
     */
    if (idx >= (uint16_t)(d->count - 2u)) {
        idx       = (uint16_t)(d->count - 2u);
        code_span = d->last_span;
        if (code_span == 0u) code_span = 1u;
    }

    lo_dc = d->table[idx];
    hi_dc = d->table[idx + 1u];
    frac  = (uint16_t)(raw - (d->code_lo + idx * NTC_TABLE_STEP));

    /*
     * 线性插值,四舍五入到 0.1 °C。
     *
     * 舍入必须对称处理正负:温度随 code 增大而下降,所以 (hi_dc - lo_dc)
     * 恒为负。C 的整数除法向零截断,直接写 (+span/2)/span 会让负数
     * 的误差偏向一侧,产生约 0.1 °C 的系统性偏差 —— 在整个 COLD 档
     * 表现为恒定的 -0.15~-0.18 °C(用真实代码逐 code 扫出来的,
     * 不是纸上推算)。所以先把半除数按符号加到分子上,再除。
     */
    {
        int32_t num = (hi_dc - lo_dc) * (int32_t)frac;
        if (num >= 0) num += (int32_t)(code_span / 2u);
        else          num -= (int32_t)(code_span / 2u);
        result = lo_dc + num / (int32_t)code_span;
    }

    *out_dc = (int16_t)result;
    return NTC_OK;
}

/* ================= 硬件部分 ================= */

/*
 * PA5 -> Q1 栅极(P-MOS),PA6 -> Q2 栅极。
 * 低电平 = 导通 = 短路它并联的那段电阻。
 *
 * 对应关系(见 bsp_ntc.h 的拓扑图):
 *   Q1 短路 R5 100K   Q2 短路 R6 10K
 *
 *   COLD: Q1 关、Q2 关   串联 100K+10K+1K = 111K
 *   MID : Q1 开、Q2 关   串联     10K+1K =  11K
 *   HOT : Q2 开          串联          1K =   1K  (Q1 开或关都不影响)
 *
 * 默认(引脚浮空、10K 上拉)是 COLD,安全侧。
 */
#define NTC_Q1_PIN 5u   /* PA5 */
#define NTC_Q2_PIN 6u   /* PA6 */
#define NTC_ADC_CH 4u   /* PA4 = ADC1_IN4 */

/* 换档后等待稳定。5τ,τ = 100nF × 100kΩ ≈ 10ms。 */
#define NTC_SETTLE_MS 55u

/* 每档取几次求平均。8 次在 12bit 下把噪声压到约 1/3 LSB。 */
#define NTC_OVERSAMPLE 8u

static ntc_range_t s_range = NTC_RANGE_COLD;
static uint8_t     s_initialized = 0u;

static void ntc_gpio_init(void)
{
    RCC->APB2ENR |= RCC_APB2ENR_IOPAEN | RCC_APB2ENR_ADC1EN;

    /* PA4 模拟输入:CNF=00 MODE=00 */
    uint32_t crl = GPIOA->CRL;
    crl &= ~(0xFu << (NTC_ADC_CH * 4u));
    GPIOA->CRL = crl;

    /* PA5/PA6 推挽输出 2MHz,初始输出高 = P-MOS 关断 = COLD 档 */
    crl = GPIOA->CRL;
    crl &= ~((0xFu << (NTC_Q1_PIN * 4u)) | (0xFu << (NTC_Q2_PIN * 4u)));
    crl |=  ((0x2u << (NTC_Q1_PIN * 4u)) | (0x2u << (NTC_Q2_PIN * 4u)));
    GPIOA->CRL = crl;
    GPIOA->BSRR = (1u << NTC_Q1_PIN) | (1u << NTC_Q2_PIN);

    /* ADC1:独立转换、软件触发、单通道。
     * 采样时间取 239.5 周期 —— NTC 分压的源阻抗最高约 100kΩ,
     * 按 RM0008 的要求,源阻抗 > 10kΩ 时必须用最长采样时间,
     * 否则采样电容充不满,读数系统性偏低。 */
    ADC1->CR1 = 0;
    ADC1->CR2 = 0;
    ADC1->SMPR2 = (7u << (NTC_ADC_CH * 3u));   /* 111 = 239.5 cycles */
    ADC1->SQR1 = 0;                             /* 序列长度 1 */
    ADC1->SQR3 = NTC_ADC_CH;                    /* 第 1 个转换 = ch4 */

    ADC1->CR2 |= ADC_CR2_ADON;
    delay_ms(1u);                               /* 上电稳定 tSTAB ≥ 1us,留余量 */

    /* 自校准。不做校准偏移可达数十 LSB,而 250°C 处整档跨度才 1000 LSB。
     * 注意校准必须在 ADON 之后、第一次转换之前做。 */
    ADC1->CR2 |= ADC_CR2_RSTCAL;
    {
        uint32_t guard = 100000u;
        while ((ADC1->CR2 & ADC_CR2_RSTCAL) && --guard) { }
    }
    ADC1->CR2 |= ADC_CR2_CAL;
    {
        uint32_t guard = 100000u;
        while ((ADC1->CR2 & ADC_CR2_CAL) && --guard) { }
    }
}

static void ntc_select(ntc_range_t range)
{
    uint32_t on  = 0u;
    uint32_t off = 0u;

    switch (range) {
    case NTC_RANGE_COLD:
        off = (1u << NTC_Q1_PIN) | (1u << NTC_Q2_PIN);   /* 都关 */
        break;
    case NTC_RANGE_MID:
        on  = (1u << NTC_Q1_PIN);                        /* Q1 开 */
        off = (1u << NTC_Q2_PIN);
        break;
    case NTC_RANGE_HOT:
    default:
        on  = (1u << NTC_Q2_PIN);                        /* Q2 开 */
        off = (1u << NTC_Q1_PIN);
        break;
    }

    /* 先断开再接通没有任何意义(P-MOS 两个都关就是最大电阻),
     * 直接按目标状态写,然后等稳定。 */
    if (on)  GPIOA->BRR  = on;
    if (off) GPIOA->BSRR = off;

    if (range != s_range) {
        /* 换档后必须等电容重新充到稳态。见 ntc.h 的推导。 */
        delay_ms(NTC_SETTLE_MS);
        s_range = range;
    }
}

/*
 * 单次 ADC 转换。
 *
 * ============ 用 ADON 触发,不用 SWSTART ============
 *
 * 这块板子上的 MCU **SWSTART 不触发转换**:写 CR2 的 bit22 后,
 * SR 恒为 0,EOC 永不置位,DR 一直停在旧值。而重写 ADON(bit0)
 * 每写一次就完成一次转换 —— 实测连写 6 次,6 次都拿到 EOC=1 和
 * 新的 DR(2021/2022,COLD 档室温的合理值)。
 *
 * 判据是同一块板、同一个会话内的直接对照:
 *   SWSTART  -> SR=0x00, DR 冻结
 *   ADON 重写 -> SR=0x12(EOC|STRT), DR 每次更新
 *
 * 这解释了一个坑了很久的现象:温度一直报"测温断",而分压电阻、NTC、
 * MOS 换档实测全部正常。之前一度怀疑 ADC 时钟(36MHz 超规格)和
 * 校准,都不是根因 —— 修了时钟、去掉校准之后依然读不出,直到发现
 * 真正的原因是触发方式。
 *
 * 为什么要连续重写 ADON 而不是只写一次:ADON 保持为 1 时再写 1,
 * 硬件仍会启动一次新的转换,这是 F1 上"写 ADON 启动转换"的行为。
 *
 * ============ 超时返回满量程 ============
 *
 * 等待 EOC 的 guard 是有界的,超时后**不能**返回 ADC_DR 里的值 ——
 * 那是上一次转换遗留的旧数据,拿它当读数会把"ADC 没在工作"伪装成
 * 一个看起来合法的数值(正是上面那个"读数恒为 65"的来源)。
 *
 * 所以超时一律返回满量程:它会被 ntc_raw_to_temp() 判成
 * NTC_ERR_OPEN,即"读不到温度"。这比显示一个假的温度诚实得多。
 */
static uint16_t ntc_adc_once(void)
{
    uint32_t guard = 100000u;

    /* 重写 ADON 触发一次转换(ADON 已为 1,再写 1 即启动)。
     * 保留读-改-写形式,避免清掉 CAL/其它位。 */
    ADC1->CR2 |= ADC_CR2_ADON;
    while (!(ADC1->SR & ADC_SR_EOC) && --guard) { }

    if (guard == 0u) {
        return 0x0FFFu;   /* 超时:按开路处理,绝不返回陈旧值 */
    }
    return (uint16_t)(ADC1->DR & 0x0FFFu);   /* 读 DR 同时清 EOC */
}

static uint16_t ntc_adc_avg(void)
{
    uint32_t sum = 0u;
    uint8_t  i;

    for (i = 0u; i < NTC_OVERSAMPLE; ++i) {
        sum += ntc_adc_once();
    }
    /* 四舍五入而非截断:8 次求平均时截断会引入 -0.5 LSB 的系统偏移。 */
    return (uint16_t)((sum + NTC_OVERSAMPLE / 2u) / NTC_OVERSAMPLE);
}

void ntc_reset(void)
{
    s_initialized = 0u;
    s_range = NTC_RANGE_COLD;
}

ntc_sample_t ntc_read(void)
{
    ntc_sample_t s;
    int16_t      temp_dc = 0;
    ntc_range_t  try_range;
    uint8_t      attempt;

    if (!s_initialized) {
        ntc_gpio_init();
        s_initialized = 1u;
        s_range = NTC_RANGE_COLD;
    }

    /*
     * 选档策略:从上次的档位开始试,读数落在表外就换相邻档。
     *
     * 为什么不在"读数超阈值"时立刻切:每次切换要等 55 ms,而且切换瞬间
     * 读数不可信。用"先试当前档,不行再换一档"的两步策略,稳态下每次
     * 只有一次转换,只在真正跨越区间时才付出切换代价。
     *
     * 最多试两档:第三档一定重叠,试三次说明传感器坏了,直接报故障,
     * 不要让 55ms 的等待在故障时叠加成 110ms 的关断延迟。
     */
    try_range = s_range;
    for (attempt = 0u; attempt < 2u; ++attempt) {
        ntc_select(try_range);
        s.raw  = ntc_adc_avg();
        s.range = try_range;
        s.status = ntc_raw_to_temp(try_range, s.raw, &temp_dc);

        if (s.status == NTC_OK) {
            s.temp_dc = temp_dc;
            return s;
        }

        /* 开路/短路是硬故障,换档也救不回来,立即上报。 */
        if (s.status == NTC_ERR_OPEN || s.status == NTC_ERR_SHORT) {
            s.temp_dc = 0;
            return s;
        }

        /* OUT_OF_TABLE:读数偏热就往热档走,偏冷就往冷档走。 */
        if (try_range != NTC_RANGE_HOT && s.raw < k_tables[try_range].code_lo) {
            try_range = (ntc_range_t)(try_range + 1);
        } else if (try_range != NTC_RANGE_COLD &&
                   s.raw > k_tables[try_range].code_hi) {
            try_range = (ntc_range_t)(try_range - 1);
        } else {
            break;   /* 已在端点档,确实落在表外 */
        }
    }

    /* 两档都失败:保持故障态,温度值置 0 并让上层看到 status。 */
    s.temp_dc = 0;
    return s;
}
