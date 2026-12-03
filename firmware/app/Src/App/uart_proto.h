/**
 * uart_proto.h - 与 BLE 模块的串口协议收发。
 *
 * ===================== 硬件连接 =====================
 *
 *   MCU PA9  (USART1_TX) → 蓝牙模块 RX  (网名 BT_RX)
 *   MCU PA10 (USART1_RX) ← 蓝牙模块 TX  (网名 BT_TX)
 *
 * 网表里的名字是**从蓝牙模块视角**命名的,所以 BT_RX 接 MCU 的 TX。
 * 接反了不会损坏,只是完全收不到数据 —— 这个现象很容易误判成固件问题。
 *
 * VG6328A 是透明传输桥:串口上收到的字节就是 BLE 上写来的字节,
 * 没有 AT 指令、没有额外封装。所以协议层看到的直接是帧。
 *
 * ===================== 为什么 app 侧也要实现协议 =====================
 *
 * bootloader 里有完整实现,但那是 bootloader 的代码,app 不能调用。
 * 而 OTA 链路要求 app 能收到 APP_OTA_START(0x13) 才知道该置标志复位。
 *
 * 本项目第一版没有这一层,结果固件烧进去后彻底失去 OTA 能力 ——
 * 只能拆机接 SWD 才能再改。这个教训写在 docs/ 里。
 *
 * ===================== 实现选择:轮询而不是中断 =====================
 *
 * 用轮询(在主循环里查 RXNE)而不是串口中断。理由:
 *
 *   - 数据量极小:主机只在 OTA 开始时发一条命令,平时没有流量
 *   - 主循环每 1ms 转一圈,而串口 115200 下一字节约 87us,
 *     轮询周期覆盖得过来
 *   - 少一个中断源就少一处竞态,对安全相关固件是净收益
 *
 * 代价是如果将来加高频遥测,轮询可能来不及。那时再改成
 * DMA + 空闲中断,接口不用变。
 */
#ifndef UART_PROTO_H
#define UART_PROTO_H

#include <stdbool.h>
#include <stdint.h>

/** 初始化 USART1 (PA9/PA10),默认 115200 8N1。 */
void uart_proto_init(void);

/*
 * ===================== 可测试的接缝 =====================
 *
 * 帧解析器不碰寄存器,只吃字节、吐事件。uart_proto_poll() 是
 * "读硬件 + 喂解析器"的薄封装。
 *
 * 这样拆的理由不是抽象洁癖,而是实测教训:第一版把收发和解析写给
 * 一个函数,主机测试想喂字节就必须伪造 USART 寄存器行为,写出来的
 * 桩会在 RXNE 上死循环(DR 是普通内存,读多少次都还置位)。
 * 真正的 bug 因此测不到 —— 而恰恰是这类"收不到帧就永远收不到"
 * 的问题最难在硬件上定位。
 *
 * 解析器是纯函数,可以直接用字节流驱动。
 */

/** 解析器事件:每喂完一批字节后取一次。 */
typedef enum {
    UART_EV_NONE = 0,   /**< 没有完整帧 */
    UART_EV_FRAME       /**< 解析出一帧,见 uart_proto_last_frame() */
} uart_proto_event_t;

/** 解析出的帧(有效期为调用 uart_proto_last_frame 之后到下一帧之前)。 */
typedef struct {
    uint8_t  cmd;
    uint16_t len;
    const uint8_t *payload;
} uart_proto_frame_t;

/**
 * 喂入一个字节给解析器,返回本次是否凑齐了一帧。
 *
 * 纯函数(除内部状态机),不访问任何硬件 —— 供主机测试直接调用。
 */
uart_proto_event_t uart_proto_feed(uint8_t byte);

/** 取最近一次解析出的帧。 */
const uart_proto_frame_t *uart_proto_last_frame(void);

/** 复位解析状态机。 */
void uart_proto_reset(void);

/**
 * 轮询并处理一条命令。在主循环里每圈调用一次。
 *
 * 非阻塞:没有完整帧就立即返回。返回 true 表示本次消费了一帧。
 */
bool uart_proto_poll(void);

/** 发送一帧响应。 */
void uart_proto_send(uint8_t cmd, const uint8_t *payload, uint16_t len);

/** 累计收帧统计,诊断用。 */
typedef struct {
    uint32_t frames_ok;      /**< 完整且 CRC 正确的帧 */
    uint32_t crc_errors;     /**< CRC 错 */
    uint32_t len_errors;     /**< 长度超限 */
    uint32_t bytes_seen;     /**< 收到的总字节数 */
    uint32_t ring_overflow;  /**< 环形缓冲溢出丢弃的字节数(应长期为 0) */
} uart_proto_stats_t;

const uart_proto_stats_t *uart_proto_stats(void);

#endif /* UART_PROTO_H */
