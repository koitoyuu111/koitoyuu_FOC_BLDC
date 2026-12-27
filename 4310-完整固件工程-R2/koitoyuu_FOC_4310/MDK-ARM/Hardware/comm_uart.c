/*============================================================================
 * 文件    comm_uart.c    可选的 USART 与 DMA 通路
 *
 * 函数索引
 *   CommUart_SetRxHandler()            注册逐字节接收回调
 *   CommUart_SetTxDoneHandler()        注册发送完成回调
 *   CommUart_Init()                    配置串口、引脚、DMA 与中断
 *   CommUart_RxDrain()                 消费环形接收缓冲中新到的字节
 *   CommUart_Tx()                      尝试启动一笔 DMA 发送
 *   CommUart_Busy()                    查询当前是否有发送任务
 *   CommUart_Abort()                   中断当前发送
 *   COMM_UART_IRQHandler()             处理串口空闲、完成及异常事件
 ============================================================================*/

#include "comm_uart.h"

#if COMM_EN_UART

/* 板级串口配置。移植时一并核对时钟源、DMA 通道与向量表。 */
#define COMM_UART_BAUD          (2000000u)      /* 波特率，改这里就生效 */

#define COMM_UART               USART1          /* 外设实例 */
#define COMM_UART_IRQn          USART1_IRQn     /* 对应中断号 */
#define COMM_UART_IRQHandler    USART1_IRQHandler  /* 中断入口名（由向量表决定，不能乱写） */

#define COMM_UART_GPIO_PORT     GPIOA           /* TX/RX 所在端口 */
#define COMM_UART_TX_PIN        GPIO_PIN_9
#define COMM_UART_RX_PIN        GPIO_PIN_10
#define COMM_UART_GPIO_AF       GPIO_AF7_USART1

#define COMM_UART_RX_BUF_SIZE   (128u)          /* DMA 循环接收缓冲 */

/* DMA：通道与请求号。DMAMUX 通道号 = DMA 通道号 - 1 */
#define COMM_UART_DMA_RX_CH     DMA1_Channel1
#define COMM_UART_DMA_TX_CH     DMA1_Channel2
#define COMM_UART_DMAMUX_RX     DMAMUX1_Channel0
#define COMM_UART_DMAMUX_TX     DMAMUX1_Channel1
#define COMM_UART_DMA_REQ_RX    DMA_REQUEST_USART1_RX
#define COMM_UART_DMA_REQ_TX    DMA_REQUEST_USART1_TX


/* ============================================================================
 *  变量组
 * ==========================================================================*/
CommUart_Stat_t g_uart_stat;

/* 模块私有资源 */
static uint8_t          s_rx_buf[COMM_UART_RX_BUF_SIZE];
static uint16_t         s_rx_rd = 0u;           /* 读指针，追 DMA 的写指针 */
static volatile uint8_t s_tx_busy = 0u;         /* 1 = 有一笔在发 */
static Comm_RxByteFn    s_rx_fn = 0;
static Comm_DoneFn      s_tx_done_fn = 0;


/* 函数名  CommUart_SetRxHandler()    功能  注册逐字节接收回调 */
void CommUart_SetRxHandler(Comm_RxByteFn fn)    { s_rx_fn = fn; }
/* 函数名  CommUart_SetTxDoneHandler()    功能  注册发送完成回调 */
void CommUart_SetTxDoneHandler(Comm_DoneFn fn)  { s_tx_done_fn = fn; }


/* ============================================================================
 *  初始化
 *
 *  完全自包含：时钟 / GPIO / 波特率 / DMA / NVIC 都在这里配。
 *  就算 main 里还留着 CubeMX 的 MX_USART1_UART_Init()，也会被这里覆盖。
 * ==========================================================================*/
/* 函数名  CommUart_Init()    功能  配置串口、引脚、DMA 与中断 */
void CommUart_Init(void)
{
    GPIO_InitTypeDef gpio = {0};
    uint32_t pclk;

    s_rx_rd   = 0u;
    s_tx_busy = 0u;

    /* ---- 1. 时钟 ---- */
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_USART1_CLK_ENABLE();
    __HAL_RCC_DMA1_CLK_ENABLE();
    __HAL_RCC_DMAMUX1_CLK_ENABLE();

    /* ---- 2. GPIO：TX/RX 复用推挽，RX 上拉防悬空乱收 ---- */
    gpio.Pin       = COMM_UART_TX_PIN | COMM_UART_RX_PIN;
    gpio.Mode      = GPIO_MODE_AF_PP;
    gpio.Pull      = GPIO_PULLUP;
    gpio.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
    gpio.Alternate = COMM_UART_GPIO_AF;
    HAL_GPIO_Init(COMM_UART_GPIO_PORT, &gpio);

    /* ---- 3. DMA 先配好（但不使能）----
     * 顺序讲究：DMA 通道和 DMAMUX 就绪后再开 USART 的 DMAR/DMAT，
     * 否则中间那几个微秒收到的字节没人搬，一上来就 ORE。 */

    /* 3a. 接收：循环模式，DMA 自动回卷，不用反复启动 */
    COMM_UART_DMAMUX_RX->CCR = COMM_UART_DMA_REQ_RX;

    COMM_UART_DMA_RX_CH->CCR   = 0u;
    COMM_UART_DMA_RX_CH->CPAR  = (uint32_t)&COMM_UART->RDR;
    COMM_UART_DMA_RX_CH->CMAR  = (uint32_t)s_rx_buf;
    COMM_UART_DMA_RX_CH->CNDTR = COMM_UART_RX_BUF_SIZE;
    DMA1->IFCR = DMA_IFCR_CGIF1;

    /* 地址递增 + 循环模式，先不使能（EN 留到最后一步） */
    COMM_UART_DMA_RX_CH->CCR   = DMA_CCR_MINC | DMA_CCR_CIRC;

    /* 3b. 发送：普通模式，等 CommUart_Tx 时再使能 */
    COMM_UART_DMAMUX_TX->CCR = COMM_UART_DMA_REQ_TX;

    COMM_UART_DMA_TX_CH->CCR  = 0u;
    COMM_UART_DMA_TX_CH->CPAR = (uint32_t)&COMM_UART->TDR;
    COMM_UART_DMA_TX_CH->CCR  = DMA_CCR_MINC | DMA_CCR_DIR;

    /* ---- 4. USART 参数 ---- */
    COMM_UART->CR1 = 0u;                    /* 先关掉再配，避免半配状态收发 */
    COMM_UART->CR2 = 0u;
    COMM_UART->CR3 = 0u;

    /* 波特率：OVER16 时 BRR = fCK / baud（12.4 定点；PCLK2 170MHz / 2M = 85 正好整数） */
    pclk = HAL_RCC_GetPCLK2Freq();
    COMM_UART->BRR = (pclk + (COMM_UART_BAUD / 2u)) / COMM_UART_BAUD;

    /* 清残留标志 */
    COMM_UART->ICR = USART_ICR_ORECF | USART_ICR_IDLECF | USART_ICR_TCCF;

    /* 8N1、收发使能、空闲中断；DMA 收发使能 */
    COMM_UART->CR1 = USART_CR1_UE | USART_CR1_TE | USART_CR1_RE | USART_CR1_IDLEIE;
    COMM_UART->CR3 = USART_CR3_DMAR | USART_CR3_DMAT;

    /* ---- 5. 最后才让接收 DMA 开跑 ---- */
    COMM_UART_DMA_RX_CH->CCR |= DMA_CCR_EN;

    /* ---- 6. 中断优先级 ----
     * 串口：低于电流环(0)，只搬字节
     * DMA 通道：本模块不用 DMA 中断（收靠 IDLE、发靠 TC），
     *           但 CubeMX 的 MX_DMA_Init 会打开它们且优先级设成 0 —— 这里关掉，
     *           否则一旦被置位就和电流环同级抢时序。 */
    HAL_NVIC_SetPriority(COMM_UART_IRQn, COMM_IRQ_PRIO_UART, 0);
    HAL_NVIC_EnableIRQ(COMM_UART_IRQn);

    HAL_NVIC_SetPriority(DMA1_Channel1_IRQn, COMM_IRQ_PRIO_UART, 0);
    HAL_NVIC_SetPriority(DMA1_Channel2_IRQn, COMM_IRQ_PRIO_UART, 0);
    HAL_NVIC_DisableIRQ(DMA1_Channel1_IRQn);
    HAL_NVIC_DisableIRQ(DMA1_Channel2_IRQn);
}


/* ============================================================================
 *  接收：把 DMA 环形缓冲里的新字节排空
 * ==========================================================================*/
/* 函数名  CommUart_RxDrain()    功能  消费环形接收缓冲中新到的字节 */
uint16_t CommUart_RxDrain(void)
{
    /* CNDTR 是"还剩多少没搬"，所以写入位置 = 缓冲大小 − 剩余 */
    uint16_t wr = (uint16_t)(COMM_UART_RX_BUF_SIZE - COMM_UART_DMA_RX_CH->CNDTR);
    uint16_t n  = 0u;

    while (s_rx_rd != wr)
    {
        uint8_t b = s_rx_buf[s_rx_rd];

        if (s_rx_fn != 0) { s_rx_fn(b); }

        s_rx_rd++;
        if (s_rx_rd >= COMM_UART_RX_BUF_SIZE) { s_rx_rd = 0u; }

        if (++n > COMM_UART_RX_BUF_SIZE) { break; }   /* 防御：绝不死循环 */
    }

    g_uart_stat.rx_bytes += n;
    return n;
}


/* ============================================================================
 *  发送
 *
 *  这里只启动 DMA；真正的"线上发完"靠 USART 的 TC 中断收尾
 *  （DMA 搬完只是把最后一字节塞进 TDR，移位寄存器还在往外发）。
 * ==========================================================================*/
/* 函数名  CommUart_Tx()    功能  尝试启动一笔 DMA 发送 */
uint8_t CommUart_Tx(const uint8_t *p, uint16_t len)
{
    if ((p == 0) || (len == 0u)) { return 0u; }
    if (s_tx_busy != 0u)         { return 0u; }     /* 上一笔没完 */

    s_tx_busy = 1u;

    /* 关通道并等它真正停下（EN 位清零有几个周期延迟，给个上限防死等） */
    COMM_UART_DMA_TX_CH->CCR &= ~DMA_CCR_EN;
    for (uint32_t guard = 0u; (COMM_UART_DMA_TX_CH->CCR & DMA_CCR_EN) != 0u; guard++)
    {
        if (guard > 1000u) { s_tx_busy = 0u; return 0u; }
    }

    DMA1->IFCR = DMA_IFCR_CGIF2;

    COMM_UART_DMA_TX_CH->CMAR  = (uint32_t)p;
    COMM_UART_DMA_TX_CH->CNDTR = len;
    COMM_UART_DMA_TX_CH->CCR  |= DMA_CCR_EN;

    /* 启动 DMA 之后再清 TC（否则清完立刻又被上一次置上），然后开 TC 中断 */
    COMM_UART->ICR  = USART_ICR_TCCF;
    COMM_UART->CR1 |= USART_CR1_TCIE;

    g_uart_stat.tx_frames++;
    return 1u;
}

/* 函数名  CommUart_Busy()    功能  查询当前是否有发送任务 */
uint8_t CommUart_Busy(void)
{
    return s_tx_busy;
}

/* 函数名  CommUart_Abort()    功能  中断当前发送 */
void CommUart_Abort(void)
{
    COMM_UART_DMA_TX_CH->CCR &= ~DMA_CCR_EN;
    COMM_UART->CR1           &= ~USART_CR1_TCIE;
    COMM_UART->ICR            = USART_ICR_TCCF;
    s_tx_busy = 0u;
}


/* ============================================================================
 *  中断入口
 *
 *  全部现场判断，不调 HAL_UART_IRQHandler、不写 HAL_UART_TxCpltCallback。
 * ==========================================================================*/
/* 函数名  COMM_UART_IRQHandler()    功能  处理串口空闲、完成及异常事件 */
void COMM_UART_IRQHandler(void)
{
    uint32_t isr = COMM_UART->ISR;

    /* ---- ① 空闲中断：一帧收完，排空 DMA 缓冲 ---- */
    if ((isr & USART_ISR_IDLE) != 0u)
    {
        COMM_UART->ICR = USART_ICR_IDLECF;
        (void)CommUart_RxDrain();
    }

    /* ---- ② 溢出：必须清。DMA 模式下不清会一直挂着，接收彻底停 ---- */
    if ((isr & USART_ISR_ORE) != 0u)
    {
        COMM_UART->ICR = USART_ICR_ORECF;
        g_uart_stat.err_cnt++;
    }

    /* ---- ③ 帧错 / 噪声 / 校验错：清了继续跑 ---- */
    if ((isr & (USART_ISR_FE | USART_ISR_NE | USART_ISR_PE)) != 0u)
    {
        COMM_UART->ICR = USART_ICR_FECF | USART_ICR_NECF | USART_ICR_PECF;
        g_uart_stat.err_cnt++;
    }

    /* ---- ④ 发送完成：DMA 已把全部字节交给 TDR，且最后一字节已移出 ---- */
    if (((isr & USART_ISR_TC) != 0u) && ((COMM_UART->CR1 & USART_CR1_TCIE) != 0u))
    {
        COMM_UART->ICR  = USART_ICR_TCCF;
        COMM_UART->CR1 &= ~USART_CR1_TCIE;      /* 关掉，别一直进中断 */

        s_tx_busy = 0u;

        if (s_tx_done_fn != 0) { s_tx_done_fn(); }
    }
}

#else  /* !COMM_EN_UART —— 端口关闭：只留空桩，保证上层链接不报错 */

CommUart_Stat_t g_uart_stat;

/* 函数名  CommUart_SetRxHandler()    功能  端口关闭时保留的兼容入口 */
void     CommUart_SetRxHandler(Comm_RxByteFn fn)    { (void)fn; }
/* 函数名  CommUart_SetTxDoneHandler()    功能  端口关闭时保留的兼容入口 */
void     CommUart_SetTxDoneHandler(Comm_DoneFn fn)  { (void)fn; }
/* 函数名  CommUart_Init()    功能  端口关闭时保留的兼容入口 */
void     CommUart_Init(void)                        { }
/* 函数名  CommUart_Tx()    功能  端口关闭时保留的兼容入口 */
uint8_t  CommUart_Tx(const uint8_t *p, uint16_t len) { (void)p; (void)len; return 0u; }
/* 函数名  CommUart_Busy()    功能  端口关闭时保留的兼容入口 */
uint8_t  CommUart_Busy(void)                        { return 0u; }
/* 函数名  CommUart_Abort()    功能  端口关闭时保留的兼容入口 */
void     CommUart_Abort(void)                       { }
/* 函数名  CommUart_RxDrain()    功能  端口关闭时保留的兼容入口 */
uint16_t CommUart_RxDrain(void)                     { return 0u; }

#endif /* COMM_EN_UART */
