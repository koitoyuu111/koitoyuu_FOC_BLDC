/*============================================================================
 * 文件    fun.c    上电入口与后台任务
 *
 * 函数索引
 *   App_ResetCause_Decode()            解析复位标志
 *   App_ResetCause_Capture()           锁存引导程序传递或本机读取的复位原因
 *   App_PutStr()                       向限长缓冲追加字符串
 *   App_PutU32()                       追加无符号十进制数
 *   App_PutHex()                       追加十六进制字段
 *   App_ResetCauseName()               将复位原因转成可读名称
 *   App_SendHeartbeat()                采样未就绪时提交心跳
 *   App_SendDiagLine()                 构建启动与驱动诊断行
 *   App_HeartbeatAndRecoveryPoll()     处理诊断、受控重初始化和 USB 心跳
 *   setup()                            执行上电初始化并进入主循环
 ============================================================================*/

#include "fun.h"

#include "main.h"
#include "Moto.h"               /* Moto_BoardGpio_Init / Moto_Init / Moto_ControlledReinit */
#include "Moto_Identify.h"      /* Moto_Identify_TakeSaveFlag */
#include "Stspin32G4.h"         /* Stspin_Init / Stspin_Diag */
#include "vofa.h"               /* VOFA_Init / VOFA_Poll / VOFA_DiagReq / VOFA_ReinitReq */
#include "Calib.h"              /* Calib_AutoPoll / Calib_Save / Cog_* */
#include "ota.h"                /* Ota_Poll */


/* ============================================================================
 *  MCU 复位原因记录（RCC->CSR + Bootloader TAMP->BKP 交接）
 * ==========================================================================*/
#define APP_BOOT_RESET_MAGIC        (0x43105253u)
#define APP_RCC_CSR_FLAGS_MASK      (0xFE000000u)

uint32_t g_reset_csr_raw   = 0u;
uint8_t  g_reset_flags     = 0u;
uint8_t  g_reset_cause     = (uint8_t)RESET_CAUSE_UNKNOWN;
uint8_t  g_reset_from_boot = 0u;

/* 函数名  App_ResetCause_Decode()    功能  解析复位标志 */
uint8_t App_ResetCause_Decode(uint32_t csr_raw)
{
    uint32_t f = csr_raw & APP_RCC_CSR_FLAGS_MASK;

    if ((f & RCC_CSR_BORRSTF)  != 0u) { return (uint8_t)RESET_CAUSE_BOR;  }
    if ((f & RCC_CSR_LPWRRSTF) != 0u) { return (uint8_t)RESET_CAUSE_LPWR; }
    if ((f & RCC_CSR_IWDGRSTF) != 0u) { return (uint8_t)RESET_CAUSE_IWDG; }
    if ((f & RCC_CSR_WWDGRSTF) != 0u) { return (uint8_t)RESET_CAUSE_WWDG; }
    if ((f & RCC_CSR_SFTRSTF)  != 0u) { return (uint8_t)RESET_CAUSE_SOFT; }
    if ((f & RCC_CSR_OBLRSTF)  != 0u) { return (uint8_t)RESET_CAUSE_OBL;  }
    if ((f & RCC_CSR_PINRSTF)  != 0u) { return (uint8_t)RESET_CAUSE_PIN;  }
    return (uint8_t)RESET_CAUSE_UNKNOWN;
}

/* 函数名  App_ResetCause_Capture()    功能  锁存引导程序传递或本机读取的复位原因 */
void App_ResetCause_Capture(void)
{
    uint32_t csr = RCC->CSR & APP_RCC_CSR_FLAGS_MASK;

    __HAL_RCC_PWR_CLK_ENABLE();
    __HAL_RCC_RTCAPB_CLK_ENABLE();
    HAL_PWR_EnableBkUpAccess();

    if (csr != 0u)
    {
        g_reset_from_boot = 0u;
    }
    else if (TAMP->BKP0R == APP_BOOT_RESET_MAGIC)
    {
        csr = TAMP->BKP1R & APP_RCC_CSR_FLAGS_MASK;
        g_reset_from_boot = 1u;
    }
    else
    {
        g_reset_from_boot = 0u;
    }

    /* 消费后立即清掉交接魔数与硬件复位标志，防止下次异常复位读到陈旧记录 */
    TAMP->BKP0R = 0u;
    SET_BIT(RCC->CSR, RCC_CSR_RMVF);

    g_reset_csr_raw = csr;
    g_reset_flags   = (uint8_t)((csr >> 25u) & 0x7Fu);
    g_reset_cause   = App_ResetCause_Decode(csr);
}


/* USB 心跳和启动诊断由主循环生成，不依赖 ADC 中断。 */
#define APP_HB_FRAME_PERIOD_MS      (100u)      /* ADC 未启动时的 10 Hz 独立保活帧 */
#define APP_HB_DIAG_PERIOD_MS       (2000u)     /* ADC 未启动时的 0.5 Hz 诊断详情行 */
#define APP_BOOT_DIAG_DELAY_MS      (500u)      /* 正常启动后延迟发送一次开机诊断行 */

#if COMM_EN_USB
/* 函数名  App_PutStr()    功能  向限长缓冲追加字符串 */
static uint16_t App_PutStr(uint8_t *dst, uint16_t pos, uint16_t cap, const char *s)
{
    while ((*s != '\0') && (pos < cap))
    {
        dst[pos++] = (uint8_t)(*s++);
    }
    return pos;
}

/* 函数名  App_PutU32()    功能  追加无符号十进制数 */
static uint16_t App_PutU32(uint8_t *dst, uint16_t pos, uint16_t cap, uint32_t v)
{
    uint32_t div = 1000000000u;

    while ((div > 1u) && (div > v))
    {
        div /= 10u;
    }
    for (; (div != 0u) && (pos < cap); div /= 10u)
    {
        dst[pos++] = (uint8_t)('0' + (v / div));
        v %= div;
    }
    return pos;
}

/* 函数名  App_PutHex()    功能  追加十六进制字段 */
static uint16_t App_PutHex(uint8_t *dst, uint16_t pos, uint16_t cap, uint32_t v, uint8_t digits)
{
    static const char hex[] = "0123456789ABCDEF";
    uint8_t i;

    for (i = digits; (i > 0u) && (pos < cap); --i)
    {
        dst[pos++] = (uint8_t)hex[(v >> ((uint32_t)(i - 1u) * 4u)) & 0x0Fu];
    }
    return pos;
}

/* 函数名  App_ResetCauseName()    功能  将复位原因转成可读名称 */
static const char *App_ResetCauseName(uint8_t cause)
{
    switch (cause)
    {
        case RESET_CAUSE_BOR:  return "BOR";
        case RESET_CAUSE_PIN:  return "PIN";
        case RESET_CAUSE_SOFT: return "SFT";
        case RESET_CAUSE_IWDG: return "IWDG";
        case RESET_CAUSE_WWDG: return "WWDG";
        case RESET_CAUSE_LPWR: return "LPWR";
        case RESET_CAUSE_OBL:  return "OBL";
        default:               return "UNK";
    }
}

/* 仅通信保活。没有 ADC 样本时不能发 JustFloat，否则会被记入实验曲线。 */
/* 函数名  App_SendHeartbeat()    功能  采样未就绪时提交心跳 */
static void App_SendHeartbeat(void)
{
    static const uint8_t line[] = "[4310-HB] sampling=0\n";
    (void)CommUsb_Tx(line, (uint16_t)(sizeof(line) - 1u));
}

/* 函数名  App_SendDiagLine()    功能  构建启动与驱动诊断行 */
static void App_SendDiagLine(void)
{
    uint8_t  line[240];
    uint16_t n = 0u;
    const uint16_t cap = (uint16_t)(sizeof(line) - 1u);

    n = App_PutStr(line, n, cap, "[4310-DIAG] rst=");
    n = App_PutStr(line, n, cap, App_ResetCauseName(g_reset_cause));
    n = App_PutStr(line, n, cap, "(");
    n = App_PutU32(line, n, cap, g_reset_cause);
    n = App_PutStr(line, n, cap, ",0x");
    n = App_PutHex(line, n, cap, g_reset_flags, 2u);
    n = App_PutStr(line, n, cap, g_reset_from_boot ? ",B) init=" : ",D) init=");
    n = App_PutU32(line, n, cap, g_init_step);
    n = App_PutStr(line, n, cap, " drv=");
    n = App_PutU32(line, n, cap, Stspin_ErrorStep);
    n = App_PutStr(line, n, cap, " sub=");
    n = App_PutU32(line, n, cap, Stspin_Diag.detail_err);
    n = App_PutStr(line, n, cap, " hal=");
    n = App_PutU32(line, n, cap, Stspin_Diag.last_hal_status);
    n = App_PutStr(line, n, cap, " i2c=0x");
    n = App_PutHex(line, n, cap, Stspin_Diag.last_i2c_error, 4u);
    n = App_PutStr(line, n, cap, " reg=0x");
    n = App_PutHex(line, n, cap, Stspin_Diag.last_reg, 2u);
    n = App_PutStr(line, n, cap, " wr=0x");
    n = App_PutHex(line, n, cap, Stspin_Diag.last_write_val, 2u);
    n = App_PutStr(line, n, cap, " rd=0x");
    n = App_PutHex(line, n, cap, Stspin_Diag.last_read_val, 2u);
    n = App_PutStr(line, n, cap, " st0=0x");
    n = App_PutHex(line, n, cap, Stspin_PowerUpStatus, 2u);
    n = App_PutStr(line, n, cap, " ulk=0x");
    n = App_PutHex(line, n, cap, Stspin_Diag.unlock_status, 2u);
    n = App_PutStr(line, n, cap, " pm=0x");
    n = App_PutHex(line, n, cap, Stspin_Powmng, 2u);
    n = App_PutStr(line, n, cap, " st1=0x");
    n = App_PutHex(line, n, cap, Stspin_AfterStatus, 2u);
    n = App_PutStr(line, n, cap, " rty=");
    n = App_PutU32(line, n, cap, Stspin_Diag.i2c_retries);
    n = App_PutStr(line, n, cap, "/");
    n = App_PutU32(line, n, cap, Stspin_Diag.step_retries);
    n = App_PutStr(line, n, cap, " cnt=");
    n = App_PutU32(line, n, cap, Stspin_Diag.init_count);
    n = App_PutStr(line, n, cap, " ms=");
    n = App_PutU32(line, n, cap, Stspin_Diag.elapsed_ms);
    line[n++] = (uint8_t)'\n';

    (void)CommUsb_Tx(line, n);

}
#endif

/* 函数名  App_HeartbeatAndRecoveryPoll()    功能  处理诊断、受控重初始化和 USB 心跳 */
static void App_HeartbeatAndRecoveryPoll(void)
{
    uint32_t now = HAL_GetTick();

    /* ---- 1. 用户显式触发的受控重初始化（0x75, val=1.0） ---- */
    if (VOFA_ReinitReq != 0u)
    {
        uint8_t ok;
        VOFA_ReinitReq = 0u;
        ok = Moto_ControlledReinit();
        VOFA_CalibResult = (ok != 0u) ? 1u : 2u;
#if COMM_EN_USB
        if ((CommUsb_Ready() != 0u) && (VOFA_GetLink() != VOFA_LINK_UART))
        {
            App_SendDiagLine();
        }
#endif
    }

#if COMM_EN_USB
    {
        static uint8_t  s_usb_connected  = 0u;
        static uint8_t  s_boot_diag_sent = 0u;
        static uint32_t s_conn_tick      = 0u;
        static uint32_t s_hb_frame_tick  = 0u;
        static uint32_t s_hb_diag_tick   = 0u;

        uint8_t usb_up = (uint8_t)((CommUsb_Ready() != 0u) && (VOFA_GetLink() != VOFA_LINK_UART));

        if (usb_up == 0u)
        {
            s_usb_connected  = 0u;
            s_boot_diag_sent = 0u;
            return;
        }

        if (s_usb_connected == 0u)
        {
            s_usb_connected  = 1u;
            s_boot_diag_sent = 0u;
            s_conn_tick      = now;
            s_hb_frame_tick  = now;
            s_hb_diag_tick   = now;
        }

        /* ---- 2. 用户主动查询详细诊断（0x62） ---- */
        if (VOFA_DiagReq != 0u)
        {
            VOFA_DiagReq = 0u;
            App_SendDiagLine();
        }

        /* ---- 3. 独立通信心跳 ---- */
        if (Moto_SamplingReady() == 0u)
        {
            if ((now - s_hb_frame_tick) >= APP_HB_FRAME_PERIOD_MS)
            {
                s_hb_frame_tick = now;
                if ((s_boot_diag_sent == 0u) || ((now - s_hb_diag_tick) >= APP_HB_DIAG_PERIOD_MS))
                {
                    s_boot_diag_sent = 1u;
                    s_hb_diag_tick   = now;
                    App_SendDiagLine();
                }
                else
                {
                    App_SendHeartbeat();
                }
            }
        }
        else if (s_boot_diag_sent == 0u)
        {
            /* 采样就绪时，按 USB 连接时间延迟上报一次启动摘要，不检测波形稳定性。 */
            if ((now - s_conn_tick) >= APP_BOOT_DIAG_DELAY_MS)
            {
                s_boot_diag_sent = 1u;
                App_SendDiagLine();
            }
        }
    }
#else
    (void)now;
    VOFA_DiagReq = 0u;
#endif
}


/* ============================================================================
 *  上电初始化 + 主循环
 *
 *  分工：控制全在 ADC 中断里（Moto.c），本文件只负责两件事 ——
 *    ① 按依赖顺序把各模块点起来
 *    ② 在主循环推进"不能进中断"的活（通信、独立心跳、受控重初始化、标定、Flash 保存）
 *
 *  ⚠ CubeMX 的 NVIC 页不要勾 "ADC1 and ADC2 global interrupt"，
 *    否则 stm32g4xx_it.c 会生成同名 ADC1_2_IRQHandler → L6200E 重复定义。
 * ==========================================================================*/
/* 函数名  setup()    功能  执行上电初始化并进入主循环 */
void setup(void)
{
    /* ---- 1. 板级 GPIO：中断探针、驱动使能脚（CubeMX 里没配，这里补）---- */
    Moto_BoardGpio_Init();

    /* ---- 2. 上位机通信：串口 / USB（端口开关见 comm_port.h）---- */
    VOFA_Init();

    /* ---- 3. 驱动芯片 STSPIN32G4（I2C3 状态机初始化）
     *  读 STATUS → 默认保留 VCC 档位（可选 12V 配置） → 清锁存故障 → 上锁 → 终检就绪
     *  必须在 Moto_Init 之前；失败时 Moto_Init 保持停机（MOE=0），主循环独立心跳持续上报。 */
    (void)Stspin_Init();

    /* ---- 4. 电机：清 CCR → ADC 自校准 → 开 PWM/CH4 → NVIC → 双 ADC 注入
     *      → 开计数器，最后阻塞 ~25 ms 做电流零点校准 ---- */
    Moto_Init();

    /* ---- 5. 驱动使能（板上无独立使能脚，PE7 已在 gpio.c 置高，这里是空操作）---- */
    if (Moto_SamplingReady() != 0u) { Moto_Driver_Enable(); }

    /* ---- 6. 主循环 ---- */
    for (;;)
    {
        VOFA_Poll();                    /* 发波形 + 派发下行命令 */
        App_HeartbeatAndRecoveryPoll(); /* 独立通信心跳 + 0x62 诊断 + 0x75 受控重初始化 */
        Ota_Poll();                     /* 主循环处理 OTA 请求。写标志成功后复位，失败时返回。 */
        Calib_AutoPoll();               /* 一键自动标定状态机 */

        /* 主循环按毫秒节拍推进齿槽标定，避免在采样中断内遍历整表。 */
        {
            static uint32_t s_cog_tick = 0u;
            uint32_t now = HAL_GetTick();
            if ((now - s_cog_tick) >= 1u)
            {
                s_cog_tick = now;
                Cog_AutoPoll();
            }
        }

        /* 主循环消费保存标志并尝试写页。此处未将 Calib_Save 返回值传递给标定状态机。 */
        if (Moto_Identify_TakeSaveFlag() != 0u) { (void)Calib_Save(); }
        if (Cog_TakeSaveFlag() != 0u)           { (void)Calib_Save(); }
    }
}
