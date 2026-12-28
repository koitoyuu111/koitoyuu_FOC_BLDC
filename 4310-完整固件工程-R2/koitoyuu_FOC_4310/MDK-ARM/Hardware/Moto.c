/*============================================================================
 * 文件    Moto.c    电机硬件、采样调度与波形映射
 *
 * 函数索引
 *   Moto_BoardGpio_Init()              初始化板级控制和探针引脚
 *   Moto_Driver_Enable()               按板级开关控制驱动使能引脚
 *   Moto_NVIC_Init()                   配置采样中断优先级
 *   ADC1_2_IRQHandler()                处理注入转换完成事件并分发控制任务
 *   _myMath_Init()                     保留查表初始化接口，表已固化
 *   _my_sinf()                         由弧度查表计算正弦
 *   _my_cosf()                         由弧度查表计算余弦
 *   Moto_SamplingReady()               查询采样链就绪状态
 *   Moto_HardwareFlags()               汇总硬件诊断标志
 *   Moto_StopHardwareChain()           停用 PWM 并停止采样链
 *   Moto_StartHardwareChain()          按依赖顺序启动采样与定时器
 *   Moto_ControlledReinit()            停机后重试驱动和采样初始化
 *   Moto_Init()                        设置默认值、加载记录并初始化电机
 *   Moto_DSP()                         从 ADC 原码换算母线与相电流
 *   Moto_upDate()                      执行逆变换、调制并刷新三相比较值
 *   Moto_VOFA_BuildFrame()             按组号填充 CH0～CH11
 *   Moto_VOFA_Update()                 按上报分频决定是否构建快照
 *   Moto_Set_State()                   更新运行状态
 *   Moto_Set_Mode()                    停机并重置切换模式所需的控制状态
 *   Moto_Current_SetBandwidth()        根据带宽重新计算电流 PI
 *   Moto_FOC_Clark()                   将相电流转换为 αβ 分量
 *   Moto_FOC_Park()                    计算 d、q 轴电流
 *   Moto_FOC_InvPark()                 将 dq 电压投影到 αβ 轴
 *   Moto_FOC_InvClark()                将 αβ 电压还原为三相电压
 *   Moto_FOC_SVPWM_0()                 为三相电压叠加共模偏置
 ============================================================================*/

#include "moto_trace.h"
#include "Moto.h"
#include "moto_damping.h"
#include "Stspin32G4.h"   /*要显示 STSPIN32G4 故障状态字节 */
#include "Moto_Task.h"
#include "vofa.h"
#include "Calib.h"          /* 上电读 Flash 里的校准数据 */
#include "Moto_Identify.h"    /* 辨识调试量 */
#include "adc.h"              /* 母线电压采样（hadc1） */
#include "SMO.h"            /* SMO+PLL 观测器（数据源） */



/*==============================================================================
 * 板级 GPIO
 * 你的 CubeMX 工程里 MX_GPIO_Init() 只开了各个端口的时钟，没有配任何输出脚，
 * 所以 PC13 探针（还有可能用到的驱动使能脚）在这里补上，不需要动 CubeMX。
 *============================================================================*/
/* 函数名  Moto_BoardGpio_Init()    功能  初始化板级控制和探针引脚 */
void Moto_BoardGpio_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStruct = {0};

    /* PC13：电流环中断探针（从 PA4 改过来）---- */
#if (ISR_PROBE_ENABLE)
    __HAL_RCC_GPIOC_CLK_ENABLE();
    GPIO_InitStruct.Pin   = GPIO_PIN_13;
    GPIO_InitStruct.Mode  = GPIO_MODE_OUTPUT_PP;
    GPIO_InitStruct.Pull  = GPIO_NOPULL;
    GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(GPIOC, &GPIO_InitStruct);
    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_13, GPIO_PIN_RESET);
#endif

    /* 驱动使能脚 ---- */
#if (DRV_EN_ENABLE)
    GPIO_InitStruct.Pin   = DRV_EN_PIN;
    GPIO_InitStruct.Mode  = GPIO_MODE_OUTPUT_PP;
    GPIO_InitStruct.Pull  = GPIO_NOPULL;
    GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
    /* 这里用哪个端口，取决于你把 DRV_EN_PORT 改成了什么；
     * 默认给的是 GPIOE，若改成别的端口，把下面这行的时钟也一起改。 */
    HAL_GPIO_Init(DRV_EN_PORT, &GPIO_InitStruct);
    HAL_GPIO_WritePin(DRV_EN_PORT, DRV_EN_PIN, DRV_EN_OFF);
#endif
}


/*==============================================================================
 * 驱动使能
 *============================================================================*/
/* 函数名  Moto_Driver_Enable()    功能  按板级开关控制驱动使能引脚 */
void Moto_Driver_Enable(void)
{
#if (DRV_EN_ENABLE)
    HAL_GPIO_WritePin(DRV_EN_PORT, DRV_EN_PIN, DRV_EN_ON);
#endif
}


/* 中断：入口 + 优先级（全部在电机模块里管，不走 CubeMX） */

/* 函数名  Moto_NVIC_Init()
 * @brief ADC1/ADC2 中断优先级 + 使能（单独一个函数，归 Moto_Init 调用） */
void Moto_NVIC_Init(void)
{
    HAL_NVIC_SetPriority(ADC1_2_IRQn, 0, 0);
    HAL_NVIC_EnableIRQ(ADC1_2_IRQn);
}

/***********************************************************
* @brief  ADC1 / ADC2 中断入口（直写寄存器清标志 + 寄存器翻转探针，省去 HAL 分发开销）
* 名字必须叫 ADC1_2_IRQHandler —— 它覆盖 startup_stm32g431xx.s 里
* 那个 __WEAK 同名符号，链接器才会把向量表指向这里。
***********************************************************/
volatile uint32_t g_adc_sequences;
volatile uint8_t g_init_step;

/* 函数名  ADC1_2_IRQHandler()    功能  处理注入转换完成事件并分发控制任务 */
void ADC1_2_IRQHandler(void)
{
    uint32_t isr = ADC1->ISR;

    /* 两个注入 Rank 共用一拍控制任务，只在序列结束时读取。 */
    if ((isr & ADC_ISR_JEOS) != 0u)
    {
        /* 写 1 清 JEOS / JEOC 标志（主机 ADC1 同步注入结束） */
        ADC1->ISR = (ADC_ISR_JEOS | ADC_ISR_JEOC);

#if (ISR_PROBE_ENABLE)
        GPIOC->BSRR = GPIO_PIN_13;      /* 探针拉高 */
#endif

        ++g_adc_sequences;
        Moto_Handler();

#if (ISR_PROBE_ENABLE)
        GPIOC->BRR  = GPIO_PIN_13;      /* 探针拉低 */
#endif
    }
}


/* 正弦查表使用掩码回绕。表长必须是 2 的幂且与下列离线数据一致。 */
#if (_MATH_LUT_EN)
#if _MATH_LUT_N != 1024
#error "Regenerate the trigonometric table before changing its length"
#endif
static const float s_sin_tab[_MATH_LUT_N + 1] =
{
    0.00000000f, 0.00613588f, 0.01227154f, 0.01840673f, 0.02454123f, 0.03067480f, 0.03680722f, 0.04293826f,
    0.04906767f, 0.05519524f, 0.06132074f, 0.06744392f, 0.07356456f, 0.07968244f, 0.08579731f, 0.09190896f,
    0.09801714f, 0.10412163f, 0.11022221f, 0.11631863f, 0.12241068f, 0.12849811f, 0.13458071f, 0.14065824f,
    0.14673047f, 0.15279719f, 0.15885814f, 0.16491312f, 0.17096189f, 0.17700422f, 0.18303989f, 0.18906866f,
    0.19509032f, 0.20110463f, 0.20711138f, 0.21311032f, 0.21910124f, 0.22508391f, 0.23105811f, 0.23702361f,
    0.24298018f, 0.24892761f, 0.25486566f, 0.26079412f, 0.26671276f, 0.27262136f, 0.27851969f, 0.28440754f,
    0.29028468f, 0.29615089f, 0.30200595f, 0.30784964f, 0.31368174f, 0.31950203f, 0.32531029f, 0.33110631f,
    0.33688985f, 0.34266072f, 0.34841868f, 0.35416353f, 0.35989504f, 0.36561300f, 0.37131719f, 0.37700741f,
    0.38268343f, 0.38834505f, 0.39399204f, 0.39962420f, 0.40524131f, 0.41084317f, 0.41642956f, 0.42200027f,
    0.42755509f, 0.43309382f, 0.43861624f, 0.44412214f, 0.44961133f, 0.45508359f, 0.46053871f, 0.46597650f,
    0.47139674f, 0.47679923f, 0.48218377f, 0.48755016f, 0.49289819f, 0.49822767f, 0.50353838f, 0.50883014f,
    0.51410274f, 0.51935599f, 0.52458968f, 0.52980362f, 0.53499762f, 0.54017147f, 0.54532499f, 0.55045797f,
    0.55557023f, 0.56066158f, 0.56573181f, 0.57078075f, 0.57580819f, 0.58081396f, 0.58579786f, 0.59075970f,
    0.59569930f, 0.60061648f, 0.60551104f, 0.61038281f, 0.61523159f, 0.62005721f, 0.62485949f, 0.62963824f,
    0.63439328f, 0.63912444f, 0.64383154f, 0.64851440f, 0.65317284f, 0.65780669f, 0.66241578f, 0.66699992f,
    0.67155895f, 0.67609270f, 0.68060100f, 0.68508367f, 0.68954054f, 0.69397146f, 0.69837625f, 0.70275474f,
    0.70710678f, 0.71143220f, 0.71573083f, 0.72000251f, 0.72424708f, 0.72846439f, 0.73265427f, 0.73681657f,
    0.74095113f, 0.74505779f, 0.74913639f, 0.75318680f, 0.75720885f, 0.76120239f, 0.76516727f, 0.76910334f,
    0.77301045f, 0.77688847f, 0.78073723f, 0.78455660f, 0.78834643f, 0.79210658f, 0.79583690f, 0.79953727f,
    0.80320753f, 0.80684755f, 0.81045720f, 0.81403633f, 0.81758481f, 0.82110251f, 0.82458930f, 0.82804505f,
    0.83146961f, 0.83486287f, 0.83822471f, 0.84155498f, 0.84485357f, 0.84812034f, 0.85135519f, 0.85455799f,
    0.85772861f, 0.86086694f, 0.86397286f, 0.86704625f, 0.87008699f, 0.87309498f, 0.87607009f, 0.87901223f,
    0.88192126f, 0.88479710f, 0.88763962f, 0.89044872f, 0.89322430f, 0.89596625f, 0.89867447f, 0.90134885f,
    0.90398929f, 0.90659570f, 0.90916798f, 0.91170603f, 0.91420976f, 0.91667906f, 0.91911385f, 0.92151404f,
    0.92387953f, 0.92621024f, 0.92850608f, 0.93076696f, 0.93299280f, 0.93518351f, 0.93733901f, 0.93945922f,
    0.94154407f, 0.94359346f, 0.94560733f, 0.94758559f, 0.94952818f, 0.95143502f, 0.95330604f, 0.95514117f,
    0.95694034f, 0.95870347f, 0.96043052f, 0.96212140f, 0.96377607f, 0.96539444f, 0.96697647f, 0.96852209f,
    0.97003125f, 0.97150389f, 0.97293995f, 0.97433938f, 0.97570213f, 0.97702814f, 0.97831737f, 0.97956977f,
    0.98078528f, 0.98196387f, 0.98310549f, 0.98421009f, 0.98527764f, 0.98630810f, 0.98730142f, 0.98825757f,
    0.98917651f, 0.99005821f, 0.99090264f, 0.99170975f, 0.99247953f, 0.99321195f, 0.99390697f, 0.99456457f,
    0.99518473f, 0.99576741f, 0.99631261f, 0.99682030f, 0.99729046f, 0.99772307f, 0.99811811f, 0.99847558f,
    0.99879546f, 0.99907773f, 0.99932238f, 0.99952942f, 0.99969882f, 0.99983058f, 0.99992470f, 0.99998118f,
    1.00000000f, 0.99998118f, 0.99992470f, 0.99983058f, 0.99969882f, 0.99952942f, 0.99932238f, 0.99907773f,
    0.99879546f, 0.99847558f, 0.99811811f, 0.99772307f, 0.99729046f, 0.99682030f, 0.99631261f, 0.99576741f,
    0.99518473f, 0.99456457f, 0.99390697f, 0.99321195f, 0.99247953f, 0.99170975f, 0.99090264f, 0.99005821f,
    0.98917651f, 0.98825757f, 0.98730142f, 0.98630810f, 0.98527764f, 0.98421009f, 0.98310549f, 0.98196387f,
    0.98078528f, 0.97956977f, 0.97831737f, 0.97702814f, 0.97570213f, 0.97433938f, 0.97293995f, 0.97150389f,
    0.97003125f, 0.96852209f, 0.96697647f, 0.96539444f, 0.96377607f, 0.96212140f, 0.96043052f, 0.95870347f,
    0.95694034f, 0.95514117f, 0.95330604f, 0.95143502f, 0.94952818f, 0.94758559f, 0.94560733f, 0.94359346f,
    0.94154407f, 0.93945922f, 0.93733901f, 0.93518351f, 0.93299280f, 0.93076696f, 0.92850608f, 0.92621024f,
    0.92387953f, 0.92151404f, 0.91911385f, 0.91667906f, 0.91420976f, 0.91170603f, 0.90916798f, 0.90659570f,
    0.90398929f, 0.90134885f, 0.89867447f, 0.89596625f, 0.89322430f, 0.89044872f, 0.88763962f, 0.88479710f,
    0.88192126f, 0.87901223f, 0.87607009f, 0.87309498f, 0.87008699f, 0.86704625f, 0.86397286f, 0.86086694f,
    0.85772861f, 0.85455799f, 0.85135519f, 0.84812034f, 0.84485357f, 0.84155498f, 0.83822471f, 0.83486287f,
    0.83146961f, 0.82804505f, 0.82458930f, 0.82110251f, 0.81758481f, 0.81403633f, 0.81045720f, 0.80684755f,
    0.80320753f, 0.79953727f, 0.79583690f, 0.79210658f, 0.78834643f, 0.78455660f, 0.78073723f, 0.77688847f,
    0.77301045f, 0.76910334f, 0.76516727f, 0.76120239f, 0.75720885f, 0.75318680f, 0.74913639f, 0.74505779f,
    0.74095113f, 0.73681657f, 0.73265427f, 0.72846439f, 0.72424708f, 0.72000251f, 0.71573083f, 0.71143220f,
    0.70710678f, 0.70275474f, 0.69837625f, 0.69397146f, 0.68954054f, 0.68508367f, 0.68060100f, 0.67609270f,
    0.67155895f, 0.66699992f, 0.66241578f, 0.65780669f, 0.65317284f, 0.64851440f, 0.64383154f, 0.63912444f,
    0.63439328f, 0.62963824f, 0.62485949f, 0.62005721f, 0.61523159f, 0.61038281f, 0.60551104f, 0.60061648f,
    0.59569930f, 0.59075970f, 0.58579786f, 0.58081396f, 0.57580819f, 0.57078075f, 0.56573181f, 0.56066158f,
    0.55557023f, 0.55045797f, 0.54532499f, 0.54017147f, 0.53499762f, 0.52980362f, 0.52458968f, 0.51935599f,
    0.51410274f, 0.50883014f, 0.50353838f, 0.49822767f, 0.49289819f, 0.48755016f, 0.48218377f, 0.47679923f,
    0.47139674f, 0.46597650f, 0.46053871f, 0.45508359f, 0.44961133f, 0.44412214f, 0.43861624f, 0.43309382f,
    0.42755509f, 0.42200027f, 0.41642956f, 0.41084317f, 0.40524131f, 0.39962420f, 0.39399204f, 0.38834505f,
    0.38268343f, 0.37700741f, 0.37131719f, 0.36561300f, 0.35989504f, 0.35416353f, 0.34841868f, 0.34266072f,
    0.33688985f, 0.33110631f, 0.32531029f, 0.31950203f, 0.31368174f, 0.30784964f, 0.30200595f, 0.29615089f,
    0.29028468f, 0.28440754f, 0.27851969f, 0.27262136f, 0.26671276f, 0.26079412f, 0.25486566f, 0.24892761f,
    0.24298018f, 0.23702361f, 0.23105811f, 0.22508391f, 0.21910124f, 0.21311032f, 0.20711138f, 0.20110463f,
    0.19509032f, 0.18906866f, 0.18303989f, 0.17700422f, 0.17096189f, 0.16491312f, 0.15885814f, 0.15279719f,
    0.14673047f, 0.14065824f, 0.13458071f, 0.12849811f, 0.12241068f, 0.11631863f, 0.11022221f, 0.10412163f,
    0.09801714f, 0.09190896f, 0.08579731f, 0.07968244f, 0.07356456f, 0.06744392f, 0.06132074f, 0.05519524f,
    0.04906767f, 0.04293826f, 0.03680722f, 0.03067480f, 0.02454123f, 0.01840673f, 0.01227154f, 0.00613588f,
    0.00000000f, -0.00613588f, -0.01227154f, -0.01840673f, -0.02454123f, -0.03067480f, -0.03680722f, -0.04293826f,
    -0.04906767f, -0.05519524f, -0.06132074f, -0.06744392f, -0.07356456f, -0.07968244f, -0.08579731f, -0.09190896f,
    -0.09801714f, -0.10412163f, -0.11022221f, -0.11631863f, -0.12241068f, -0.12849811f, -0.13458071f, -0.14065824f,
    -0.14673047f, -0.15279719f, -0.15885814f, -0.16491312f, -0.17096189f, -0.17700422f, -0.18303989f, -0.18906866f,
    -0.19509032f, -0.20110463f, -0.20711138f, -0.21311032f, -0.21910124f, -0.22508391f, -0.23105811f, -0.23702361f,
    -0.24298018f, -0.24892761f, -0.25486566f, -0.26079412f, -0.26671276f, -0.27262136f, -0.27851969f, -0.28440754f,
    -0.29028468f, -0.29615089f, -0.30200595f, -0.30784964f, -0.31368174f, -0.31950203f, -0.32531029f, -0.33110631f,
    -0.33688985f, -0.34266072f, -0.34841868f, -0.35416353f, -0.35989504f, -0.36561300f, -0.37131719f, -0.37700741f,
    -0.38268343f, -0.38834505f, -0.39399204f, -0.39962420f, -0.40524131f, -0.41084317f, -0.41642956f, -0.42200027f,
    -0.42755509f, -0.43309382f, -0.43861624f, -0.44412214f, -0.44961133f, -0.45508359f, -0.46053871f, -0.46597650f,
    -0.47139674f, -0.47679923f, -0.48218377f, -0.48755016f, -0.49289819f, -0.49822767f, -0.50353838f, -0.50883014f,
    -0.51410274f, -0.51935599f, -0.52458968f, -0.52980362f, -0.53499762f, -0.54017147f, -0.54532499f, -0.55045797f,
    -0.55557023f, -0.56066158f, -0.56573181f, -0.57078075f, -0.57580819f, -0.58081396f, -0.58579786f, -0.59075970f,
    -0.59569930f, -0.60061648f, -0.60551104f, -0.61038281f, -0.61523159f, -0.62005721f, -0.62485949f, -0.62963824f,
    -0.63439328f, -0.63912444f, -0.64383154f, -0.64851440f, -0.65317284f, -0.65780669f, -0.66241578f, -0.66699992f,
    -0.67155895f, -0.67609270f, -0.68060100f, -0.68508367f, -0.68954054f, -0.69397146f, -0.69837625f, -0.70275474f,
    -0.70710678f, -0.71143220f, -0.71573083f, -0.72000251f, -0.72424708f, -0.72846439f, -0.73265427f, -0.73681657f,
    -0.74095113f, -0.74505779f, -0.74913639f, -0.75318680f, -0.75720885f, -0.76120239f, -0.76516727f, -0.76910334f,
    -0.77301045f, -0.77688847f, -0.78073723f, -0.78455660f, -0.78834643f, -0.79210658f, -0.79583690f, -0.79953727f,
    -0.80320753f, -0.80684755f, -0.81045720f, -0.81403633f, -0.81758481f, -0.82110251f, -0.82458930f, -0.82804505f,
    -0.83146961f, -0.83486287f, -0.83822471f, -0.84155498f, -0.84485357f, -0.84812034f, -0.85135519f, -0.85455799f,
    -0.85772861f, -0.86086694f, -0.86397286f, -0.86704625f, -0.87008699f, -0.87309498f, -0.87607009f, -0.87901223f,
    -0.88192126f, -0.88479710f, -0.88763962f, -0.89044872f, -0.89322430f, -0.89596625f, -0.89867447f, -0.90134885f,
    -0.90398929f, -0.90659570f, -0.90916798f, -0.91170603f, -0.91420976f, -0.91667906f, -0.91911385f, -0.92151404f,
    -0.92387953f, -0.92621024f, -0.92850608f, -0.93076696f, -0.93299280f, -0.93518351f, -0.93733901f, -0.93945922f,
    -0.94154407f, -0.94359346f, -0.94560733f, -0.94758559f, -0.94952818f, -0.95143502f, -0.95330604f, -0.95514117f,
    -0.95694034f, -0.95870347f, -0.96043052f, -0.96212140f, -0.96377607f, -0.96539444f, -0.96697647f, -0.96852209f,
    -0.97003125f, -0.97150389f, -0.97293995f, -0.97433938f, -0.97570213f, -0.97702814f, -0.97831737f, -0.97956977f,
    -0.98078528f, -0.98196387f, -0.98310549f, -0.98421009f, -0.98527764f, -0.98630810f, -0.98730142f, -0.98825757f,
    -0.98917651f, -0.99005821f, -0.99090264f, -0.99170975f, -0.99247953f, -0.99321195f, -0.99390697f, -0.99456457f,
    -0.99518473f, -0.99576741f, -0.99631261f, -0.99682030f, -0.99729046f, -0.99772307f, -0.99811811f, -0.99847558f,
    -0.99879546f, -0.99907773f, -0.99932238f, -0.99952942f, -0.99969882f, -0.99983058f, -0.99992470f, -0.99998118f,
    -1.00000000f, -0.99998118f, -0.99992470f, -0.99983058f, -0.99969882f, -0.99952942f, -0.99932238f, -0.99907773f,
    -0.99879546f, -0.99847558f, -0.99811811f, -0.99772307f, -0.99729046f, -0.99682030f, -0.99631261f, -0.99576741f,
    -0.99518473f, -0.99456457f, -0.99390697f, -0.99321195f, -0.99247953f, -0.99170975f, -0.99090264f, -0.99005821f,
    -0.98917651f, -0.98825757f, -0.98730142f, -0.98630810f, -0.98527764f, -0.98421009f, -0.98310549f, -0.98196387f,
    -0.98078528f, -0.97956977f, -0.97831737f, -0.97702814f, -0.97570213f, -0.97433938f, -0.97293995f, -0.97150389f,
    -0.97003125f, -0.96852209f, -0.96697647f, -0.96539444f, -0.96377607f, -0.96212140f, -0.96043052f, -0.95870347f,
    -0.95694034f, -0.95514117f, -0.95330604f, -0.95143502f, -0.94952818f, -0.94758559f, -0.94560733f, -0.94359346f,
    -0.94154407f, -0.93945922f, -0.93733901f, -0.93518351f, -0.93299280f, -0.93076696f, -0.92850608f, -0.92621024f,
    -0.92387953f, -0.92151404f, -0.91911385f, -0.91667906f, -0.91420976f, -0.91170603f, -0.90916798f, -0.90659570f,
    -0.90398929f, -0.90134885f, -0.89867447f, -0.89596625f, -0.89322430f, -0.89044872f, -0.88763962f, -0.88479710f,
    -0.88192126f, -0.87901223f, -0.87607009f, -0.87309498f, -0.87008699f, -0.86704625f, -0.86397286f, -0.86086694f,
    -0.85772861f, -0.85455799f, -0.85135519f, -0.84812034f, -0.84485357f, -0.84155498f, -0.83822471f, -0.83486287f,
    -0.83146961f, -0.82804505f, -0.82458930f, -0.82110251f, -0.81758481f, -0.81403633f, -0.81045720f, -0.80684755f,
    -0.80320753f, -0.79953727f, -0.79583690f, -0.79210658f, -0.78834643f, -0.78455660f, -0.78073723f, -0.77688847f,
    -0.77301045f, -0.76910334f, -0.76516727f, -0.76120239f, -0.75720885f, -0.75318680f, -0.74913639f, -0.74505779f,
    -0.74095113f, -0.73681657f, -0.73265427f, -0.72846439f, -0.72424708f, -0.72000251f, -0.71573083f, -0.71143220f,
    -0.70710678f, -0.70275474f, -0.69837625f, -0.69397146f, -0.68954054f, -0.68508367f, -0.68060100f, -0.67609270f,
    -0.67155895f, -0.66699992f, -0.66241578f, -0.65780669f, -0.65317284f, -0.64851440f, -0.64383154f, -0.63912444f,
    -0.63439328f, -0.62963824f, -0.62485949f, -0.62005721f, -0.61523159f, -0.61038281f, -0.60551104f, -0.60061648f,
    -0.59569930f, -0.59075970f, -0.58579786f, -0.58081396f, -0.57580819f, -0.57078075f, -0.56573181f, -0.56066158f,
    -0.55557023f, -0.55045797f, -0.54532499f, -0.54017147f, -0.53499762f, -0.52980362f, -0.52458968f, -0.51935599f,
    -0.51410274f, -0.50883014f, -0.50353838f, -0.49822767f, -0.49289819f, -0.48755016f, -0.48218377f, -0.47679923f,
    -0.47139674f, -0.46597650f, -0.46053871f, -0.45508359f, -0.44961133f, -0.44412214f, -0.43861624f, -0.43309382f,
    -0.42755509f, -0.42200027f, -0.41642956f, -0.41084317f, -0.40524131f, -0.39962420f, -0.39399204f, -0.38834505f,
    -0.38268343f, -0.37700741f, -0.37131719f, -0.36561300f, -0.35989504f, -0.35416353f, -0.34841868f, -0.34266072f,
    -0.33688985f, -0.33110631f, -0.32531029f, -0.31950203f, -0.31368174f, -0.30784964f, -0.30200595f, -0.29615089f,
    -0.29028468f, -0.28440754f, -0.27851969f, -0.27262136f, -0.26671276f, -0.26079412f, -0.25486566f, -0.24892761f,
    -0.24298018f, -0.23702361f, -0.23105811f, -0.22508391f, -0.21910124f, -0.21311032f, -0.20711138f, -0.20110463f,
    -0.19509032f, -0.18906866f, -0.18303989f, -0.17700422f, -0.17096189f, -0.16491312f, -0.15885814f, -0.15279719f,
    -0.14673047f, -0.14065824f, -0.13458071f, -0.12849811f, -0.12241068f, -0.11631863f, -0.11022221f, -0.10412163f,
    -0.09801714f, -0.09190896f, -0.08579731f, -0.07968244f, -0.07356456f, -0.06744392f, -0.06132074f, -0.05519524f,
    -0.04906767f, -0.04293826f, -0.03680722f, -0.03067480f, -0.02454123f, -0.01840673f, -0.01227154f, -0.00613588f,
    -0.00000000f,
};

/* 保留已有初始化接口。正弦表已编入 Flash，不占运行时建表时间。 */
/* 函数名  _myMath_Init()    功能  保留查表初始化接口，表已固化 */
void _myMath_Init(void)
{
}

/* 查表前保护浮点转整数。停机仍更新遥测，不能假定每次都经电流环检查。
 * 常规电角度不需要取余。异常角直接返回原非有限量，避免产生无效索引。 */
/* 函数名  _my_sinf()    功能  由弧度查表计算正弦 */
float _my_sinf(float angle_rad)
{
    float table_pos, fraction;
    int32_t index;
    if (!isfinite(angle_rad)) return angle_rad;
    table_pos = foc_reduce_angle(angle_rad) * ((float)_MATH_LUT_N / _2PI);
    index = (int32_t)table_pos;
    fraction = table_pos - (float)index;
    if (fraction < 0.0f) {
        fraction += 1.0f;
        --index;
    }
    /* 额外的末点等于第一点，可在最后一个区间直接做线性插值。 */
    index &= (_MATH_LUT_N - 1);
    return s_sin_tab[index] + fraction * (s_sin_tab[index + 1] - s_sin_tab[index]);
}

/* 函数名  _my_cosf()    功能  由弧度查表计算余弦 */
float _my_cosf(float x)
{
    return _my_sinf(x + (_PI * 0.5f));      /* cos(x) = sin(x + π/2) */
}
#endif


static uint8_t s_sampling_ready = 0u;

/* 函数名  Moto_SamplingReady()    功能  查询采样链就绪状态 */
uint8_t Moto_SamplingReady(void)
{
    return s_sampling_ready;
}

/* 只读快照。位 0..11 对应 WAKE, READY, nFAULT, CEN, MOE, ADC1, ADC2,
 * SPI1, 采样链, 电流零偏, 编码器健康, 零点标定。位 12 由协议层补急停锁存。 */
/* 函数名  Moto_HardwareFlags()    功能  汇总硬件诊断标志 */
uint32_t Moto_HardwareFlags(void)
{
    const uint32_t pins = GPIOE->IDR;
    return ((pins & GPIO_PIN_7) ? 1u : 0u) |
        ((pins & GPIO_PIN_14) ? 2u : 0u) | ((pins & GPIO_PIN_15) ? 4u : 0u) |
        ((TIM1->CR1 & TIM_CR1_CEN) ? 8u : 0u) | ((TIM1->BDTR & TIM_BDTR_MOE) ? 16u : 0u) |
        ((ADC1->CR & ADC_CR_ADEN) ? 32u : 0u) | ((ADC2->CR & ADC_CR_ADEN) ? 64u : 0u) |
        ((SPI1->CR1 & SPI_CR1_SPE) ? 128u : 0u) | (s_sampling_ready ? 256u : 0u) |
        (Moto_CurrentOffsetReady() ? 512u : 0u) | (Enc_IsHealthy() ? 1024u : 0u) |
        (M0_Param.calib_ok ? 2048u : 0u);
}

/* 彻底关闭 PWM 输出与双 ADC 注入链（仅主循环调用，确保重新校准前 ADC 处于关闭态） */
/* 函数名  Moto_StopHardwareChain()    功能  停用 PWM 并停止采样链 */
static void Moto_StopHardwareChain(void)
{
    s_sampling_ready = 0u;
    HAL_NVIC_DisableIRQ(ADC1_2_IRQn);
    VOFA_DiscardPendingSample();
    Moto_InvalidateCurrentOffset();

    TIM1->BDTR &= ~TIM_BDTR_MOE;
    PWM_Set_CCR_A(0);
    PWM_Set_CCR_B(0);
    PWM_Set_CCR_C(0);

    (void)HAL_TIM_PWM_Stop(&htim1, TIM_CHANNEL_1);
    (void)HAL_TIM_PWM_Stop(&htim1, TIM_CHANNEL_2);
    (void)HAL_TIM_PWM_Stop(&htim1, TIM_CHANNEL_3);
    (void)HAL_TIMEx_PWMN_Stop(&htim1, TIM_CHANNEL_1);
    (void)HAL_TIMEx_PWMN_Stop(&htim1, TIM_CHANNEL_2);
    (void)HAL_TIMEx_PWMN_Stop(&htim1, TIM_CHANNEL_3);
    (void)HAL_TIM_PWM_Stop(&htim1, TIM_CHANNEL_4);
    TIM1->CR1 &= ~TIM_CR1_CEN;

    /* STM32G4 双 ADC 规范：先停主 ADC1，再停从 ADC2 */
    (void)HAL_ADCEx_InjectedStop_IT(&hadc1);
    (void)HAL_ADCEx_InjectedStop(&hadc2);
    ADC1->ISR = (ADC_ISR_JEOS | ADC_ISR_JEOC);
    NVIC_ClearPendingIRQ(ADC1_2_IRQn);
}

/* 启动硬件采样链：校验驱动结果 → ADC1/2 自校准 → TIM1 三相互补 PWM → 双 ADC 注入 → 电流零偏校准。
 * 任何一步失败都彻底回滚到 MOE=0、停机态；成功也保持 moto_Stop / IDLE_Mode，绝不自启动电机。 */
/* 函数名  Moto_StartHardwareChain()    功能  按依赖顺序启动采样与定时器 */
static uint8_t Moto_StartHardwareChain(void)
{
    uint32_t start_ms;

    s_sampling_ready = 0u;
    Moto_InvalidateCurrentOffset();
    M0_Param.State = moto_Stop;
    M0_Param.Mode  = IDLE_Mode;

    /**** 三相占空比先清零，防止上电/重初始化瞬间误通电 ****/
    PWM_Set_CCR_A(0);
    PWM_Set_CCR_B(0);
    PWM_Set_CCR_C(0);

    /**** ADC 自校准（G4 上电必做，不做零点会漂几十个 LSB）****/
    g_init_step = 1u;
    if (Vofa_ProtoStopPending()) { goto init_failed; }
    if (Stspin_InitResult != HAL_OK) { goto init_failed; }
    g_init_step = 2u;
    if (HAL_ADCEx_Calibration_Start(&hadc1, ADC_SINGLE_ENDED) != HAL_OK) { goto init_failed; }
    g_init_step = 3u;
    if (HAL_ADCEx_Calibration_Start(&hadc2, ADC_SINGLE_ENDED) != HAL_OK) { goto init_failed; }

    /* 仅非 Board3 在线采样配置使用片内运放，自校准后再启动。 */
#if !HW_BOARD3_INLINE_SENSE
    HAL_OPAMP_SelfCalibrate(&hopamp1);
    HAL_OPAMP_SelfCalibrate(&hopamp2);
    HAL_OPAMP_SelfCalibrate(&hopamp3);
    HAL_OPAMP_Start(&hopamp1);
    HAL_OPAMP_Start(&hopamp2);
    HAL_OPAMP_Start(&hopamp3);
#endif

    /**** 三相互补 PWM（CHx 和 CHxN 两个都要开）****/
    g_init_step = 4u;
    if (Vofa_ProtoStopPending()) { goto init_failed; }
    TIM1->CCR4 = TIM1->ARR - 3;
    if ((HAL_TIM_PWM_Start(&htim1, TIM_CHANNEL_1) != HAL_OK) ||
        (HAL_TIM_PWM_Start(&htim1, TIM_CHANNEL_2) != HAL_OK) ||
        (HAL_TIM_PWM_Start(&htim1, TIM_CHANNEL_3) != HAL_OK) ||
        (HAL_TIMEx_PWMN_Start(&htim1, TIM_CHANNEL_1) != HAL_OK) ||
        (HAL_TIMEx_PWMN_Start(&htim1, TIM_CHANNEL_2) != HAL_OK) ||
        (HAL_TIMEx_PWMN_Start(&htim1, TIM_CHANNEL_3) != HAL_OK) ||
        (HAL_TIM_PWM_Start(&htim1, TIM_CHANNEL_4) != HAL_OK))
    {
        goto init_failed;
    }
    TIM1->CNT = 0;
    Moto_NVIC_Init();

    /* ADC1 每个注入序列只发一次 JEOS，ADC2 不开中断。 */
    g_init_step = 5u;
    if (HAL_ADCEx_InjectedStart(&hadc2) != HAL_OK) { goto init_failed; }
    g_init_step = 6u;
    if (HAL_ADCEx_InjectedStart_IT(&hadc1) != HAL_OK) { goto init_failed; }
    g_init_step = 7u;
    if (!(TIM1->CR1 & TIM_CR1_CEN) || !(TIM1->BDTR & TIM_BDTR_MOE)) { goto init_failed; }

    g_init_step = 8u;
    if (Vofa_ProtoStopPending()) { goto init_failed; }
    s_sampling_ready = 1u;
    Moto_Calib_Restart();
    start_ms = HAL_GetTick();
    while (M0_Param.State == moto_Calib)
    {
        /* 正常约 25 ms，触发链路异常时保持停机并返回通信主循环。 */
        if (Vofa_ProtoStopPending() || (HAL_GetTick() - start_ms) >= 100u) { goto init_failed; }
    }
    if (Vofa_ProtoStopPending()) { goto init_failed; }
    if (!Moto_CurrentOffsetReady())
    {
        g_init_step = 9u;
        goto init_failed;
    }

    g_init_step = 0u;
    g_stop_reason = 0u;
    M0_Param.State = moto_Stop;
    M0_Param.Mode  = IDLE_Mode;
    return 1u;

init_failed:
    Moto_StopHardwareChain();
    g_stop_reason = (g_init_step == 9u) ? 9u : 10u;
    Moto_Set_State(moto_Stop);
    M0_Param.Mode = IDLE_Mode;
    return 0u;
}

/* 受控重新初始化（仅在确认停机、满足保护条件后由用户显式触发，绝不自动运行电机） */
/* 函数名  Moto_ControlledReinit()    功能  停机后重试驱动和采样初始化 */
uint8_t Moto_ControlledReinit(void)
{
    uint8_t ok;

    if ((__get_IPSR() != 0u) || (__get_PRIMASK() != 0u) ||
        (M0_Param.State != moto_Stop) || (Vofa_ProtoStopPending() != 0u))
    {
        return 0u;
    }

    /* 若采样链已运行，必须确认停机 ISR 与 CCR=0 生效；若未运行，必须确认 MOE 与计数均关闭 */
    if (s_sampling_ready != 0u)
    {
        if (Moto_ConfirmStopped() == 0u) { return 0u; }
    }
    else
    {
        if (((TIM1->BDTR & TIM_BDTR_MOE) != 0u) || ((TIM1->CR1 & TIM_CR1_CEN) != 0u))
        {
            return 0u;
        }
    }

    /* 彻底清除所有运动目标与旧状态，防止后续误动 */
    Moto_Set_Mode(IDLE_Mode);
    M0_Param.if_target_rpm  = 0.0f;
    M0_Param.spd_target_rpm = 0.0f;
    M0_Param.Id_tgt         = 0.0f;
    M0_Param.Iq_tgt         = 0.0f;
    M0_Param.ol_w           = 0.0f;
    SMO_Reset();

    /* 先停硬件采样链再重跑 STSPIN32G4 状态机 */
    Moto_StopHardwareChain();
    HAL_Delay(2u);

    (void)Stspin_Init();
    ok = Moto_StartHardwareChain();

    /* 硬保证：无论成败都停在 IDLE / moto_Stop，禁止自动恢复电机运行 */
    M0_Param.State = moto_Stop;
    M0_Param.Mode  = IDLE_Mode;
    PWM_Set_CCR_A(0);
    PWM_Set_CCR_B(0);
    PWM_Set_CCR_C(0);

    if (ok != 0u)
    {
        Moto_Driver_Enable();
    }
    return ok;
}

/* 函数名  Moto_Init()    功能  设置默认值、加载记录并初始化电机 */
void Moto_Init(void)
{
    s_sampling_ready = 0u;
    /* 保留数学库初始化入口，正弦表已在编译期生成。 */
#if (_MATH_LUT_EN)
    _myMath_Init();
#endif

    /**** 1. 填电机参数 ****/
    M0_Param.DC   = M_4310_DC;
    M0_Param.Rs   = M_4310_Rs;
    M0_Param.Ls   = M_4310_Ls;   /* 电流 PI、解耦与观测器共用相电感 */
    M0_Param.Pole = M_4310_Pole;
    M0_Param.Ts   = 1.0f / Cur_Loop_Fre;    // 50 us
    M0_Param.ARR  = M_ARR;                  // 4249

    M0_Param.Ud = M0_Param.Uq = 0.0f;
    M0_Param.Id_tgt = M0_Param.Iq_tgt = 0.0f;
    M0_Param.ol_stage = OL_ALIGN;
    M0_Param.ol_theta = 0.0f;
    M0_Param.ol_w     = 0.0f;
    M0_Param.ol_t     = 0.0f;

    /* I/F 升频斜率必须初始化（0x69 可在线改）。 */
    M0_Param.if_acc_rpm_s = 20.0f;
    M0_Param.if_iq = 0.45f;
    M0_Param.if_align = 0.30f;
    M0_Param.pos_acc = POS_ACC_RPM_S;
    M0_Param.low_gain = SPD_LOW_GAIN;
    M0_Param.vlow_gain = SPD_VLOW_GAIN;

    M0_Param.sl_auto_en = 1u;

    /* 开环运行参数：上电取宏的默认值，运行中可由 VOFA 命令改 */
    M0_Param.ol_f_e_hz    = OL_ElecFreq_Hz;
    M0_Param.ol_accel_hz_s= OL_Accel_Hz_PerS;
    M0_Param.ol_align_i_a = OL_Align_I_A;
    M0_Param.ol_boost_v   = OL_VF_I_start_A * M_4310_Rs;
    M0_Param.ol_kvf       = OL_VF_Kvf_V_PerHz;

    /* 电流零点累加器清零（上电后第一次进 moto_Calib 要用） */
    M0_Param.ADC_offet_Ia = 0;
    M0_Param.ADC_offet_Ib = 0;

    /* 编码器运行时开关：上电取 OL_ENC_EN 的默认值，以后运行中可单独改 */
    g_enc.en = (uint8_t)(OL_ENC_EN);

    /* 先按默认带宽和电机参数计算电流 PI，之后可由有效的调参记录覆盖。 */
    Moto_Current_SetBandwidth(CUR_BW_DEF_HZ);
    M0_Param.cur_i_d    = 0.0f;
    M0_Param.cur_i_q    = 0.0f;
    M0_Param.cur_umag   = 0.0f;
    M0_Param.cur_ang_src= CUR_ANG_ENC;

    /* 速度环默认值，启动时允许由有效调参页覆盖 */
    M0_Param.spd_en     = 0u;
    M0_Param.spd_kp     = SPD_KP_DEF;
    M0_Param.spd_ki     = SPD_KI_DEF;
    M0_Param.spd_beta   = SPD_BETA_DEF;
    M0_Param.spd_ref_f  = 0.0f;
    M0_Param.spd_integ  = 0.0f;
    M0_Param.spd_target_rpm = 0.0f;
    M0_Param.spd_iq_max = SPD_IQ_MAX_A;

    /* 上电初始化观测器，切模式时保留已标定的观测偏置。 */
    M0_Param.smo_en       = 1u;      /* 只观测不闭环，0x5B 可关 */
    M0_Param.smo_zero_off = 0.0f;
    M0_Param.smo_cal_on   = 0u;
    M0_Param.smo_cal_cnt  = 0u;
    M0_Param.smo_cal_sum  = 0.0f;

    /* 速度模式的低速角度辅助，与独立位置环分开配置。 */
    M0_Param.ang_en      = ANG_EN_DEF;
    M0_Param.ang_tgt     = 0.0f;
    M0_Param.ang_kp      = ANG_KP_DEF;
    M0_Param.ang_spd_max = ANG_SPD_MAX_DEF;
    M0_Param.ang_rpm_th  = ANG_RPM_TH_DEF;
    M0_Param.ang_err     = 0.0f;
    M0_Param.spd_ref     = 0.0f;
    M0_Param.ang_on      = 0u;

    /* 独立位置模式使用自己的增益、限速与加速度 */
    M0_Param.pos_tgt  = 0.0f;
    M0_Param.pos_ref  = 0.0f;
    M0_Param.pos_kp   = POS_KP_DEF;
    M0_Param.pos_vmax = POS_VMAX_DEF;
    M0_Param.pos_err  = 0.0f;

    /* 齿槽前馈默认关闭，有效标定表与已保存配置匹配时才在 Tune_Load 恢复。
     * 表本身在 Calib_Load() 里从 Flash 读进来（读不到就保持无效）。 */
    M0_Param.cog_permille=1000;
    M0_Param.cog_delay_us=(uint16_t)(COG_COMP_DELAY_S*1e6f+0.5f);
    M0_Param.cog_en   = 0u;
    M0_Param.cog_cal  = 0u;
    M0_Param.cog_comp = 0.0f;
    /* 校准默认值（没有 Flash 数据时就用这些） */
    M0_Param.theta_off  = 0.0f;
    M0_Param.enc_dir    = 1.0f;

    M0_Param.vofa_grp   = VOFA_GRP_VF;

    /**** 读 Flash 里的校准数据，覆盖上面的默认值 ****/
    /* 先设置默认值，再尝试载入零点和方向。calib_ok 记录载入结果，不代表运行许可。 */
    M0_Param.calib_ok = Calib_Load();

    /* 旧参数页没有补偿配置。上电按关闭处理，后续由 Tune_Load 验证并恢复。 */
    M0_Param.cog_en = 0u;

    /* 启动采样链前配置编码器 SPI 和 DMA。 */
    Enc_Init();
    /* PWM 启动前在主循环初始化观测器，避免占用 20 kHz 中断。 */
    SMO_Init();
    SMO_SetParams(M0_Param.Rs, M0_Param.Ls);
    Tune_Load();

    /* 完成 ADC 和 PWM 初始化后再启动校准。 */
    (void)Moto_StartHardwareChain();
}


/*==============================================================================
 * 电流采样 + 坐标变换
 * 这个函数在 20 kHz 的 ADC 注入完成中断里被调用，一次别干太多事。
 *============================================================================*/
/* 函数名  Moto_DSP()    功能  从 ADC 原码换算母线与相电流 */
void Moto_DSP(struct Moto_Param* moto)
{
    /**** 1. 读三相电流原始码值 + 母线电压 ****/
    moto->ADC_raw_Ia = ADC_Get_I_A();
    moto->ADC_raw_Ib = ADC_Get_I_B();
    /* Board3 的 JDR2 实际是母线电压。兼容旧观察字段，但计算始终按物理量取值。
     * 三相独立采样的板卡须分别提供 ADC_Get_I_C 和 ADC_Get_VBUS。 */
    const uint32_t bus_code = ADC_Get_VBUS();
#if IC_SOURCE_DIRECT
    moto->ADC_raw_Ic = ADC_Get_I_C();
#else
    moto->ADC_raw_Ic = bus_code;
#endif
    moto->vbus_v = (float)bus_code * ADCU_2_V;

    moto->Ia = ADC_To_Ampere_G(moto->ADC_offet_Ia, moto->ADC_raw_Ia, I_SENSE_GAIN_A);
    moto->Ib = ADC_To_Ampere_G(moto->ADC_offet_Ib, moto->ADC_raw_Ib, I_SENSE_GAIN_B);
#if IC_SOURCE_DIRECT
    /* 直采 C 相（当前 IC_SOURCE_DIRECT = 0，走 Ic = −Ia−Ib 重构，
     * 本分支不参与编译；等以后恢复三电阻直采时再启用） */
    moto->Ic = ADC_To_Ampere_G(moto->ADC_offet_Ic, moto->ADC_raw_Ic, I_SENSE_GAIN_C);
#else
    /* 两相同步采样。三相无中线时 Ia+Ib+Ic=0，母线码值不能当作 C 相电流。 */
    moto->Ic = -(moto->Ia + moto->Ib);
#endif

    /**** 4. Clarke：ABC → αβ ****/
    Moto_FOC_Clark(moto);

    /**** 5. 取角度，Park：αβ → dq ****/
    moto->sin_wt = _mysin(moto->wt);
    moto->cos_wt = _mycos(moto->wt);
    Moto_FOC_Park(moto);

    /* 关于 Id/Iq 低通：**现在是有滤波的**，就在上面 Moto_FOC_Park() 里。 */
}


/*==============================================================================
 * 调制输出：dq → αβ → ABC → 零序注入 SVPWM → 写 CCR
 *============================================================================*/
/* 函数名  Moto_upDate()    功能  执行逆变换、调制并刷新三相比较值 */
void Moto_upDate(struct Moto_Param* moto)
{
    Moto_FOC_InvPark(moto);
    Moto_FOC_InvClark(moto);
    Moto_FOC_SVPWM_0(moto);

    /* 占空比以 0.5 为中心，三相电压按配置值 DC 归一化。 */
    PWM_Set_CCR_A( PWM_DutyClamp(0.5f + moto->Ua / moto->DC) * moto->ARR );
    PWM_Set_CCR_B( PWM_DutyClamp(0.5f + moto->Ub / moto->DC) * moto->ARR );
    PWM_Set_CCR_C( PWM_DutyClamp(0.5f + moto->Uc / moto->DC) * moto->ARR );
}


/*==============================================================================
 * 给 VOFA 上位的 12 个通道（VOFA_CH_NUM，按 0x31 分组切换内容）
 * VOFA 上位机里也要把"通道数"改成 12，否则帧长对不上（52 字节/帧）
 *============================================================================*/
/***********************************************************
 * 函数名  Moto_SmoStage()
 * @brief  标识组 5 当前控制路径，供上位机分段评估滑模观测效果
 * @return 50 停机或校零，51 强拖，52 观测角接管，53 编码器角对照，
 *         54 观测关闭，55 其他运行模式。编号避开旧版 CH6 鉴相电压范围。
 * @note   接管只表示控制器已选用观测角，不保证估计误差满足要求。
 ***********************************************************/
static uint8_t Moto_SmoStage(void)
{
    if (M0_Param.State != moto_Start) { return 50u; }
    if (!M0_Param.smo_en) { return 54u; }
    if (M0_Param.Mode == IF_Mode || M0_Param.Mode == SL_Speed_Mode)
    {
        if (M0_Param.cur_ang_src == CUR_ANG_SMO) { return 52u; }
        if (M0_Param.cur_ang_src == CUR_ANG_OL) { return 51u; }
    }
    if (M0_Param.cur_ang_src == CUR_ANG_ENC &&
        (M0_Param.Mode == Current_Mode || M0_Param.Mode == Speed_Mode ||
         M0_Param.Mode == Position_Mode || M0_Param.Mode == MIT_Mode))
    {
        return 53u;
    }
    return 55u;
}

/* 组装当前 VOFA 分组的 12 路浮点快照（供 ISR 正常波形与主循环独立心跳共用） */
/* 函数名  Moto_VOFA_BuildFrame()    功能  按组号填充 CH0～CH11 */
void Moto_VOFA_BuildFrame(float *ch)
{
    float th_enc;
    float rpm_dir;

    th_enc  = Enc_MechRadDir(M0_Param.enc_dir);
    rpm_dir = g_enc.rpm * M0_Param.enc_dir;

    switch (M0_Param.vofa_grp)
    {
    /* ── 组0：V/F 开环 —— 看压频关系、电流大小、对齐准不准 ── */
    case VOFA_GRP_VF:
    default:
        ch[0]  = M0_Param.ol_f_e_hz;        /* 目标电频率 Hz */
        ch[1]  = M0_Param.n_cmd_rpm;        /* 设定转速 rpm */
        ch[2]  = rpm_dir;                   /* 实测转速 rpm（已对齐电角度方向） */
        ch[3]  = M0_Param.wt;               /* 开环电角度 rad */
        ch[4]  = M0_Param.Ia;
        ch[5]  = M0_Param.Ib;
        ch[6]  = M0_Param.Ic;
        ch[7]  = M0_Param.Id;               /* Park 变换后的 d 轴电流（A） */
        ch[8]  = M0_Param.Iq;               /* Park 变换后的 q 轴电流（A） */
        ch[9]  = M0_Param.Uq;               /* V/F 直接给的电压 */
        ch[10] = M0_Param.cur_umag;         /* 实际电压矢量模长 */
        ch[11] = (float)M0_Param.ol_stage;  /* 0=ALIGN 1=RAMP 2=RUN */
        break;

    /* ── 组1：I/F 开环 —— 看强拖跟不跟、能不能切 SMO ── */
    case VOFA_GRP_IF:
        ch[0]  = M0_Param.if_target_rpm;    /* 目标转速 rpm */
        ch[1]  = rpm_dir;                   /* 实测转速 rpm */
        ch[2]  = M0_Param.if_iq;            /* q 轴电流指令 A */
        ch[3]  = M0_Param.Iq;               /* q 轴实际电流 A */
        ch[4]  = M0_Param.Id;               /* d 轴（应接近 0） */
        ch[5]  = M0_Param.wt;               /* 开环电角度 rad */
        ch[6]  = Moto_EncTheta();           /* 编码器电角度 rad（对比用） */
        ch[7]  = SMO.E_mag;                 /* 反电势幅值 V（切 SMO 判据） */
        ch[8]  = SMO.n_rpm;                 /* 观测转速 n̂ rpm */
        ch[9]  = M0_Param.cur_umag;         /* 电压矢量模长 V */
        ch[10] = M0_Param.if_acc_rpm_s;     /* 升频斜率 rpm/s */
        ch[11] = (float)M0_Param.State;
        break;

    /* ── 组2：电流环整定 ── */
    case VOFA_GRP_CUR:
        ch[0]  = M0_Param.Id;
        ch[1]  = M0_Param.Iq;
        ch[2]  = M0_Param.Id_tgt;
        ch[3]  = M0_Param.Iq_tgt;
        ch[4]  = M0_Param.Ud;
        ch[5]  = M0_Param.Uq;
        ch[6]  = M0_Param.cur_umag;
        ch[7]  = M0_Param.cur_kp;
        ch[8]  = M0_Param.cur_ki;
        ch[9]  = M0_Param.Ia;
        ch[10] = M0_Param.Ib;
        ch[11] = M0_Param.Ic;
        break;

    /* ── 组3：速度环整定 ── */
    case VOFA_GRP_SPD:
        ch[0]  = M0_Param.spd_target_rpm;   /* 用户目标 */
        ch[1]  = rpm_dir;                   /* 实测 */
        ch[2]  = M0_Param.spd_ref;          /* 实际用的目标（含角度环输出） */
        ch[3]  = M0_Param.Iq_tgt;           /* 速度环输出 */
        ch[4]  = M0_Param.Iq;               /* 电流环实际 */
        ch[5]  = M0_Param.spd_integ;
        ch[6]  = M0_Param.spd_kp;
        ch[7]  = M0_Param.spd_ki;
        ch[8]  = M0_Param.cur_umag;
        ch[9]  = M0_Param.spd_iq_max;
        ch[10] = (float)M0_Param.spd_en;
        ch[11] = Enc_GetLpfFc();
        break;

    /* ── 组4：位置环整定 ── */
    case VOFA_GRP_POS:
        ch[0]  = M0_Param.pos_tgt;          /* 目标机械角 rad */
        ch[1]  = M0_Param.pos_ref;          /* 斜坡后目标 rad */
        ch[2]  = th_enc;                    /* 实测机械角 rad */
        ch[3]  = M0_Param.pos_err;          /* 位置误差 rad */
        ch[4]  = M0_Param.spd_ref;          /* 速度目标 rpm */
        ch[5]  = rpm_dir;
        ch[6]  = M0_Param.Iq;
        ch[7]  = M0_Param.cur_umag;
        ch[8]  = M0_Param.pos_kp;
        ch[9]  = M0_Param.pos_vmax;
        ch[10] = (float)M0_Param.Mode;
        ch[11] = (float)M0_Param.State;
        break;

    /* ── 组5：IF→SMO 无感速度环 ── */
    case VOFA_GRP_SL:
    {
        const uint8_t stage = Moto_SmoStage();
        /* 短时丢帧允许控制环外推，但精度统计只使用本拍实际收到的编码器码值。 */
        const uint8_t valid = (uint8_t)(M0_Param.calib_ok && Enc_IsHealthy() &&
                                        g_enc.missed == 0u);
        /* 观测角扣除静态零偏。交接对齐量仅作用于换相角，不能混入观测精度测量。
         * 始终从本拍编码器原码独立计算电角，禁止用闭环后的 Park 角作参考。
         * 无效值使用范围外有限数，避免 JustFloat 的非数值帧尾歧义。 */
        ch[0]  = foc_wrap_2pi(SMO.theta_e - M0_Param.smo_zero_off);
        ch[1]  = valid ? Moto_EncTheta() : -1.0f;
        ch[2]  = (valid && stage >= 51u && stage <= 53u)
               ? foc_wrap_pi(ch[0] - ch[1]) : -4.0f;
        ch[3]  = SMO.n_rpm;                 /* 观测转速 n̂ */
        ch[4]  = rpm_dir;                   /* 编码器实测 */
        ch[5]  = SMO.E_mag;                 /* 反电势幅值 V */
        ch[6]  = (float)stage;              /* 控制路径，见 Moto_SmoStage() */
        ch[7]  = SMO.lock_quality;          /* 滤波后的归一化鉴相误差 */
        ch[8]  = (float)SMO.reacq_cnt;      /* 重捕获计数，供外层组合判据使用 */
        ch[9]  = g_sl_align_off;            /* 切换瞬间的相位对齐量 rad */
        ch[10] = g_sl_spd_ref;              /* 速度斜坡当前值 rpm */
        ch[11] = g_sl_auto_dbg;             /* 窗口满足率 0～100%，不可用时为 −1 */
        break;
    }

    /* ── 组6：校准模式（电角度零点 + 方向）── */
    case VOFA_GRP_CALIB:
        ch[0]  = M0_Param.theta_off;        /* 电角度零点 rad */
        ch[1]  = M0_Param.enc_dir;          /* 编码器方向 ±1 */
        ch[2]  = (float)M0_Param.calib_ok;  /* 当前校准有效标志，亦可由命令设定 */
        ch[3]  = (float)VOFA_CalibResult;   /* 共享结果码。自动零点标定进度 11～18，成功 1，失败 20～24。 */
        ch[4]  = th_enc;                    /* 实测机械角 rad */
        ch[5]  = M0_Param.wt;               /* 命令电角度 rad */
        ch[6]  = foc_wrap_pi(Moto_EncTheta() - M0_Param.wt);  /* 角差：标定时应恒定 = theta_off */
        ch[7]  = M0_Param.Id;
        ch[8]  = M0_Param.Iq;
        ch[9]  = M0_Param.cur_kp;
        ch[10] = (float)M0_Param.Mode;
        ch[11] = (float)M0_Param.State;
        break;

    /* ── 组7：齿槽标定模式 ── */
    case VOFA_GRP_COG:
        ch[0]  = (float)VOFA_CogState;      /* COG_ST_* 状态机 */
        ch[1]  = (float)VOFA_CogBad;        /* 作废 bin 数（FAIL 时看） */
        ch[2]  = VOFA_CogRaw;               /* 采点阶段实时保持电流 A */
        ch[3]  = VOFA_CogAmp;               /* 标出的补偿峰值 A */
        ch[4]  = M0_Param.cog_comp;         /* 本拍实际加出去的补偿 A */
        ch[5]  = (float)Cog_Bin();          /* 当前 bin 号 0~1023 */
        ch[6]  = (float)Cog_BinsCovered();  /* 已采到样本的 bin 数 */
        ch[7]  = (float)Cog_Raw();          /* 当前表项原始 int8 */
        ch[8]  = M0_Param.pos_err;          /* 位置保持误差 rad */
        ch[9]  = rpm_dir;
        ch[10] = M0_Param.Iq;
        ch[11] = M0_Param.cog_hold_iq;      /* 标定期间 Iq 垫底 A */
        break;

    /* 组 11 使用连续多圈角度（度），组 4 继续按单圈弧度上报。 */
    /* 组 13 仅观察，不改变角度源。编码器无效时用负阶段码标记，避免极值撑大纵轴。 */
    case VOFA_GRP_HANDOFF:
        ch[0]  = M0_Param.if_target_rpm;
        ch[1]  = rpm_dir;
        ch[2]  = SMO.n_rpm;
        ch[3]  = g_sl_spd_ref;
        ch[4]  = M0_Param.Id;
        ch[5]  = M0_Param.Iq;
        ch[6]  = g_sl_id_ref_a;
        ch[7]  = M0_Param.iq_applied_ref;
        ch[8]  = M0_Param.spd_integ;
        ch[9]  = g_sl_align_off;
        ch[10] = Moto_SL_TorqueCurrent();
        ch[11] = (M0_Param.calib_ok && Enc_IsHealthy() && !g_enc.missed ? 1.0f : -1.0f) * Moto_SL_Stage();
        break;

    case VOFA_GRP_MIT:
        ch[0] = M0_Param.mit.target_rad;
        ch[1] = M0_Param.mit.position_rad;
        ch[2] = M0_Param.mit.target_rad_s;
        ch[3] = M0_Param.mit.speed_rad_s;
        ch[4] = M0_Param.mit.kp;
        ch[5] = M0_Param.mit.kd;
        ch[6] = M0_Param.mit.ff_nm;
        ch[7] = M0_Param.mit.request_nm;
        ch[8] = M0_Param.Mode == MIT_Mode ? M0_Param.Iq_tgt : 0.0f;
        ch[9] = M0_Param.Iq;
        ch[10] = M0_Param.mit.kt;
        ch[11] = (float)M0_Param.mit.phase;
        break;

    case VOFA_GRP_SERVO:
        ch[0] = M0_Param.servo.goal;
        ch[1] = M0_Param.servo.ref;
        ch[2] = M0_Param.servo.meas;
        ch[3] = ch[1]-ch[2];
        ch[4] = ch[0]-ch[2];
        ch[5] = M0_Param.servo.velocity;
        ch[6] = M0_Param.servo.accel;
        ch[7] = M0_Param.spd_ref;
        ch[8] = rpm_dir - ((M0_Param.servo.fit & 1u) && g_enc.fit_ready &&
                g_enc.fit_dir == M0_Param.enc_dir ? g_enc.fit_delta : 0);
        ch[9] = M0_Param.iq_applied_ref;
        ch[10] = M0_Param.Iq;
        ch[11] = (float)M0_Param.servo.phase;
        break;
    case VOFA_GRP_ENCFIT:
    {
        uint8_t ready = (uint8_t)(g_enc.fit_ready && g_enc.fit_dir == M0_Param.enc_dir);
        float e = ready ? g_enc.fit_error : 0.0f;
        ch[0] = M0_Param.spd_target_rpm;
        ch[1] = th_enc;
        ch[2] = foc_wrap_2pi(th_enc-e);
        ch[3] = g_enc.rpm_raw * M0_Param.enc_dir;
        ch[4] = rpm_dir;
        ch[5] = rpm_dir - (ready ? g_enc.fit_delta : 0.0f);
        ch[6] = e * (180.0f / 3.14159265f);
        ch[7] = M0_Param.Iq;
        ch[8] = (float)(ready && g_enc.fit_on);
        ch[9] = (float)M0_Param.Mode;
        ch[10] = (float)M0_Param.State;
        ch[11] = (float)g_enc.raw;
        break;
    }
    case VOFA_GRP_COMPARE:
        ch[0]  = M0_Param.spd_target_rpm;
        ch[1]  = rpm_dir;
        ch[2]  = th_enc;
        ch[3]  = M0_Param.Iq_tgt;
        ch[4]  = M0_Param.Iq;
        ch[5]  = M0_Param.cog_comp;
        ch[6]  = (float)(M0_Param.cog_en || BENCH_COG_ACTIVE(M0_Param));
        ch[7]  = (float)Cog_IsValid();
        ch[8]  = g_enc.rpm_raw * M0_Param.enc_dir;
        ch[9]  = M0_Param.iq_applied_ref;
        ch[10] = (float)Moto_Current_GetDamping();
        ch[11] = (float)g_enc.raw;
        break;

    case VOFA_GRP_IDENTIFY:
        ch[0]  = IDN_dbg_st;                /* 辨识阶段 0=RES 1=IND 2=ENC 3=DONE 4=FAIL */
        ch[1]  = (float)VOFA_CalibResult;   /* 辨识结果码 10=进行中 11=成功 12=中止 13=失败 */
        ch[2]  = M0_Param.Id;               /* d 轴实测电流 A */
        ch[3]  = M0_Param.Iq;               /* q 轴实测电流 A */
        ch[4]  = M0_Param.Ud;               /* d 轴激励电压 V */
        ch[5]  = M0_Param.Uq;               /* q 轴激励电压 V */
        ch[6]  = M0_Param.Rs;               /* 相电阻 Rs Ω */
        ch[7]  = M0_Param.Ls * 1000.0f;     /* 相电感 Ls mH */
        ch[8]  = IDN_dbg_i1;                /* 电阻第一工作点电压 V1 V */
        ch[9]  = IDN_dbg_i2;                /* 电阻第二工作点电压 V2 V */
        ch[10] = IDN_dbg_iref;              /* 电感稳态基准电流 i_ref A */
        ch[11] = IDN_dbg_lscnt;             /* 电感采样计数 0~30 */
        break;
    }
}

/* 函数名  Moto_VOFA_Update()    功能  按上报分频决定是否构建快照 */
void Moto_VOFA_Update(void)
{
    float ch[VOFA_CH_NUM];

    /* 按需组帧：非上报拍或发送缓冲忙时直接跳过 12 路通道计算和 memcpy */
    if ((g_init_step != 0u) || (VOFA_NeedFrame() == 0u))
    {
        return;
    }

    Moto_VOFA_BuildFrame(ch);
    VOFA_PushNow(ch);
}


/*==============================================================================
 * 状态 / 模式设置
 *============================================================================*/
volatile uint8_t g_stop_reason = 0u;    /* 失能原因码，见 Moto.h 的说明 */

/* 函数名  Moto_Set_State()    功能  更新运行状态 */
void Moto_Set_State(enum Moto_State x)
{
    if (x == moto_Stop)
    {
        enum Moto_State previous = M0_Param.State;
        M0_Param.State = moto_Stop;
        if (M0_Param.smo_cal_on) { VOFA_CalibResult = 44u; }
        M0_Param.smo_cal_on = 0u;
        M0_Param.sweep_tick = M0_Param.sweep_stable = 0;
        PWM_Set_CCR_A(0);
        PWM_Set_CCR_B(0);
        PWM_Set_CCR_C(0);
        if (M0_Param.Mode == MIT_Mode)
        {
            M0_Param.mit.ticks_left = 0u;
            M0_Param.mit.request_nm = 0.0f;
            if (M0_Param.mit.phase < MIT_EXPIRED)
            {
                M0_Param.mit.phase = (g_stop_reason == 8u) ? MIT_FAULT : MIT_IDLE;
            }
        }
        if (previous != moto_Stop)
        {
            if (g_stop_reason == 0u) { g_stop_reason = 7u; }
            if (M0_Param.Mode == IF_Mode || M0_Param.Mode == SL_Speed_Mode)
            {
                /* 用户停机与保护停机共用，禁止下次使能沿用旧窗口、速度和观测角。 */
                Moto_SL_Reset();
                M0_Param.cur_ang_src = CUR_ANG_OL;
                M0_Param.if_target_rpm = 0.0f;
                M0_Param.spd_target_rpm = 0.0f;
                Moto_OpenLoop_Reset();
                SMO_Reset();
            }
            Moto_Current_Reset();
            M0_Param.Id_tgt = 0.0f;
            M0_Param.Iq_tgt = 0.0f;
            if ((previous == moto_Start) && (M0_Param.Mode == Position_Mode))
            {
                Moto_Position_Reset();
                M0_Param.pos_ref = Enc_MechRadDir(M0_Param.enc_dir);
                M0_Param.pos_tgt = M0_Param.pos_ref;
                M0_Param.pos_err = 0.0f;
            }
            M0_Param.ol_w = 0.0f;
            M0_Param.spd_integ = 0.0f;
            M0_Param.spd_ref = 0.0f;
            M0_Param.spd_ref_f = 0.0f;
            g_spd_div = 0u;
        }
        return;
    }

    if ((x == moto_Start) &&
        ((M0_Param.State == moto_Calib) || (Moto_SamplingReady() == 0u) ||
         (Moto_CurrentOffsetReady() == 0u) || (Vofa_ProtoStopPending() != 0u)))
    {
        return;
    }
    if (x == moto_Start) { Moto_SL_OnStart(); }
    g_stop_reason = 0u;
    Enc_MechFiltered_Reset();
    M0_Param.State = x;
}

/* 函数名  Moto_Set_Mode()    功能  停机并重置切换模式所需的控制状态 */
void Moto_Set_Mode(enum Moto_Mode x)
{
    /* ① 先强制失能（必须在改 Mode 和清外环之前！）：
     *    防止运行中切模式时，20 kHz ISR 恰好在中间打断，
     *    看到"State=Start + 新 Mode + 未清完的旧状态/旧角度源"而误跑一拍。 */
    if (M0_Param.State != moto_Stop) { g_stop_reason = 4u; }   /* 切模式导致失能 */
    Moto_Set_State(moto_Stop);

    /* ② 切模式也要丢弃待机时为旧模式预装的电流目标。 */
    M0_Param.Id_tgt = 0.0f;
    M0_Param.Iq_tgt = 0.0f;
    M0_Param.spd_integ = 0.0f;
    M0_Param.pos_err   = 0.0f;
    M0_Param.cog_comp  = 0.0f;
    M0_Param.ang_on    = 0u;
    M0_Param.spd_ref   = 0.0f;
    M0_Param.spd_ref_f = 0.0f;
    M0_Param.smo_cal_on  = 0u;
    M0_Param.smo_cal_cnt = 0u;
    M0_Param.smo_cal_sum = 0.0f;

    /* 目标角/位置目标钉在当前转子位置（防切入瞬间拉飞） */
    M0_Param.ang_tgt  = Enc_MechRadDir(M0_Param.enc_dir);
    if (x != Position_Mode)
    {
        M0_Param.pos_ref = M0_Param.ang_tgt;
    }

    /* 角度源跟着模式走 */
    if ((x == Speed_Mode) || (x == Position_Mode) || (x == MIT_Mode))
    {
        M0_Param.cur_ang_src = CUR_ANG_ENC;
    }
    else if ((x == IF_Mode) || (x == SL_Speed_Mode))
    {
        M0_Param.cur_ang_src = CUR_ANG_OL;
    }

    /* ③ 最后写入新模式（此时电机已处于 moto_Stop，须显式发 0x01 使能才启动） */
    M0_Param.servo.pending = 0;
    M0_Param.mit.phase = MIT_IDLE;
    M0_Param.Mode = x;
}


/* 函数名  Moto_Current_SetBandwidth()
 * @brief 按【目标带宽】直接设定电流环 PI（极点零点对消法） */
void Moto_Current_SetBandwidth(float fc_hz)
{
    float kp, ki;
    fc_hz = _myClamp(fc_hz, CUR_BW_MIN_HZ, CUR_BW_MAX_HZ);
    foc_current_pi_tune(fc_hz, M0_Param.Ls, M0_Param.Rs, M0_Param.Ts, &kp, &ki);
    M0_Param.cur_bw = fc_hz;
    M0_Param.cur_kp = kp;
    M0_Param.cur_ki = ki;
}


/*==============================================================================
 * 坐标变换
 * 下面几个都是标准的等幅值 Clarke / Park，和参考工程一致，已逐条核对过。
 *============================================================================*/

/* Clarke：ABC → αβ */
/* 函数名  Moto_FOC_Clark()    功能  将相电流转换为 αβ 分量 */
void Moto_FOC_Clark(struct Moto_Param* foc)
{
    float al, be;
    foc_clarke(foc->Ia, foc->Ib, foc->Ic, &al, &be);
    foc->Ialpha = al;
    foc->Ibeta  = be;
}

/* Park：αβ → dq */
/* 函数名  Moto_FOC_Park()    功能  计算 d、q 轴电流 */
void Moto_FOC_Park(struct Moto_Param* foc)
{
    float d, q;
    foc_park(foc->Ialpha, foc->Ibeta, foc->sin_wt, foc->cos_wt, &d, &q);
    foc->Id = d;
    foc->Iq = q;
}

/* 逆 Park：dq → αβ */
/* 函数名  Moto_FOC_InvPark()    功能  将 dq 电压投影到 αβ 轴 */
void Moto_FOC_InvPark(struct Moto_Param* foc)
{
    float al, be;
    foc_inv_park(foc->Ud, foc->Uq, foc->sin_wt, foc->cos_wt, &al, &be);
    foc->Ualpha = al;
    foc->Ubeta  = be;
}

/* 逆 Clarke：αβ → ABC */
/* 函数名  Moto_FOC_InvClark()    功能  将 αβ 电压还原为三相电压 */
void Moto_FOC_InvClark(struct Moto_Param* foc)
{
    float a, b, c;
    foc_inv_clarke(foc->Ualpha, foc->Ubeta, &a, &b, &c);
    foc->Ua = a;
    foc->Ub = b;
    foc->Uc = c;
}

/* SVPWM：min-max 零序注入 */
/* 函数名  Moto_FOC_SVPWM_0()    功能  为三相电压叠加共模偏置 */
void Moto_FOC_SVPWM_0(struct Moto_Param* foc)
{
    float a = foc->Ua, b = foc->Ub, c = foc->Uc;
    foc_svpwm(&a, &b, &c);
    foc->Ua = a;
    foc->Ub = b;
    foc->Uc = c;
}
