/**
 * uart_proto.c - 串口协议实现。设计依据见 uart_proto.h。
 *
 * ===================== 分层 =====================
 *
 *   Drv     drv_uart1_read / drv_uart1_putc   USART1 寄存器与中断(另一文件)
 *   解析层  uart_proto_feed() + 状态机        纯逻辑,可在 PC 上编译测试
 *   分发层  handle_frame()                    调 OTA / 回响应
 *   入口    uart_proto_poll()                 取字节 → 喂解析器
 *
 * 解析层和硬件层必须分开:第一版写在一起,主机测试无法驱动真实解析
 * 路径,只能验证"帧格式对不对"这种表面问题,而"状态机能不能重新
 * 同步""CRC 错会不会误触发"这类真正会出事的地方测不到。
 */
#include "uart_proto.h"

#include "drv_uart1.h"
#include "drv_bkp.h"
#include "protocol.h"
#include "crc.h"
#include "app_ota.h"

#include <stddef.h>

static uart_proto_stats_t s_stats;

/*
 * ===================== 接收必须用中断,不能轮询 =====================
 *
 * 实测教训:第一版在主循环里轮询 RXNE,结果主机发 7 字节的帧,
 * 设备只收到 1 个字节(bytes_seen 从 11 只涨到 12),其余全丢。
 *
 * 原因是主循环里有阻塞操作:ui_port_step() 要跑完整的 OLED 传输
 * (400kHz I2C,128x32 一帧 512 字节)。一次阻塞约十几毫秒,而
 * 115200 下一个字节 87us —— USART1 没有 FIFO,DR 里那一个字节
 * 没被及时读走,RXNE 已置位时下一个字节到达就是 ORE 溢出,静默丢弃。
 *
 * 中断里只做 "读 DR → 塞环形缓冲" 两件事,ISR 时间约 1us,
 * 不会因为主循环忙而丢字节。解析仍在主循环里做,ISR 尽量短。
 * (中断与环形缓冲都在 Drv/drv_uart1.c,本文件只是它的消费者。)
 *
 * (环形缓冲的容量与溢出策略见 drv_uart1.h 的 DRV_UART1_RX_RING。)
 */

/*
 * 诊断:记录最近收到的若干字节,用于在硬件上判断"到底收到了什么"。
 *
 * 有它才能在 SWD 上区分三种失败:
 *   - 一个字节都没收到  → 接线/波特率/模块没配透传
 *   - 收到但不是 0xAA   → 字节被桥改过,或波特率偏到收到乱码
 *   - 收到 0xAA 但没成帧 → 帧结构或 CRC 问题
 * 没有它只能猜,而这三类的修法完全不同。
 */
#define UART_DIAG_BYTES 16u
static uint8_t s_diag[UART_DIAG_BYTES];
static uint8_t s_diag_pos;

/* volatile 指针:*_diag_view 总是等于 s_diag 的地址,编译器无法把
 * s_diag 判定为"只写不读"而删掉。SWD 上按 _diag_view 的地址读即可。 */
static uint8_t *volatile s_diag_view = s_diag;
uint8_t *uart_proto_diag(void) { return s_diag_view; }

/* ---------------- 解析状态机状态 ---------------- */

enum {
    RX_WAIT_SOF0 = 0,
    RX_WAIT_SOF1,
    RX_HDR,
    RX_BODY,        /* 收负载 */
    RX_CRC_HI,
    RX_CRC_LO
};

static uint8_t  s_state;
static uint8_t  s_hdr[3];        /* CMD, LEN_H, LEN_L */
static uint8_t  s_hdr_pos;
static uint8_t  s_cmd;
static uint16_t s_len;
static uint16_t s_pos;
static uint8_t  s_body[PROTO_MAX_PAYLOAD];
static uint8_t  s_crc_hi;

static uart_proto_frame_t s_frame;

/*
 * CRC 计算缓冲。必须 static:最大 1024+3 = 1027 字节,这块板栈只有
 * 2KB,放栈上会打穿。代价是不可重入,但本固件只有主循环一个调用者。
 */
static uint8_t s_crcbuf[PROTO_MAX_PAYLOAD + 3u];

/* ---------------- 初始化 ---------------- */

void uart_proto_init(void)
{
    /*
     * 寄存器操作在 Drv/drv_uart1.c 里,这里只负责把解析状态机复位。
     *
     * 拆分前这里是一次性 ~60 行的寄存器序列(开时钟、配 GPIO、清标志、
     * 写 BRR、开中断),顺序还被 bootloader 的调试经历钉死。把它挪走
     * 之后 App 层不再需要 stm32f1_reg.h,也就变得可以在 PC 上编译 ——
     * tests/test_ota_entry.py 直接编译本文件跑解析测试。
     */
    drv_uart1_init();
    uart_proto_reset();
}

void uart_proto_reset(void)
{
    s_state = RX_WAIT_SOF0;
    s_hdr_pos = 0u;
    s_pos = 0u;
    s_len = 0u;
    s_cmd = 0u;
    s_crc_hi = 0u;
    s_frame.cmd = 0u;
    s_frame.len = 0u;
    s_frame.payload = NULL;
}

uart_proto_event_t uart_proto_feed(uint8_t b)
{
    switch (s_state) {
    case RX_WAIT_SOF0:
        if (b == PROTO_SOF0) s_state = RX_WAIT_SOF1;
        break;

    case RX_WAIT_SOF1:
        if (b == PROTO_SOF1) {
            s_state = RX_HDR;
            s_hdr_pos = 0u;
        } else {
            /* "AA AA 55" 也能同步:第二个 AA 当作新的 SOF0 */
            s_state = (b == PROTO_SOF0) ? RX_WAIT_SOF1 : RX_WAIT_SOF0;
        }
        break;

    case RX_HDR:
        s_hdr[s_hdr_pos++] = b;
        if (s_hdr_pos >= 3u) {
            s_cmd = s_hdr[0];
            s_len = (uint16_t)(((uint16_t)s_hdr[1] << 8) |
                               (uint16_t)s_hdr[2]);
            if (s_len > PROTO_MAX_PAYLOAD) {
                /* 长度非法:丢弃并复位。此时帧边界未知,回错误码
                 * 只会加剧混乱,静默丢弃是正确的。 */
                s_stats.len_errors++;
                s_state = RX_WAIT_SOF0;
                break;
            }
            s_pos = 0u;
            s_state = (s_len == 0u) ? RX_CRC_HI : RX_BODY;
        }
        break;

    case RX_BODY:
        s_body[s_pos++] = b;
        if (s_pos >= s_len) s_state = RX_CRC_HI;
        break;

    case RX_CRC_HI:
        s_crc_hi = b;
        s_state = RX_CRC_LO;
        break;

    case RX_CRC_LO: {
        uint16_t crc_recv = (uint16_t)(((uint16_t)s_crc_hi << 8) |
                                       (uint16_t)b);
        uint16_t crc_calc;
        uint16_t i;

        s_crcbuf[0] = s_cmd;
        s_crcbuf[1] = (uint8_t)(s_len >> 8);
        s_crcbuf[2] = (uint8_t)(s_len & 0xFFu);
        for (i = 0; i < s_len; ++i) s_crcbuf[3u + i] = s_body[i];
        crc_calc = crc16_modbus(s_crcbuf, (uint32_t)(3u + s_len));

        s_state = RX_WAIT_SOF0;

        if (crc_calc != crc_recv) {
            s_stats.crc_errors++;
            break;
        }
        s_stats.frames_ok++;
        s_frame.cmd = s_cmd;
        s_frame.len = s_len;
        s_frame.payload = s_body;
        return UART_EV_FRAME;
    }

    default:
        s_state = RX_WAIT_SOF0;
        break;
    }
    return UART_EV_NONE;
}

const uart_proto_frame_t *uart_proto_last_frame(void)
{
    return &s_frame;
}

/* ---------------- 发送 ---------------- */

/*
 * VG6328A 的 UART 在转发完一次下行写入后需要静默时间才能正确采样
 * MCU 的回包。bootloader 里实测过:延时 0ms 时回包前 3 字节被破坏
 * (6/6 次),延时 >=1ms 后完全正确(6/6 次)。
 *
 * 所以这里必须等 2ms 再发。少了这一步的现象是"设备明明处理了命令,
 * 主机却收不到响应"—— 在 app 侧表现为 fwb 每次都超时,而 SWD 上
 * 能看到 frames_ok 正确递增。
 */
#define UART_TX_SETTLE_MS 2u

static void uart_delay_1ms(void)
{
    /* SysTick 在 72MHz 下每 1ms 溢出一次;用忙等循环实现 ~1ms。
     * 不依赖 g_ticks,因为 g_ticks 由 SysTick 中断维护,而这里可能
     * 在很短的时间窗口内需要确定的延时。 */
    for (volatile uint32_t i = 0; i < 7200u; ++i) { }
}

void uart_proto_send(uint8_t cmd, const uint8_t *payload, uint16_t len)
{
    static uint8_t tx[PROTO_MAX_PAYLOAD + 3u];
    uint16_t crc;
    uint16_t i;

    if (len > PROTO_MAX_PAYLOAD) len = PROTO_MAX_PAYLOAD;

    /*
     * 应答帧的 CMD 必须把最高位置 1(cmd | 0x80)。
     *
     * 这是协议约定:主机发 0x10,设备回 0x90。少了这一步,主机收到
     * 的应答 CMD 与它登记的命令对不上,于是继续等、直到超时 ——
     * 现象是"设备明明处理了命令并在 SWD 上能看到 frames_ok 增长,
     * 主机却一律超时"。这个 bug 只能靠逐字对照 bootloader 的
     * bl_send_response 发现,因为两边都是合法 CRC、合法帧结构。
     */
    tx[0] = (uint8_t)(cmd | 0x80u);
    tx[1] = (uint8_t)(len >> 8);
    tx[2] = (uint8_t)(len & 0xFFu);
    for (i = 0; i < len; ++i) tx[3u + i] = payload[i];

    crc = crc16_modbus(tx, (uint32_t)(3u + len));

    for (uint32_t i = 0; i < UART_TX_SETTLE_MS; ++i) uart_delay_1ms();

    drv_uart1_putc(PROTO_SOF0);
    drv_uart1_putc(PROTO_SOF1);
    for (i = 0; i < (uint16_t)(3u + len); ++i) drv_uart1_putc(tx[i]);
    drv_uart1_putc((uint8_t)(crc >> 8));
    drv_uart1_putc((uint8_t)(crc & 0xFFu));
}

/* ---------------- 命令分发 ---------------- */

static void handle_frame(uint8_t cmd, const uint8_t *pl, uint16_t len)
{
    switch (cmd) {
    case APP_OTA_START: {
        /*
         * 主机声明新固件长度,请求进入 DFU。
         *
         * 长度按大端 4 字节解析(与 bootloader 的 BL_START 一致)。
         * 超限时 hp_ota_handle_start 返回 false,回错误码让主机知道
         * 被拒绝,而设备继续正常跑 —— 不打断正在进行的加热。
         * 一次错误的 OTA 请求不该把一批回流工件报废。
         */
        uint32_t total;
        uint8_t resp;

        if (len != 4u) {
            resp = PROTO_ERR_PARAM;
            uart_proto_send(cmd, &resp, 1u);
            return;
        }
        total = ((uint32_t)pl[0] << 24) | ((uint32_t)pl[1] << 16) |
                ((uint32_t)pl[2] << 8)  | (uint32_t)pl[3];
        if (!hp_ota_handle_start(total)) {
            resp = PROTO_ERR_PARAM;
            uart_proto_send(cmd, &resp, 1u);
        }
        /* 成功时复位马上发生,响应发不完;fwb 对此是 fire-and-forget,
         * 所以不发响应是协议允许的。 */
        break;
    }

    case APP_PING: {
        uint8_t ok = PROTO_OK;
        uart_proto_send(cmd, &ok, 1u);
        break;
    }

    case APP_GET_VERSION: {
        /*
         * 应答格式与 bootloader 一致:payload[0]=PROTO_OK,
         * 然后 bl_ver 3 字节、app_ver 3 字节。
         *
         * 注意 fwb 的 dev.info() 读的是 payload[1:4] 和 payload[4:7],
         * 也就是**跳过第一个字节**。所以这里必须把 PROTO_OK 放在最前,
         * 否则主机解析出的版本号会整体移位一格 —— 看起来"有版本号"
         * 但数字是错的,比直接失败更难发现。
         */
        static const uint8_t bl_ver[3] = {0u, 1u, 4u};   /* 与 bootloader 对齐 */
        uint8_t resp[7];
        resp[0] = PROTO_OK;
        resp[1] = bl_ver[0];
        resp[2] = bl_ver[1];
        resp[3] = bl_ver[2];
        resp[4] = (uint8_t)APP_VERSION_MAJOR;
        resp[5] = (uint8_t)APP_VERSION_MINOR;
        resp[6] = (uint8_t)APP_VERSION_PATCH;
        uart_proto_send(cmd, resp, 7u);
        break;
    }

    case APP_REBOOT: {
        uint8_t ok = PROTO_OK;
        uart_proto_send(cmd, &ok, 1u);
        /* 先把响应发完再复位:UART 发送是阻塞的,发完 TC 才置位,
         * 所以这里直接复位不会截断响应。给主机 ~2ms 收完的时间。 */
        for (volatile uint32_t i = 0; i < 20000u; ++i) { }
        drv_system_reset();
        break;
    }

    default: {
        /* 未知命令回错误码,不静默丢弃 —— 静默会让主机超时,
         * 分不清"命令不支持"和"链路断了"。 */
        uint8_t err = PROTO_ERR_GENERIC;
        uart_proto_send(cmd, &err, 1u);
        break;
    }
    }
}

bool uart_proto_poll(void)
{
    bool got = false;

    /*
     * 一次 poll 读完所有已到达的字节。115200 下 1ms 最多约 9 字节,
     * 而主循环每 1ms 转一圈 —— 只读一个字节会让接收溢出丢帧。
     * (USART1 没有 FIFO,只有单字节 DR。)
     */
    /*
     * 从环形缓冲取,而不是直接读 DR。ISR 负责把字节搬进缓冲,
     * 主循环再慢慢解析 —— 这样 OLED 传输阻塞期间到达的字节不会丢。
     */
    uint8_t b;
    while (drv_uart1_read(&b)) {
        s_stats.bytes_seen++;
        s_diag[s_diag_pos++ % UART_DIAG_BYTES] = b;
        if (uart_proto_feed(b) == UART_EV_FRAME) {
            const uart_proto_frame_t *f = uart_proto_last_frame();
            handle_frame(f->cmd, f->payload, f->len);
            got = true;
        }
    }
    s_stats.ring_overflow = drv_uart1_overflow_count();
    return got;
}

const uart_proto_stats_t *uart_proto_stats(void)
{
    return &s_stats;
}
