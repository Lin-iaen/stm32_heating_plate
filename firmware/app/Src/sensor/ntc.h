/**
 * ntc.h - NTC 温度测量:三档切换 + 查表反算 + 断线检测。
 *
 * ============================ 硬件拓扑 ============================
 *
 *   3V3 —R5 91K— NODEA —R6 9.1K— NODE —R9 1K— NTC_ADC(PA4) — NTC — GND
 *          └Q1┘            └Q2┘
 *
 * Q1(PA5)、Q2(PA6) 是 P-MOS,栅极低电平导通,导通即短路它并联的那段电阻。
 * 栅极有 10K 上拉到 3V3,所以复位后(引脚浮空)两只 MOS 都关断,
 * 串联电阻最大 = 冷端档 = 安全侧(高温读数不会误报成低温)。
 *
 *   量程      串联电阻     适用区间      250°C 处灵敏度
 *   COLD     101.1 kΩ     -20 ~ 70°C     0.2 LSB/°C
 *   MID       10.1 kΩ      35 ~ 135°C    1.8 LSB/°C
 *   HOT        1.0 kΩ     105 ~ 310°C   11.1 LSB/°C
 *
 * ============================ 换档稳定时间 ============================
 *
 * C8 = 100nF 挂在 ADC 节点,冷端档戴维南电阻约 100 kΩ,所以 τ ≈ 10 ms。
 * 换档后必须等 5τ = 50 ms 才能采到稳定值,否则读到的是上一档的残余电荷。
 * 这不是保守估计:100nF × 100kΩ 是可算的,不是猜的。
 *
 * ============================ 断线检测 ============================
 *
 *   NTC 开路   → ADC 读数顶到满量程(4095),各档都是
 *   NTC 短路   → ADC 读数接近 0
 *   分压电阻开路 → 读数也会顶到满量程,与 NTC 开路表现相同
 *
 * 两种故障都必须立刻关断加热。传感器失效时"温度读数看起来正常"
 * 是最危险的情况,所以这里用读数区间判断,不依赖温度值。
 */
#ifndef NTC_H
#define NTC_H

#include <stdint.h>
#include <stdbool.h>

/*
 * 查表元数据。这三个由 tools/gen_ntc_table.py 与表数据同源生成,
 * 手改会与 ntc_table.c 失配 —— 改档位参数请改生成脚本再重跑。
 */
#define NTC_TABLE_COLD_COUNT   99u
#define NTC_TABLE_COLD_CODE_LO 607u
#define NTC_TABLE_COLD_CODE_HI 3736u
#define NTC_TABLE_MID_COUNT    84u
#define NTC_TABLE_MID_CODE_LO  892u
#define NTC_TABLE_MID_CODE_HI  3544u
#define NTC_TABLE_HOT_COUNT    94u
#define NTC_TABLE_HOT_CODE_LO  547u
#define NTC_TABLE_HOT_CODE_HI  3515u
/* 末段跨度:最后两项之间可能不足一个完整步长,必须显式给出。
 * 运行时不能用 code_hi 反推 —— 见 ntc.c 的注释。 */
#define NTC_TABLE_COLD_LAST_SPAN 25u
#define NTC_TABLE_MID_LAST_SPAN  28u
#define NTC_TABLE_HOT_LAST_SPAN  24u

/** 量程档位。数值顺序即切换顺序,不要随意重排。 */
typedef enum {
    NTC_RANGE_COLD = 0,   /**< 91K + 9.1K + 1K,低压区高分辨率 */
    NTC_RANGE_MID,        /**< 9.1K + 1K */
    NTC_RANGE_HOT,        /**< 1K,回流焊区间主力档 */
    NTC_RANGE_COUNT
} ntc_range_t;

/** 采样结果状态。故障态优先于任何温度读数。 */
typedef enum {
    NTC_OK = 0,
    NTC_ERR_OPEN,      /**< 开路:读数顶到满量程 */
    NTC_ERR_SHORT,     /**< 短路:读数接近 0 */
    NTC_ERR_OUT_OF_TABLE, /**< 读数落在该档表的覆盖范围外 */
} ntc_status_t;

/** 一次完整测量的结果。 */
typedef struct {
    int16_t      temp_dc;    /**< 温度,单位 0.1 °C。故障时无意义 */
    uint16_t     raw;        /**< 该档的原始 ADC 读数,用于诊断 */
    ntc_range_t  range;      /**< 本次用的档位 */
    ntc_status_t status;
} ntc_sample_t;

/**
 * 采集一次温度。会按需切换量程并等待稳定。
 *
 * 阻塞时间:同档约 5 ms(取 8 次求平均),换档约 55 ms。
 * 调用周期建议 200~500 ms —— 热时间常数 τ ≈ 26 s,采样再快没有意义,
 * 但也不能慢到让超温响应变迟钝。
 *
 * 首次调用会从 COLD 档开始,之后按上次结果就近选档,避免反复横跳。
 */
ntc_sample_t ntc_read(void);

/**
 * 把某档的原始读数换算成温度,纯函数,不碰硬件。
 * 单独暴露是为了能在 PC 上做单元测试。
 *
 * 返回 NTC_OK 时 *out_dc 是 0.1 °C 单位的温度。
 */
ntc_status_t ntc_raw_to_temp(ntc_range_t range, uint16_t raw, int16_t *out_dc);

/** 该档的串联电阻,欧姆。诊断用。 */
uint32_t ntc_series_ohm(ntc_range_t range);

/** 该档查表覆盖的 code 范围(含端点),超出即判 OUT_OF_TABLE。 */
void ntc_table_range(ntc_range_t range, uint16_t *code_lo, uint16_t *code_hi);

/** 复位内部状态到冷端档。上电或故障恢复后调用。 */
void ntc_reset(void);

#endif /* NTC_H */
