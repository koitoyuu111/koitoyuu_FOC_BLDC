/*============================================================================
 * 文件    encoder.c    MT6835 采样和速度反馈
 *
 * 函数索引
 *   Enc_ClearSpiRx()                   清理 SPI 接收状态
 *   Enc_StopDmaAndReleaseCs()          停止本次传输并释放片选
 *   Enc_StartDma()                     启动下一帧 SPI DMA
 *   Enc_Init()                         配置接口并预读角度
 *   Enc_ReadRaw()                      同步读取一帧单圈计数
 *   Enc_IsHealthy()                    检查反馈链路是否可用
 *   Enc_DropFeedback()                 撤销反馈并清空估速历史
 *   Enc_SetEnabled()                   停机时切换编码器采样
 *   Fit_ResetHistory()                 清除拟合误差历史
 *   Fit_Update()                       更新角度误差和速度修正量
 *   Enc_Update()                       处理前一帧并安排下一帧采样
 *   Enc_Theta()                        按方向、极对数和零点求电角度
 *   Enc_MechRad()                      换算单圈机械角（rad）
 *   Enc_MechRadDir()                   求带方向的机械角（rad）
 *   Enc_MechFiltered()                 跨零连续地平滑机械角
 *   Enc_MechFiltered_Reset()           清除机械角滤波初值
 *   Enc_Reset()                        复位测速历史和相关滤波状态
 *   Enc_SetLpfFc()                     限制截止频率并更新低通系数
 *   Enc_GetLpfFc()                     查询测速低通截止频率（Hz）
 ============================================================================*/

#include "encoder.h"

#include <math.h>

/* 板级接口定义。更换 SPI 或编码器时还须核对 DMA 标志、时钟、帧布局与编码器分辨率。 */
#define ENC_SPI                 SPI1
#define ENC_SPI_AF              GPIO_AF5_SPI1
#define ENC_GPIO_PORT           GPIOB
#define ENC_SCK_PIN             GPIO_PIN_3
#define ENC_MISO_PIN            GPIO_PIN_4
#define ENC_MOSI_PIN            GPIO_PIN_5

#define ENC_CSN_PORT            GPIOD
#define ENC_CSN_PIN             GPIO_PIN_2

/* 170 MHz / 16 = 10.625 MHz（MT6835 上限 16 MHz，6 字节 DMA 仅需 ≈4.5 µs） */
#define ENC_SPI_PRESCALER       SPI_BAUDRATEPRESCALER_16

/* SPI1 使用 DMA1 通道 3 和 4。Enc_Update 轮询上一帧的完成标志，末尾启动下一帧。 */
#define ENC_DMA_RX_CH           DMA1_Channel3
#define ENC_DMA_TX_CH           DMA1_Channel4
#define ENC_DMAMUX_RX           DMAMUX1_Channel2
#define ENC_DMAMUX_TX           DMAMUX1_Channel3

#define ENC_CSN_SETUP_NOP       (12u)   /* CS 建立延时 ≈ 350 ns（要求 ≥100 ns） */
#define ENC_CSN_HOLD_NOP        (6u)    /* CS 保持延时 ≈ 180 ns（要求 ≥100 ns） */
#define ENC_TIMEOUT             (2000u) /* 同步模式等 RXNE 的轮询上限 */

/* 单拍增量阈值为 3500 码，按 21 位和 20 kHz 折算约 2003 rpm。 */
#define ENC_GLITCH_CNT          (3500)

/* 低通前先限制相邻速度估计的变化量，单位 rpm/拍。快速真实变化也会受限。 */
#define ENC_RPM_SLEW_MAX        (4.0f)
#define ENC_RPM_OUTLIER_RUN_MAX (20u)   /* 连续超限达到计数门限后允许跟随。 */

#define ENC_2PI                 (6.28318530718f)
#define ENC_INV_2PI             (0.15915494309f)

#define ENC_LSQ_N               (6u)    /* 最小二乘点数（系数按 N=6 写死，改 N 要重算） */

#define ENC_CSN_L()             (ENC_CSN_PORT->BRR  = ENC_CSN_PIN)
#define ENC_CSN_H()             (ENC_CSN_PORT->BSRR = ENC_CSN_PIN)


/* ============================================================================
 *  变量组
 * ==========================================================================*/
Enc_Data_t g_enc;

/* SPI 句柄（本模块私有，不依赖 CubeMX 的 hspi1） */
static SPI_HandleTypeDef s_spi;

/* SPI DMA 收发缓冲。采样运行期间由 ADC 中断推进。 */
static const uint8_t     s_spi_tx_buf[6] = { 0xA0u, 0x03u, 0x00u, 0x00u, 0x00u, 0x00u };
static volatile uint8_t  s_spi_rx_buf[6];
static volatile uint8_t  s_dma_armed = 0u;      /* 1 = 已发出一笔 6 字节 DMA 等待下拍收割 */

/* ---- 野值剔除状态 ---- */
static volatile uint8_t s_valid_ticks = 0u;     /* 0 = 无基准；达到阈值后允许短时外推 */
static int32_t  s_d_last   = 0;                 /* 上一拍合法角增量，野值时用于一阶外推 */

/* ---- 转速野值剔除状态 ---- */
static float    s_rpm_ok   = 0.0f;
static uint8_t  s_rpm_init = 0u;
static uint8_t  s_rpm_run  = 0u;

/* ---- 测速状态 ---- */
static int32_t  s_th_acc  = 0;                  /* unwrap 后的累计角（码） */
static int32_t  s_th_hist[ENC_LSQ_N];
static uint8_t  s_th_idx  = 0u;
static uint8_t  s_th_cnt  = 0u;
static float    s_rpm_raw = 0.0f;

static float    s_vlp_x1 = 0.0f, s_vlp_x2 = 0.0f;
static float    s_vlp_y1 = 0.0f, s_vlp_y2 = 0.0f;

static int32_t  s_ed_acc = 0;
static uint8_t  s_ed_cnt = 0u;

/* ---- 二阶低通系数（Tustin） ---- */
static float    s_lpf_fc = 0.0f;
static float    s_lpf_b0 = 0.0f, s_lpf_b1 = 0.0f, s_lpf_b2 = 0.0f;
static float    s_lpf_a1 = 0.0f, s_lpf_a2 = 0.0f;

/* ---- 位置环机械角低通 ---- */
#define ENC_MECH_LPF_FC         (100.0f)
static float    s_mfilt_y = -1.0f;              /* −1 = 还没初始化 */


/* SPI1 DMA 由采样中断轮询完成状态。超时和异常由反馈有效性逻辑处理。 */
/* 函数名  Enc_ClearSpiRx()    功能  清理 SPI 接收状态 */
static void Enc_ClearSpiRx(void)
{
    uint32_t guard = 8u;
    while (((ENC_SPI->SR & SPI_SR_RXNE) != 0u) && (guard-- > 0u))
    {
        (void)*(__IO uint8_t *)&ENC_SPI->DR;
    }
    /* STM32 清除 OVR（Overrun）必须"读 DR 后再读 SR" */
    if ((ENC_SPI->SR & SPI_SR_OVR) != 0u)
    {
        (void)*(__IO uint8_t *)&ENC_SPI->DR;
        (void)ENC_SPI->SR;
    }
}

/* 函数名  Enc_StopDmaAndReleaseCs()    功能  停止本次传输并释放片选 */
static void Enc_StopDmaAndReleaseCs(void)
{
    uint32_t guard = 100u;

    ENC_SPI->CR2 &= ~(SPI_CR2_RXDMAEN | SPI_CR2_TXDMAEN);
    ENC_DMA_TX_CH->CCR &= ~DMA_CCR_EN;
    ENC_DMA_RX_CH->CCR &= ~DMA_CCR_EN;

    /* 等 DMA 通道 EN 真正清零 & SPI 时钟停稳再拉高 CSN */
    while (((ENC_DMA_RX_CH->CCR & DMA_CCR_EN) != 0u) && (guard-- > 0u)) { }
    guard = 100u;
    while (((ENC_DMA_TX_CH->CCR & DMA_CCR_EN) != 0u) && (guard-- > 0u)) { }
    guard = 100u;
    while (((ENC_SPI->SR & SPI_SR_BSY) != 0u) && (guard-- > 0u)) { }

    ENC_CSN_H();
    DMA1->IFCR = DMA_IFCR_CGIF3 | DMA_IFCR_CGIF4;
    s_dma_armed = 0u;
}

/* 函数名  Enc_StartDma()    功能  启动下一帧 SPI DMA */
static void Enc_StartDma(void)
{
    uint32_t guard = 100u;

    if (s_dma_armed != 0u) { return; }

    /* 确保关闭 DMA 请求与通道，清 OVR 与 RXFIFO 残留 */
    ENC_SPI->CR2 &= ~(SPI_CR2_RXDMAEN | SPI_CR2_TXDMAEN);
    ENC_DMA_RX_CH->CCR &= ~DMA_CCR_EN;
    ENC_DMA_TX_CH->CCR &= ~DMA_CCR_EN;
    while (((ENC_DMA_RX_CH->CCR & DMA_CCR_EN) != 0u) && (guard-- > 0u)) { }
    guard = 100u;
    while (((ENC_DMA_TX_CH->CCR & DMA_CCR_EN) != 0u) && (guard-- > 0u)) { }

    Enc_ClearSpiRx();
    DMA1->IFCR = DMA_IFCR_CGIF3 | DMA_IFCR_CGIF4;

    /* 拉低 CSN：后续配置 CNDTR + 使能通道耗时 >150 ns，满足 t_CS_setup ≥ 100 ns */
    ENC_CSN_L();

    ENC_DMA_RX_CH->CNDTR = 6u;
    ENC_DMA_TX_CH->CNDTR = 6u;

    ENC_DMA_RX_CH->CCR |= DMA_CCR_EN;
    ENC_DMA_TX_CH->CCR |= DMA_CCR_EN;
    ENC_SPI->CR2 |= (SPI_CR2_RXDMAEN | SPI_CR2_TXDMAEN);

    s_dma_armed = 1u;
}


/* ============================================================================
 *  初始化
 * ==========================================================================*/
/* 函数名  Enc_Init()    功能  配置接口并预读角度 */
void Enc_Init(void)
{
    GPIO_InitTypeDef gpio = {0};

    __HAL_RCC_SPI1_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOD_CLK_ENABLE();
    __HAL_RCC_DMA1_CLK_ENABLE();
    __HAL_RCC_DMAMUX1_CLK_ENABLE();

    /* ---- SCK / MISO / MOSI 复用 ---- */
    gpio.Pin       = ENC_SCK_PIN | ENC_MISO_PIN | ENC_MOSI_PIN;
    gpio.Mode      = GPIO_MODE_AF_PP;
    gpio.Pull      = GPIO_NOPULL;
    gpio.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
    gpio.Alternate = ENC_SPI_AF;
    HAL_GPIO_Init(ENC_GPIO_PORT, &gpio);

    /* ---- CSN：推挽输出，空闲高 ---- */
    HAL_GPIO_WritePin(ENC_CSN_PORT, ENC_CSN_PIN, GPIO_PIN_SET);
    gpio.Pin       = ENC_CSN_PIN;
    gpio.Mode      = GPIO_MODE_OUTPUT_PP;
    gpio.Pull      = GPIO_NOPULL;
    gpio.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
    gpio.Alternate = 0;
    HAL_GPIO_Init(ENC_CSN_PORT, &gpio);

    /* ---- SPI：Mode 3（CPOL=1, CPHA=2Edge），8 bit，软件 NSS ---- */
    s_spi.Instance               = ENC_SPI;
    s_spi.Init.Mode              = SPI_MODE_MASTER;
    s_spi.Init.Direction         = SPI_DIRECTION_2LINES;
    s_spi.Init.DataSize          = SPI_DATASIZE_8BIT;
    s_spi.Init.CLKPolarity       = SPI_POLARITY_HIGH;
    s_spi.Init.CLKPhase          = SPI_PHASE_2EDGE;
    s_spi.Init.NSS               = SPI_NSS_SOFT;
    s_spi.Init.BaudRatePrescaler = ENC_SPI_PRESCALER;
    s_spi.Init.FirstBit          = SPI_FIRSTBIT_MSB;
    s_spi.Init.TIMode            = SPI_TIMODE_DISABLE;
    s_spi.Init.CRCCalculation    = SPI_CRCCALCULATION_DISABLE;
    s_spi.Init.CRCPolynomial     = 7;
    s_spi.Init.CRCLength         = SPI_CRC_LENGTH_DATASIZE;
    s_spi.Init.NSSPMode          = SPI_NSS_PULSE_DISABLE;
    (void)HAL_SPI_Init(&s_spi);

    /* 8-bit 接收 FIFO 阈值置 1（每收 1 字节即触发 RXNE / RXDMA 请求） */
    ENC_SPI->CR2 |= SPI_CR2_FRXTH;
    __HAL_SPI_ENABLE(&s_spi);

    /* ---- 配置 SPI1 RX/TX DMA（DMA1 Ch3=RX, Ch4=TX，不开中断）---- */
    ENC_DMA_RX_CH->CCR = 0u;
    ENC_DMA_TX_CH->CCR = 0u;
    ENC_DMAMUX_RX->CCR = DMA_REQUEST_SPI1_RX;
    ENC_DMAMUX_TX->CCR = DMA_REQUEST_SPI1_TX;

    ENC_DMA_RX_CH->CPAR = (uint32_t)&ENC_SPI->DR;
    ENC_DMA_RX_CH->CMAR = (uint32_t)s_spi_rx_buf;
    ENC_DMA_RX_CH->CCR  = DMA_CCR_MINC | DMA_CCR_PL_1;

    ENC_DMA_TX_CH->CPAR = (uint32_t)&ENC_SPI->DR;
    ENC_DMA_TX_CH->CMAR = (uint32_t)s_spi_tx_buf;
    ENC_DMA_TX_CH->CCR  = DMA_CCR_MINC | DMA_CCR_DIR | DMA_CCR_PL_1;

    DMA1->IFCR = DMA_IFCR_CGIF3 | DMA_IFCR_CGIF4;
    s_dma_armed = 0u;

    s_valid_ticks = 0u;
    g_enc.missed = 0u;
    Enc_SetLpfFc(SPD_LPF_FC_DEF);
    Enc_Reset();

    /* 上电同步预读一帧，延时满足 t_CS_HIGH 后触发第一笔后台 DMA */
    if (g_enc.en == 0u) { return; }
    g_enc.raw = Enc_ReadRaw();
    for (volatile uint32_t i = 0u; i < ENC_CSN_SETUP_NOP; i++) { __NOP(); }
    Enc_StartDma();
}


/* ============================================================================
 *  读一个角度（同步阻塞版：仅供 Init / Reset 等非高频路径调用）
 * ==========================================================================*/
/* 函数名  Enc_ReadRaw()    功能  同步读取一帧单圈计数 */
uint32_t Enc_ReadRaw(void)
{
    uint8_t  rx[6] = { 0u };
    uint8_t  k;
    uint32_t to;

    /* 若后台 DMA 正在跑，先安全收尾并留足 CSN 高电平间隔 */
    if (s_dma_armed != 0u)
    {
        to = ENC_TIMEOUT;
        while (((DMA1->ISR & DMA_ISR_TCIF3) == 0u) && (to-- > 0u)) { }
        Enc_StopDmaAndReleaseCs();
        for (volatile uint32_t i = 0u; i < ENC_CSN_SETUP_NOP; i++) { __NOP(); }
    }

    Enc_ClearSpiRx();

    ENC_CSN_L();
    for (volatile uint32_t i = 0u; i < ENC_CSN_SETUP_NOP; i++) { __NOP(); }

    for (k = 0u; k < 6u; k++)
    {
        *(__IO uint8_t *)&ENC_SPI->DR = s_spi_tx_buf[k];

        to = ENC_TIMEOUT;
        while ((ENC_SPI->SR & SPI_SR_RXNE) == 0u)
        {
            if (--to == 0u)
            {
                ENC_CSN_H();
                g_enc.timeout++;
                return g_enc.raw;               /* 超时沿用上一拍，不伪装成 0° */
            }
        }
        rx[k] = *(__IO uint8_t *)&ENC_SPI->DR;
    }

    for (volatile uint32_t i = 0u; i < ENC_CSN_HOLD_NOP; i++) { __NOP(); }
    ENC_CSN_H();

    /* rx[0]/rx[1] 是命令期间 MISO 的 Hi-Z 垃圾，数据从 rx[2] 开始 */
    return ((uint32_t)rx[2] << 13) | ((uint32_t)rx[3] << 5) | ((uint32_t)rx[4] >> 3);
}


/* 函数名  Enc_IsHealthy()    功能  检查反馈链路是否可用 */
uint8_t Enc_IsHealthy(void)
{
    return (uint8_t)((g_enc.en != 0u) && (s_valid_ticks >= ENC_VALID_TICKS));
}

/* 函数名  Enc_DropFeedback()    功能  撤销反馈并清空估速历史 */
static void Enc_DropFeedback(void)
{
    s_valid_ticks = 0u;
    s_d_last = 0;
    Enc_Reset();
    Enc_MechFiltered_Reset();
}

/* 函数名  Enc_SetEnabled()    功能  停机时切换编码器采样 */
void Enc_SetEnabled(uint8_t en)
{
    en = (uint8_t)(en != 0u);
    if (g_enc.en == en) { return; }

    /* 先阻止 ADC ISR 访问 DMA，再丢弃可能跨越禁用期的旧帧。 */
    g_enc.en = 0u;
    if (s_dma_armed != 0u) { Enc_StopDmaAndReleaseCs(); }
    Enc_DropFeedback();
    g_enc.missed = 0u;
    g_enc.en = en;
}

/* 每拍只消费一笔传输。DMA 完成但角度突跳也当作无效样本。 */
/* 函数名  Fit_ResetHistory()    功能  清除拟合误差历史 */
static void Fit_ResetHistory(void)
{
    g_enc.fit_count = 0u;
    g_enc.fit_error = g_enc.fit_delta = 0.0f;
    g_enc.fit_x1 = g_enc.fit_x2 = g_enc.fit_y1 = g_enc.fit_y2 = 0.0f;
}

/* 对拟合角误差采用与原测速相同的六点差分，ADC 中断只查表和滤波。 */
/* 函数名  Fit_Update()    功能  更新角度误差和速度修正量 */
static void Fit_Update(void)
{
    uint32_t code = g_enc.fit_dir < 0 ? ((0u - g_enc.raw) & (ENC_RES-1u)) : g_enc.raw;
    uint32_t j = code >> 11;
    float a = (float)g_enc.fit_lut[j];
    float e = (a + ((float)g_enc.fit_lut[j+1]-a)*(float)(code & 2047u)/2048.0f)*1.0e-6f;
    float *h = g_enc.fit_history;
    float x,y;
    uint8_t k = s_th_idx;
    g_enc.fit_error = e;
    h[(k+5u)%6u] = e;
    if (g_enc.fit_count<6u) { ++g_enc.fit_count; }
    if (g_enc.fit_count<6u) return;
    x = (5.0f*(e-h[k])+3.0f*(h[(k+4u)%6u]-h[(k+1u)%6u])+
         h[(k+3u)%6u]-h[(k+2u)%6u])*(20000.0f*60.0f/(ENC_2PI*35.0f));
#if SPD_LPF_EN
    y = s_lpf_b0*x+s_lpf_b1*g_enc.fit_x1+s_lpf_b2*g_enc.fit_x2
        -s_lpf_a1*g_enc.fit_y1-s_lpf_a2*g_enc.fit_y2;
    g_enc.fit_x2=g_enc.fit_x1; g_enc.fit_x1=x;
    g_enc.fit_y2=g_enc.fit_y1; g_enc.fit_y1=y;
#else
    y=x;
#endif
    if (!(y>=-100.0f && y<=100.0f)) { g_enc.fit_on=0u; Fit_ResetHistory(); return; }
    g_enc.fit_delta = y>40.0f?40.0f:(y< -40.0f?-40.0f:y);
}

/* 函数名  Enc_Update()    功能  处理前一帧并安排下一帧采样 */
void Enc_Update(void)
{
    int32_t d = 0;
    uint32_t isr, now;
    uint8_t got;
    float   rpm;

    if (g_enc.en == 0u) { return; }
    if (s_dma_armed == 0u)
    {
        Enc_StartDma();
        return;                         /* 重新使能的首拍只发起采样 */
    }

    isr = DMA1->ISR;
    Enc_StopDmaAndReleaseCs();
    got = (uint8_t)((isr & (DMA_ISR_TCIF3 | DMA_ISR_TEIF3 | DMA_ISR_TEIF4)) == DMA_ISR_TCIF3);
    now = g_enc.raw;
    if (got == 0u)
    {
        g_enc.timeout++;
    }
    else
    {
        now = ((uint32_t)s_spi_rx_buf[2] << 13)
            | ((uint32_t)s_spi_rx_buf[3] << 5)
            | ((uint32_t)s_spi_rx_buf[4] >> 3);
        if (s_valid_ticks != 0u)
        {
            d = (int32_t)now - (int32_t)g_enc.raw;
            if (d >  ENC_HALF_I) { d -= ENC_RES_I; }
            if (d < -ENC_HALF_I) { d += ENC_RES_I; }
            if ((d > ENC_GLITCH_CNT) || (d < -ENC_GLITCH_CNT))
            {
                g_enc.glitch++;
                got = 0u;
            }
        }
    }

    if (got != 0u)
    {
        g_enc.accepted++;
        g_enc.missed = 0u;
        s_d_last = d;
        if (s_valid_ticks < ENC_VALID_TICKS) { s_valid_ticks++; }
    }
    else
    {
        if (g_enc.missed < 255u) { g_enc.missed++; }
        if ((s_valid_ticks < ENC_VALID_TICKS) || (g_enc.missed > ENC_PREDICT_TICKS))
        {
            /* 仅第一次失效清历史。一直保留最后角度，直到收到新基准。 */
            if (s_valid_ticks >= ENC_VALID_TICKS) { g_enc.losses++; }
            if (s_valid_ticks != 0u) { Enc_DropFeedback(); }
            Enc_StartDma();
            return;
        }
        d = s_d_last;
        now = (uint32_t)((int32_t)g_enc.raw + d) & (ENC_RES - 1u);
    }
    g_enc.raw = now;

    /* ---- ③ 6 点最小二乘拟合斜率 ----
     * s_th_acc 是 unwrap 后的累计角，拟合不用再管卷绕 */
    s_th_acc += d;

    if ((s_th_acc > 0x40000000) || (s_th_acc < -0x40000000))
    {
        int32_t base = s_th_acc;
        s_th_acc = 0;
        for (uint8_t k = 0u; k < ENC_LSQ_N; k++) { s_th_hist[k] -= base; }
    }

    s_th_hist[s_th_idx] = s_th_acc;
    s_th_idx++;
    if (s_th_idx >= ENC_LSQ_N) { s_th_idx = 0u; }
    if (s_th_cnt < ENC_LSQ_N)  { s_th_cnt++; }

    if (s_th_cnt >= ENC_LSQ_N)
    {
        /* 六点最小二乘的对称差分。先相减，再转浮点，避免累计多圈后丢失低位。
         * 加权和绝对值 ≤ 35 × ENC_GLITCH_CNT，int32_t 足够。 */
        const uint8_t k = s_th_idx;
        int32_t sum = 5 * (s_th_hist[(k + 5u) % ENC_LSQ_N] - s_th_hist[k])
                    + 3 * (s_th_hist[(k + 4u) % ENC_LSQ_N] - s_th_hist[(k + 1u) % ENC_LSQ_N])
                    +     (s_th_hist[(k + 3u) % ENC_LSQ_N] - s_th_hist[(k + 2u) % ENC_LSQ_N]);
        s_rpm_raw = (float)sum * (ENC_RPM_PER_CNT / 35.0f);
    }
    rpm = s_rpm_raw;
    g_enc.rpm_raw = rpm;

    /* ③b 低通前的转速变化率限制。 */
    if (s_rpm_init == 0u)
    {
        s_rpm_ok   = rpm;
        s_rpm_init = 1u;
    }
    else
    {
        float dr = rpm - s_rpm_ok;
        if ((dr > ENC_RPM_SLEW_MAX) || (dr < -ENC_RPM_SLEW_MAX))
        {
            g_enc.glitch++;
            if (s_rpm_run < ENC_RPM_OUTLIER_RUN_MAX)
            {
                s_rpm_run++;
                rpm = s_rpm_ok + ((dr > 0.0f) ? ENC_RPM_SLEW_MAX : -ENC_RPM_SLEW_MAX);
            }
            else
            {
                /* 连续超限时退出本次斜率限制，避免长期跟不上输入。 */
                s_rpm_run = 0u;
            }
        }
        else
        {
            s_rpm_run = 0u;
        }
        s_rpm_ok = rpm;
    }

    /* ---- ④ 二阶低通 ---- */
#if SPD_LPF_EN
    {
        float y = s_lpf_b0 * rpm
                + s_lpf_b1 * s_vlp_x1
                + s_lpf_b2 * s_vlp_x2
                - s_lpf_a1 * s_vlp_y1
                - s_lpf_a2 * s_vlp_y2;

        s_vlp_x2 = s_vlp_x1;  s_vlp_x1 = rpm;
        s_vlp_y2 = s_vlp_y1;  s_vlp_y1 = y;

        if (!(y == y)) { y = 0.0f; s_vlp_y1 = 0.0f; s_vlp_y2 = 0.0f; }   /* NaN 保护 */
        if (y >  ENC_SPD_ABS_MAX) { y =  ENC_SPD_ABS_MAX; s_vlp_y1 = y; }
        if (y < -ENC_SPD_ABS_MAX) { y = -ENC_SPD_ABS_MAX; s_vlp_y1 = y; }

        g_enc.rpm = y;
    }
#else
    g_enc.rpm = rpm;
#endif

    if (g_enc.fit_ready) Fit_Update();
    /* ---- ⑤ 2 ms 累计增量（标定判方向用） ---- */
    s_ed_acc += d;
    if (++s_ed_cnt >= ENC_DELTA_WIN)
    {
        s_ed_cnt = 0u;
        g_enc.delta = s_ed_acc;                 /* 多拍增量可能超过 int16_t 范围，保留有符号 32 位累加值。 */
        s_ed_acc = 0;
    }

    /* ---- ⑥ 结尾触发下一拍后台 DMA（经过上面计算，CSN 高电平已远超 100 ns） ---- */
    Enc_StartDma();
}


/* ============================================================================
 *  角度换算
 * ==========================================================================*/
/* 函数名  Enc_Theta()    功能  按方向、极对数和零点求电角度 */
float Enc_Theta(float theta_off, float enc_dir, float pole)
{
    float   th = (float)g_enc.raw * (ENC_2PI / ENC_RES_F);
    int32_t k;

    th *= enc_dir;
    if (th < 0.0f) { th += ENC_2PI; }

    th = (th * pole) + theta_off;

    /* 折回 [0, 2π)：用有符号 int32 截断避免负数强转 uint32 的 UB */
    k = (int32_t)(th * ENC_INV_2PI);
    th -= ENC_2PI * (float)k;
    if (th >= ENC_2PI) { th -= ENC_2PI; }
    if (th <  0.0f)    { th += ENC_2PI; }

    return th;
}

/* 函数名  Enc_MechRad()    功能  换算单圈机械角（rad） */
float Enc_MechRad(void)
{
    float th = (float)g_enc.raw * (ENC_2PI / ENC_RES_F);
    if (th >= ENC_2PI) { th -= ENC_2PI; }
    return th;
}

/* 函数名  Enc_MechRadDir()    功能  求带方向的机械角（rad） */
float Enc_MechRadDir(float enc_dir)
{
    float th = Enc_MechRad();
    if (enc_dir < 0.0f)
    {
        th = (th > 0.0f) ? (ENC_2PI - th) : 0.0f;
    }
    return th;
}


/* ============================================================================
 *  位置环用的机械角（一阶低通，带方向统一）
 * ==========================================================================*/
/* 函数名  Enc_MechFiltered()    功能  跨零连续地平滑机械角 */
float Enc_MechFiltered(float Ts, float enc_dir, float offset)
{
    float raw = Enc_MechRadDir(enc_dir) - offset;
    if (raw < 0) raw += ENC_2PI;
    if (raw >= ENC_2PI) raw -= ENC_2PI;
    float x, a, d;

    if (s_mfilt_y < 0.0f) { s_mfilt_y = raw; return raw; }   /* 首拍直接跟随 */

    x = ENC_2PI * ENC_MECH_LPF_FC * Ts;
    a = x / (1.0f + x);

    d = raw - s_mfilt_y;
    if (d >  3.14159265f) { d -= ENC_2PI; }
    if (d < -3.14159265f) { d += ENC_2PI; }
    s_mfilt_y += a * d;

    if (s_mfilt_y >= ENC_2PI) { s_mfilt_y -= ENC_2PI; }
    if (s_mfilt_y <  0.0f)    { s_mfilt_y += ENC_2PI; }

    return s_mfilt_y;
}

/* 函数名  Enc_MechFiltered_Reset()    功能  清除机械角滤波初值 */
void Enc_MechFiltered_Reset(void)
{
    s_mfilt_y = -1.0f;
}


/* ============================================================================
 *  复位 / 参数
 * ==========================================================================*/
/* 函数名  Enc_Reset()    功能  复位测速历史和相关滤波状态 */
void Enc_Reset(void)
{
    Fit_ResetHistory();
    s_rpm_ok    = 0.0f;
    s_rpm_init  = 0u;
    s_rpm_run   = 0u;

    s_vlp_x1 = s_vlp_x2 = 0.0f;
    s_vlp_y1 = s_vlp_y2 = 0.0f;

    s_ed_acc = 0;
    s_ed_cnt = 0u;

    s_th_acc = 0;
    s_th_idx = 0u;
    s_th_cnt = 0u;
    for (uint8_t k = 0u; k < ENC_LSQ_N; k++) { s_th_hist[k] = 0; }

    s_rpm_raw   = 0.0f;
    g_enc.rpm = 0.0f;
    g_enc.rpm_raw = 0.0f;
    g_enc.delta = 0;
}

/* 函数名  Enc_SetLpfFc()    功能  限制截止频率并更新低通系数 */
void Enc_SetLpfFc(float fc_hz)
{
    float Ts, Wc, b0r, a0r;

    if (fc_hz < SPD_LPF_FC_MIN) { fc_hz = SPD_LPF_FC_MIN; }
    if (fc_hz > SPD_LPF_FC_MAX) { fc_hz = SPD_LPF_FC_MAX; }

    Ts  = 1.0f / 20000.0f;
    Wc  = 2.0f / Ts * tanf(3.14159265f * fc_hz * Ts);
    b0r = Wc * Wc * Ts * Ts;
    a0r = 4.0f + 4.0f * SPD_LPF_ZETA * Wc * Ts + b0r;

    s_lpf_fc = fc_hz;
    s_lpf_b0 = b0r / a0r;
    s_lpf_b1 = 2.0f * b0r / a0r;
    s_lpf_b2 = b0r / a0r;
    s_lpf_a1 = (-8.0f + 2.0f * b0r) / a0r;
    s_lpf_a2 = (4.0f - 4.0f * SPD_LPF_ZETA * Wc * Ts + b0r) / a0r;
}

/* 函数名  Enc_GetLpfFc()    功能  查询测速低通截止频率（Hz） */
float Enc_GetLpfFc(void)
{
    return s_lpf_fc;
}
