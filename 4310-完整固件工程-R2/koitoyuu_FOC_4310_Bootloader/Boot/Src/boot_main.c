/*============================================================================
 * 文件    boot_main.c    引导流程
 *
 * 函数索引
 *   BootJump_ToApp()                   释放外设并装载应用向量和栈指针
 *   BootOta_Loop()                     处理一轮升级会话
 *   Boot_Main()                        按请求标志和应用校验结果选择启动路径
 ============================================================================*/

#include "boot.h"
#include "boot_flash.h"
#include "boot_param.h"
#include "boot_proto.h"
#include "boot_usb.h"
#include "stm32g4xx_hal.h"

/* boot_main.c  引导入口 Boot_Main 由 main 调用。
 * 有升级标志时先尝试清除并进入接收循环。若循环返回，继续检查 App。
 * 有效则跳转，无效则重复等待升级。成功提交镜像信息后延时复位。 */

/*==============================================================================
 *  跳转到 App
 *============================================================================*/
/* 函数名  BootJump_ToApp()    功能  释放外设并装载应用向量和栈指针 */
static void BootJump_ToApp(void)
{
    const uint32_t sp = *(volatile const uint32_t *)(APP_BASE_ADDR + 0u);
    const uint32_t pc = *(volatile const uint32_t *)(APP_BASE_ADDR + 4u);
    uint32_t i;

    /* ⓪ 先断开 USB D+ 内部上拉，通知主机重新枚举，避免跳进 App 后 COM 口假死 */
    USB->BCDR &= ~USB_BCDR_DPPU;
    HAL_Delay(20);

    /* ① 关全局中断 —— 从这一刻起不能再有任何中断进来，
     *   否则 ISR 会用 bootloader 的向量表，跳到错的地址 */
    __disable_irq();

    /* ② 停 SysTick（HAL_Delay 靠它，不停的话跳过去 App 一改 SysTick 就乱） */
    SysTick->CTRL = 0u;
    SysTick->LOAD = 0u;
    SysTick->VAL  = 0u;

    /* ③ 关掉并清掉所有 NVIC 中断使能/挂起位。
     *   ⚠ 这一步必须做：bootloader 里 USB 中断是开着的，
     *     如果不关，App 初始化 USB 之前那几毫秒可能触发一个悬空中断 → HardFault */
    for (i = 0u; i < 8u; i++)
    {
        NVIC->ICER[i] = 0xFFFFFFFFu;
        NVIC->ICPR[i] = 0xFFFFFFFFu;
    }

    /* ④ 复位时钟树到 HSI —— App 的 SystemClock_Config 会重新配 PLL。
     *   HAL_RCC_DeInit() 会设置 RCC_CSR_RMVF 清除硬件复位标志；
     *   跳转前先把 RCC->CSR 复位原因暂存到备份寄存器，供 App 诊断区分掉电/欠压/外部/软件复位。 */
    {
        uint32_t csr_flags = RCC->CSR & 0xFE000000u;
        __HAL_RCC_PWR_CLK_ENABLE();
        __HAL_RCC_RTCAPB_CLK_ENABLE();
        HAL_PWR_EnableBkUpAccess();
        TAMP->BKP0R = 0x43105253u;
        TAMP->BKP1R = csr_flags;
    }

    HAL_RCC_DeInit();

    /* ⑤ 反初始化 HAL（清 SysTick 中断、复位外设句柄状态） */
    HAL_DeInit();

    /* HAL_RCC_DeInit 可能重新开启 SysTick。跳转前清掉其计数和系统挂起位。 */
    SysTick->CTRL = 0u;
    SysTick->LOAD = 0u;
    SysTick->VAL = 0u;
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk | SCB_ICSR_PENDSVCLR_Msk;

    /* ⑥ 向量表指向 App（App 里还会再设一次，这里设是保险） */
    SCB->VTOR = APP_BASE_ADDR;
    __DSB();
    __ISB();

    /* ⑦ 设栈指针 + 开中断 + 跳到复位向量 */
    __set_MSP(sp);
    __enable_irq();

    ((void (*)(void))pc)();

    /* 正常不会回来 */
    for (;;) { }
}


/*==============================================================================
 *  OTA 模式主循环
 *   成功 → 重启；失败/超时 → 返回（由 main 决定跳 App 还是重启）
 *============================================================================*/
/* 函数名  BootOta_Loop()    功能  处理一轮升级会话 */
static void BootOta_Loop(void)
{
    uint8_t b;
    int     r;

    BootUsb_Init();
    BootProto_Init();

    for (;;)
    {
        /* ① 把接收缓冲里的字节全部喂给协议解析器。
         *    这里一次取完，是因为解析本身很快（纯内存操作），
         *    真正慢的擦/写在下面 Run() 里。 */
        while (BootUsb_Pop(&b) != 0)
        {
            BootProto_Feed(b);
        }

        /* ② 执行待办的擦除 / 写入 / 收尾（每次最多做一件，不长时间阻塞） */
        r = BootProto_Run();

        if (r == 1)
        {
            /* 升级成功：等最后一个 ACK 真的发出去（USB 有在途数据） */
            HAL_Delay(500);
            NVIC_SystemReset();
        }
        else if (r < 0)
        {
            /* 擦写失败或超时：退出循环，交给 main 判断 */
            return;
        }

        /* ③ 空转时给 USB 中断留点时间（不 Delay，HAL_Delay 会拖慢响应） */
    }
}


/*==============================================================================
 *  main
 *============================================================================*/
/* 函数名  Boot_Main()    功能  按请求标志和应用校验结果选择启动路径 */
void Boot_Main(void)
{
    /* main 已完成 HAL、时钟与 MX_USB_Device_Init，进入这里后不重复枚举。 */

    (void)BootParam_Init();

    /* ---- ① 有升级请求 ---- */
    if (BootParam_HasUpgradeFlag() != 0u)
    {
        /* 先清标志：万一升级中途断电，下次上电不会又自动进 OTA
         * （否则会陷入"上电-等固件-超时-重启"的死循环） */
        (void)BootParam_ClearUpgradeFlag();

        BootOta_Loop();

        /* 走到这里说明升级没成功（超时/擦写失败）→ 下面按普通启动处理 */
    }

    /* ---- ② App 合法 → 正常启动 ---- */
    if (BootApp_IsValid() != 0)
    {
        BootJump_ToApp();
    }

    /* ---- ③ App 不合法（空的/写坏的）→ 停在 OTA 等重传 ---- */
    /* App 校验未通过时，超时后重新初始化接收缓冲和协议状态，继续等待。 */
    for (;;)
    {
        BootOta_Loop();     /* 内部超时会返回，回来就再等一轮 */
    }
}
