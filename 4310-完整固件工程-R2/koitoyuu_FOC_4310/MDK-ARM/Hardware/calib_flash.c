/*============================================================================
 * 文件    calib_flash.c    校准页与齿槽表
 *
 * 函数索引
 *   Calib_CheckSum()                   计算主记录的累加和
 *   Calib_FlashWrite()                 确认停机并重写共享页
 *   Calib_IsValid()                    检查主记录魔数、版本和校验和
 *   Calib_Load()                       载入方向、零点并检查齿槽表
 *   Calib_Save()                       保存两份记录并回读核对
 *   Calib_Erase()                      擦除整个共享页
 *   Cog_Load()                         拷贝并验证齿槽记录
 *   Cog_CheckSum()                     跳过校验字段计算表校验和
 *   Cog_IsValid()                      检查 RAM 中的齿槽有效标志
 *   Cog_Erase()                        将表置为无效并保留校准记录
 ============================================================================*/

/* calib_flash.c  校准与齿槽共用 Flash 第 63 页，页首为 Calib_Data，偏移 0x040 为 Cog_Data。
 * Calib_Save 整页擦写并核对两份数据。Calib_Erase 擦整页，Cog_Erase 只将齿槽表置为无效再重写。 */

#include "Calib.h"
#include "Moto.h"
#include <string.h>

/* 齿槽表（RAM 镜像，定义在 calib_cog.c） */
extern Cog_Data g_cog;



/* 一、校验和 */
/* 函数名  Calib_CheckSum()    功能  计算主记录的累加和 */
static uint32_t Calib_CheckSum(const Calib_Data* d)
{
    const uint32_t* w = (const uint32_t*)d;
    uint32_t        s = 0u;
    uint32_t        i;
    const uint32_t  n = (uint32_t)(offsetof(Calib_Data, sum) / sizeof(uint32_t));

    for (i = 0u; i < n; i++)
    {
        s += w[i];
    }
    return s;
}



/* 二、底层：擦一页 + 写 32 字节 */
/* 函数名  Calib_FlashWrite()    功能  确认停机并重写共享页 */
static uint8_t Calib_FlashWrite(const Calib_Data* d)
{
    FLASH_EraseInitTypeDef erase   = {0};
    uint32_t               pageerr = 0u;
    const uint64_t* src     = (const uint64_t*)d;
    uint32_t               i;
    uint32_t               n;
    uint8_t                ok      = 1u;

    if (Moto_ConfirmStopped() == 0u) { return 0u; }
    HAL_FLASH_Unlock();
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS);

    /* 1. 擦页 ---- */
    erase.TypeErase = FLASH_TYPEERASE_PAGES;
    erase.Banks     = FLASH_BANK_1;
    erase.Page      = (CALIB_FLASH_ADDR - FLASH_BASE) / CALIB_FLASH_PAGE_SIZE;
    erase.NbPages   = 1u;

    if (HAL_FLASHEx_Erase(&erase, &pageerr) != HAL_OK)
    {
        ok = 0u;
    }

    /* 2. 按双字写 Calib_Data ---- */
    n = (uint32_t)(sizeof(Calib_Data) / sizeof(uint64_t));
    for (i = 0u; (i < n) && (ok != 0u); i++)
    {
        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_DOUBLEWORD,
                              CALIB_FLASH_ADDR + (i * sizeof(uint64_t)),
                              src[i]) != HAL_OK)
        {
            ok = 0u;
        }
    }

    /* ---- 3.  接着写齿槽前馈表（加）----
     * 必须和 Calib_Data 一起写：Flash 只能整页擦，分开写会把对方擦掉。
     * 两段都是 8 字节的整数倍（Calib 32、Cog 1048）→ 双字编程对齐 ✓
     * 表没标过时 g_cog.magic 对不上，写下去也无害（读回来会判无效）。 */
    if (ok != 0u)
    {
        src = (const uint64_t*)&g_cog;
        n   = (uint32_t)(sizeof(Cog_Data) / sizeof(uint64_t));

        for (i = 0u; (i < n) && (ok != 0u); i++)
        {
            if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_DOUBLEWORD,
                                  CALIB_FLASH_ADDR + COG_FLASH_OFFSET + (i * sizeof(uint64_t)),
                                  src[i]) != HAL_OK)
            {
                ok = 0u;
            }
        }
    }

    HAL_FLASH_Lock();
    return ok;
}



/*==============================================================================
 * 三、对外接口
 *============================================================================*/

/***********************************************************
* 函数名  Calib_IsValid()
 * @brief  Flash 里有没有有效的校准数据（只判断，不加载）
***********************************************************/
uint8_t Calib_IsValid(void)
{
    const Calib_Data* rd = (const Calib_Data*)CALIB_FLASH_ADDR;

    if (rd->magic   != CALIB_MAGIC)        { return 0u; }   /* 擦除后是全 0xFF */
    if (rd->version != CALIB_VERSION)      { return 0u; }   /* 结构版本对不上   */
    if (rd->sum     != Calib_CheckSum(rd)) { return 0u; }   /* 写了一半 / 坏了  */

    return 1u;
}



/* 函数名  Calib_Load()
 * @brief 校验主记录后恢复方向和电角度零点，并独立校验齿槽表。 */
uint8_t Calib_Load(void)
{
    const Calib_Data* rd = (const Calib_Data*)CALIB_FLASH_ADDR;

    if (Calib_IsValid() == 0u)
    {
        return 0u;
    }

    /* 零点 / 方向：直接取，这两个必须掉电记住 */
    M0_Param.theta_off = rd->theta_off;
    M0_Param.enc_dir   = rd->enc_dir;

    /* 顺带把齿槽前馈表也读进来（加）。
     * 表和 Calib_Data 在同一页里，用同一个魔数体系各自校验；
     * 读不到就保持"表无效"，补偿自动关闭，不影响基础功能。 */
    Cog_Load();

    /* 校准页的 PI 字段只保留存档，加载时不覆写运行增益。 */

    return 1u;
}



/* 函数名  Calib_Save()
 * @brief 生成校准记录，连同 RAM 齿槽表一起写入并逐字节回读比对。 */
uint8_t Calib_Save(void)
{
    Calib_Data        d;
    const Calib_Data* rd;

    d.magic     = CALIB_MAGIC;
    d.version   = CALIB_VERSION;
    d.theta_off = M0_Param.theta_off;
    d.enc_dir   = M0_Param.enc_dir;
    d.cur_kp    = M0_Param.cur_kp;
    d.cur_ki    = M0_Param.cur_ki;
    d.sum       = Calib_CheckSum(&d);       /* 注意：sum 要在填充完其它字段之后再算 */
    d.reserved  = 0xA5A5A5A5u;

    if (Calib_FlashWrite(&d) == 0u)
    {
        return 0u;
    }

    /* 回读校验：不只信 HAL 的返回值，真读回来比一遍 ---- */
    rd = (const Calib_Data*)CALIB_FLASH_ADDR;
    if ((memcmp(rd, &d, sizeof(d)) != 0) ||
        (memcmp((const void*)(CALIB_FLASH_ADDR + COG_FLASH_OFFSET), &g_cog, sizeof(g_cog)) != 0))
    {
        return 0u;
    }

    return 1u;
}



/* 函数名  Calib_Erase()
 * @brief 擦除校准和齿槽共用页。函数本身不清 RAM 镜像。 */
uint8_t Calib_Erase(void)
{
    FLASH_EraseInitTypeDef erase   = {0};
    uint32_t               pageerr = 0u;
    uint8_t                ok;

    if (Moto_ConfirmStopped() == 0u) { return 0u; }
    HAL_FLASH_Unlock();
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS);

    erase.TypeErase = FLASH_TYPEERASE_PAGES;
    erase.Banks     = FLASH_BANK_1;
    erase.Page      = (CALIB_FLASH_ADDR - FLASH_BASE) / CALIB_FLASH_PAGE_SIZE;
    erase.NbPages   = 1u;

    ok = (HAL_FLASHEx_Erase(&erase, &pageerr) == HAL_OK) ? 1u : 0u;

    HAL_FLASH_Lock();
    return ok;
}



/* 齿槽前馈表的加载、校验与单独失效处理。 */

/***********************************************************
* 函数名  Cog_Load()
 * @brief  从 Flash 读齿槽表（Calib_Load 里调；也可命令重读）
***********************************************************/
void Cog_Load(void)
{
    const Cog_Data* rd = (const Cog_Data*)(CALIB_FLASH_ADDR + COG_FLASH_OFFSET);

    /* 先整体拷进 RAM（后面查表就只用 RAM） */
    g_cog = *rd;

    if (g_cog.magic != COG_MAGIC)   { g_cog.flags = 0u; return; }
    if (g_cog.n     != COG_N)       { g_cog.flags = 0u; return; }

    /* 校验和：覆盖整个结构体（含 512 字节 tab[]），跳过 sum 字段本身 */
    if (Cog_CheckSum(&g_cog) != g_cog.sum) { g_cog.flags = 0u; return; }

    g_cog.flags = 1u;
}



/***********************************************************
* 函数名  Cog_CheckSum()
 * @brief  算齿槽表的校验和（覆盖整表 tab[COG_N]，跳过 sum 字段自身）
***********************************************************/
uint32_t Cog_CheckSum(const Cog_Data* d)
{
    const uint32_t* w        = (const uint32_t*)d;
    uint32_t        s        = 0u;
    uint32_t        i;
    const uint32_t  n        = (uint32_t)(sizeof(Cog_Data) / sizeof(uint32_t));
    const uint32_t  sum_idx  = (uint32_t)(offsetof(Cog_Data, sum) / sizeof(uint32_t));

    for (i = 0u; i < n; i++)
    {
        if (i != sum_idx)
        {
            s += w[i];
        }
    }
    return s;
}



/***********************************************************
* 函数名  Cog_IsValid()
 * @brief  表有效？
***********************************************************/
uint8_t Cog_IsValid(void)
{
    return ((g_cog.magic == COG_MAGIC) && ((g_cog.flags & 1u) != 0u)) ? 1u : 0u;
}



/* 函数名  Cog_Erase()    功能  将表置为无效并保留校准记录 */
uint8_t Cog_Erase(void)
{
    uint32_t i;

    if ((M0_Param.State != moto_Stop) || (M0_Param.calib_ok == 0u) || (Cog_AutoBusy() != 0u))
    {
        return 0u;  /* 标定进行中不许擦：① 擦了白擦（CALC 收尾会重写整表） */
    }

    g_cog.magic = 0u;                           /* 魔数清掉 = 无效 */
    g_cog.flags = 0u;
    g_cog.n     = COG_N;
    g_cog.lsb_a = 0.0f;
    g_cog.amp_a = 0.0f;
    for (i = 0u; i < COG_N; i++) { g_cog.tab[i] = 0; }
    g_cog.sum = Cog_CheckSum(&g_cog);

    return Calib_Save();                        /* 整页重写 */
}
