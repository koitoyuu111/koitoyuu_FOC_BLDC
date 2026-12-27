/*============================================================================
 * 文件    ota.c    应用侧升级请求
 *
 * 函数索引
 *   ota_crc32()                        计算字节序列的 CRC32
 *   ota_param_crc()                    计算参数记录前 16 字节的校验值
 *   Ota_BoardStop()                    关闭板级电机输出
 *   Ota_SetFlag()                      保留镜像信息并写入升级标志
 *   Ota_HasUpgradeFlag()               校验参数记录并读取请求位
 *   Ota_Request()                      停机并在写入成功后复位
 *   Ota_Poll()                         在主循环消费升级请求
 ============================================================================*/

#include "ota.h"

#include <string.h>

/* ============================================================================
 *  编译器差异
 * ==========================================================================*/
#if   defined(__CC_ARM)
  #define OTA_WEAK      __weak
#elif defined(__GNUC__)
  #define OTA_WEAK      __attribute__((weak))
#else
  #define OTA_WEAK
#endif


/* ============================================================================
 *  变量组
 * ==========================================================================*/
Ota_Stat_t g_ota = { OTA_OK, 0u };

volatile uint8_t g_ota_req = 0u;


/* ============================================================================
 *  CRC32（半字节查表，16 项 = 64 B，比 256 项省 960 B）
 *  多项式 0xEDB88320（反射），与 zlib.crc32 / 以太网 CRC32 一致。
 *  ⚠ 这张表必须与 Bootloader 的 boot_flash.c 完全相同，否则 CRC 对不上。
 * ==========================================================================*/
static const uint32_t s_crc_tab16[16] =
{
    0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu,
    0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
    0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
    0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu
};

/* 函数名  ota_crc32()    功能  计算字节序列的 CRC32 */
static uint32_t ota_crc32(uint32_t crc, const uint8_t *p, uint32_t n)
{
    while (n-- != 0u)
    {
        crc ^= *p++;
        crc  = (crc >> 4) ^ s_crc_tab16[crc & 0x0Fu];
        crc  = (crc >> 4) ^ s_crc_tab16[crc & 0x0Fu];
    }
    return crc;
}

/* 参数前 16 字节（magic..flags）的 CRC32 */
/* 函数名  ota_param_crc()    功能  计算参数记录前 16 字节的校验值 */
static uint32_t ota_param_crc(const Ota_Param_t *p)
{
    return ota_crc32(0xFFFFFFFFu, (const uint8_t *)p, 16u) ^ 0xFFFFFFFFu;
}


/* ============================================================================
 *  板级停机（默认实现，换工程可重定义覆盖）
 * ==========================================================================*/
/* 函数名  Ota_BoardStop()    功能  关闭板级电机输出 */
OTA_WEAK void Ota_BoardStop(void)
{
    /* 断开六路 PWM + 关主输出（MOE=0 让输出进空闲态） */
    TIM1->CCER  = 0u;
    TIM1->BDTR &= ~TIM_BDTR_MOE;
}


/* ============================================================================
 *  写"请求升级"标志
 * ==========================================================================*/
/* 函数名  Ota_SetFlag()    功能  保留镜像信息并写入升级标志 */
int Ota_SetFlag(void)
{
    FLASH_EraseInitTypeDef e;
    Ota_Param_t p;
    uint32_t    err = 0u;
    uint32_t    i;
    uint32_t    primask;
    int         ret = OTA_OK;

    /* ---- 1. 读旧参数：保留 fw_len / fw_crc（万一之前升过级）---- */
    memcpy(&p, (const void *)OTA_PARAM_ADDR, sizeof(Ota_Param_t));

    if ((p.magic != OTA_PARAM_MAGIC) || (ota_param_crc(&p) != p.crc))
    {
        /* 参数区是空的或坏了，重建一份 */
        memset(&p, 0, sizeof(p));
        p.magic = OTA_PARAM_MAGIC;
    }

    p.flags |= OTA_FLAG_UPG;
    p.crc    = ota_param_crc(&p);

    /* ---- 2. Flash 操作期间关中断 ----
     * 擦写时 CPU 从 Flash 取指会被总线停住，此时来中断只会被延迟；
     * 更麻烦的是 HAL 内部时序被打断。整体关掉最稳。 */
    primask = __get_PRIMASK();
    __disable_irq();

    /* ---- 3. 擦参数页 ---- */
    e.TypeErase = FLASH_TYPEERASE_PAGES;
    e.Banks     = FLASH_BANK_1;
    e.Page      = (OTA_PARAM_ADDR - OTA_FLASH_BASE) / OTA_FLASH_PAGE;   /* = 56 */
    e.NbPages   = 1u;

    HAL_FLASH_Unlock();
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS);

    if (HAL_FLASHEx_Erase(&e, &err) != HAL_OK)
    {
        ret = OTA_ERR_ERASE;
        goto done;
    }

    /* ---- 4. 写 32 字节 = 4 个双字（G431 编程粒度）---- */
    for (i = 0u; i < sizeof(Ota_Param_t); i += 8u)
    {
        const uint8_t *b = ((const uint8_t *)&p) + i;
        uint64_t dw = (uint64_t)b[0]
                    | ((uint64_t)b[1] << 8)
                    | ((uint64_t)b[2] << 16)
                    | ((uint64_t)b[3] << 24)
                    | ((uint64_t)b[4] << 32)
                    | ((uint64_t)b[5] << 40)
                    | ((uint64_t)b[6] << 48)
                    | ((uint64_t)b[7] << 56);

        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_DOUBLEWORD,
                              OTA_PARAM_ADDR + i, dw) != HAL_OK)
        {
            ret = OTA_ERR_WRITE;
            goto done;
        }
    }

    /* ---- 5. 回读校验（防半写）---- */
    if ((ota_crc32(0xFFFFFFFFu, (const uint8_t *)OTA_PARAM_ADDR, 16u) ^ 0xFFFFFFFFu) != p.crc)
    {
        ret = OTA_ERR_VERIFY;
    }

done:
    HAL_FLASH_Lock();
    __set_PRIMASK(primask);         /* 恢复调用前的中断状态 */

    g_ota.last_err = ret;
    if (ret == OTA_OK) { g_ota.count++; }

    return ret;
}


/* ============================================================================
 *  读一次参数区：是否已有"请求升级"标志
 * ==========================================================================*/
/* 函数名  Ota_HasUpgradeFlag()    功能  校验参数记录并读取请求位 */
int Ota_HasUpgradeFlag(void)
{
    Ota_Param_t p;

    memcpy(&p, (const void *)OTA_PARAM_ADDR, sizeof(Ota_Param_t));

    if ((p.magic != OTA_PARAM_MAGIC) || (ota_param_crc(&p) != p.crc)) { return 0; }

    return ((p.flags & OTA_FLAG_UPG) != 0u) ? 1 : 0;
}


/* ============================================================================
 *  请求升级：停机 → 写标志 → 延时 → 复位
 * ==========================================================================*/
/* 函数名  Ota_Request()    功能  停机并在写入成功后复位 */
void Ota_Request(void)
{
    /* 1. 先停机，别让电机带电进 OTA */
    Ota_BoardStop();

    /* 2. 等栅极真正关断（自举电容放电、下桥关断） */
    for (volatile uint32_t d = 0u; d < 200000u; d++) { }

    /* 写标志失败时留在 App，错误码保存在 g_ota.last_err。 */
    if (Ota_SetFlag() != OTA_OK) { return; }

    /* 4. 等 Flash 写完、串口应答发完 */
    HAL_Delay(50);

    NVIC_SystemReset();

    for (;;) { }                    /* 不会到这里 */
}


/* ============================================================================
 *  主循环
 * ==========================================================================*/
/* 函数名  Ota_Poll()    功能  在主循环消费升级请求 */
void Ota_Poll(void)
{
    if (g_ota_req == 0u) { return; }

    g_ota_req = 0u;
    Ota_Request();                  /* 失败时返回，新的升级尝试需再次提交请求。 */
}
