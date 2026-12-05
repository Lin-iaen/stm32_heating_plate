/**
 * lib_ntc.h - NTC 测温的纯数据接口:档位、状态、查表常量(无硬件)。
 *
 * ===================== 为什么这个头在 Lib 里 =====================
 *
 * 这里面只有:三个档位的枚举、四个状态码、一个结果结构体、一组由
 * 生成脚本产出的查表常量。没有任何寄存器、没有任何 GPIO。
 *
 * 它原来长在 Bsp/bsp_ntc.h 里,而**表数据**在 Lib/lib_ntc_table.c 里。
 * 于是 Lib 层的源文件为了拿到自己表的长度常量,必须反过来 include
 * Bsp 的头 —— 依赖方向颠倒,而且是纯粹为了几个 #define。
 *
 * 把纯数据部分下沉之后:
 *   Lib/lib_ntc_table.c  只需要 lib_ntc.h
 *   Bsp/bsp_ntc.c        实现采样,引用 lib_ntc.h 与下标查表
 *   App 层               只看到 lib_ntc.h 里的类型,不碰寄存器
 *
 * ===================== 换档时间是被电路钉死的 =====================
 *
 * C8 = 100nF 挂在 ADC 节点,冷端档戴维南电阻约 100 kΩ,τ ≈ 10 ms。
 * 换档后必须等 5τ = 50 ms 才能采到稳定值,否则读到的是上一档的残余
 * 电荷。这不是保守估计:100nF × 100kΩ 是可算的,不是猜的。
 *
 * ===================== 断线检测 =====================
 *
 *   NTC 开路   → ADC 读数顶到满量程(4095),各档都是
 *   NTC 短路   → ADC 读数接近 0
 *   分压电阻开路 → 读数也会顶到满量程,与 NTC 开路表现相同
 *
 * 两种故障都必须立刻关断加热。传感器失效时"温度读数看起来正常"
 * 是最危险的情况,所以这里用读数区间判断,不依赖温度值。
 */
#ifndef LIB_NTC_H
#define LIB_NTC_H

#include <stdbool.h>
#include <stdint.h>

/*
 * 查表元数据。这三个由 tools/gen_ntc_table.py 与表数据同源生成,
 * 手改会与 ntc_table.c 失配 —— 改档位参数请改生成脚本再重跑。
 */
/* === 查表常量:BEGIN 自动生成,勿手改 === */
#define NTC_TABLE_COLD_COUNT   100u
#define NTC_TABLE_MID_COUNT   85u
#define NTC_TABLE_HOT_COUNT   94u
#define NTC_TABLE_COLD_CODE_LO 560u
#define NTC_TABLE_COLD_CODE_HI 3704u
#define NTC_TABLE_MID_CODE_LO 834u
#define NTC_TABLE_MID_CODE_HI 3502u
#define NTC_TABLE_HOT_CODE_LO 547u
#define NTC_TABLE_HOT_CODE_HI 3515u
#define NTC_TABLE_COLD_LAST_SPAN 8u
#define NTC_TABLE_MID_LAST_SPAN 12u
#define NTC_TABLE_HOT_LAST_SPAN 24u
/* === 查表常量:END === */

/** 量程档位。数值顺序即切换顺序,不要随意重排。 */
typedef enum {
    NTC_RANGE_COLD = 0,   /**< 100K + 10K + 1K = 111K,低压区高分辨率 */
    NTC_RANGE_MID,        /**< 10K + 1K = 11K */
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

/* ================= 纯函数(不碰硬件,可主机测试) ================= */

/**
 * 把某档的原始读数换算成温度。
 *
 * @return NTC_OK 时 *out_dc 是 0.1 °C 单位的温度;否则为故障码。
 */
ntc_status_t ntc_raw_to_temp(ntc_range_t range, uint16_t raw, int16_t *out_dc);

/** 该档的串联电阻,欧姆。诊断用。 */
uint32_t ntc_series_ohm(ntc_range_t range);

/** 该档查表覆盖的 code 范围(含端点),超出即判 OUT_OF_TABLE。 */
void ntc_table_range(ntc_range_t range, uint16_t *code_lo, uint16_t *code_hi);

#endif /* LIB_NTC_H */
