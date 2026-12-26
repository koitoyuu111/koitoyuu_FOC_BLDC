#include "boot.h"
#include "boot_flash.h"
#include "boot_param.h"
#include "boot_proto.h"
#include "boot_usb.h"
#include "stm32g4xx_hal.h"

/***********************************************************
*  Bootloader 主流程（由 CubeMX 的 main() 调用 Boot_Main()）
*
*  【上电后的三条路】
*    ① 参数区有"请求升级"标志  → 清标志 → 进 OTA 模式收固件
*    ② 没有标志、App 区合法     → 直接跳 App（正常启动，几十毫秒）
*    ③ 没有标志、App 区不合法   → 进 OTA 模式等重传（这是"半砖"的恢复路径）
*
*  【防砖逻辑】
*    bootloader 自己所在的 0x08000000~0x08006000 永远不会被擦。
*    所以无论 App 区被写成什么样，上电都能进 ③ 等重传。
*    ⚠ 唯一会真砖的情况：连 bootloader 都被擦掉 ——
*      那只能靠 BOOT0 拉高进 ROM 的 USB DFU 救（G431 内置，永远可用）。
***********************************************************/

/*==============================================================================
 *  跳转到 App
 *============================================================================*/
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
void Boot_Main(void)
{
    /* ⚠ 这里【不】再调 HAL_Init / SystemClock_Config / MX_USB_DEVICE_Init ——
     *   CubeMX 生成的 main() 已经做过了，重复初始化会破坏 USB 状态。
     *   本函数由 Core/Src/main.c 的 USER CODE BEGIN 2 段调用，不返回。 */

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
    /*
     * ★ 2026-11-14：这里【不再重启】，改成原地死等。
     *
     *  【原来为什么错】超时后 NVIC_SystemReset() → 重启 → 上电又发现 App 无效
     *    → 又进 OTA → 再超时 → 再重启…… 用户看到的是"设备每 15 秒重启一次"，
     *    第一反应是坏了。
     *
     *  【其实不需要重启】bootloader 一直在跑，USB 一直枚举着，
     *    上位机任何时候发开始帧都能收。重启反而会让 COM 口消失再出现，
     *    上位机还得重新打开串口。
     *
     *  【所以】超时退出循环后就再进一次，状态由 BootProto_Init() 清干净。
     *    唯一的退出路径是"升级成功"，那会 NVIC_SystemReset() 跳新固件。 */
    for (;;)
    {
        BootOta_Loop();     /* 内部超时会返回，回来就再等一轮 */
    }
}
