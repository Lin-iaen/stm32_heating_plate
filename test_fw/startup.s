/* STM32F103C8T6 最小烧录自检 —— 启动文件
 * 只用 HSI 8MHz，不依赖外部晶振，先证明"芯片能跑、能烧、LED 能亮"。
 */
    .syntax unified
    .cpu cortex-m3
    .thumb

    .global Reset_Handler
    .global Default_Handler
    .global SysTick_Handler
    .weak   SysTick_Handler
    .thumb_set SysTick_Handler, Default_Handler

    .section .isr_vector,"a",%progbits
    .type g_pfnVectors, %object
g_pfnVectors:
    .word   _estack
    .word   Reset_Handler
    .word   Default_Handler     /* NMI */
    .word   Default_Handler     /* HardFault */
    .word   Default_Handler     /* MemManage */
    .word   Default_Handler     /* BusFault */
    .word   Default_Handler     /* UsageFault */
    .word   0
    .word   0
    .word   0
    .word   0
    .word   Default_Handler     /* SVCall */
    .word   Default_Handler     /* DebugMon */
    .word   0
    .word   Default_Handler     /* PendSV */
    .word   SysTick_Handler     /* SysTick */
    .size g_pfnVectors, .-g_pfnVectors

    .section .text.Reset_Handler,"ax",%progbits
    .type Reset_Handler, %function
Reset_Handler:
    /* 关中断，避免复位后残留状态 */
    cpsid   i

    /* 从 FLASH 拷 .data 到 RAM */
    ldr     r0, =_sdata
    ldr     r1, =_edata
    ldr     r2, =_sidata
copy_data:
    cmp     r0, r1
    bcs     copy_data_done
    ldr     r4, [r2]
    str     r4, [r0]
    adds    r0, r0, #4
    adds    r2, r2, #4
    b       copy_data
copy_data_done:

    /* 清 .bss */
    ldr     r0, =_sbss
    ldr     r1, =_ebss
    movs    r2, #0
zero_bss:
    cmp     r0, r1
    bcs     zero_bss_done
    str     r2, [r0]
    adds    r0, r0, #4
    b       zero_bss
zero_bss_done:

    /* 初始化完成，重新打开全局中断（前面 cpsid i 关掉过，SysTick 要靠它） */
    cpsie   i

    bl      main
hang:
    b       hang
    .size Reset_Handler, .-Reset_Handler

    .section .text.Default_Handler,"ax",%progbits
    .type Default_Handler, %function
Default_Handler:
    b       Default_Handler
    .size Default_Handler, .-Default_Handler
