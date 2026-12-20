#include "boot_param.h"
#include "boot_flash.h"
#include "stm32g4xx_hal.h"
#include <string.h>

/* RAM 缓存：上电读一次，之后都从这里取，避免反复读 Flash */
static BootParam_t s_param;
static uint8_t     s_init_done = 0u;

/* 前 16 字节参与 CRC（magic / fw_len / fw_crc / flags） */
#define PARAM_CRC_LEN   (16u)


static void param_set_default(BootParam_t *p)
{
    memset(p, 0, sizeof(BootParam_t));
    p->magic = BOOT_PARAM_MAGIC;
    p->flags = 0u;
    p->crc   = BootCrc32_Calc((uint32_t)(uintptr_t)&p->magic, PARAM_CRC_LEN);
}


/*==============================================================================
 *  读取
 *============================================================================*/
int BootParam_Init(void)
{
    const BootParam_t *flash = (const BootParam_t *)PARAM_BASE_ADDR;
    uint32_t crc;

    /* 直接从 Flash 拷到 RAM（结构体对齐、volatile 都不用操心） */
    memcpy(&s_param, (const void *)flash, sizeof(BootParam_t));
    s_init_done = 1u;

    if (s_param.magic != BOOT_PARAM_MAGIC)
    {
        param_set_default(&s_param);
        return 0;
    }

    /* CRC 覆盖前 16 字节，防止"擦完还没写完就断电"留下半个结构体 */
    crc = BootCrc32_Calc((uint32_t)(uintptr_t)&s_param.magic, PARAM_CRC_LEN);
    if (crc != s_param.crc)
    {
        param_set_default(&s_param);
        return 0;
    }

    return 1;
}


const BootParam_t *BootParam_Get(void)
{
    if (s_init_done == 0u) { (void)BootParam_Init(); }
    return &s_param;
}


/*==============================================================================
 *  写入
 *============================================================================*/
int BootParam_Save(const BootParam_t *p)
{
    int r;

    if (p == NULL) { return BOOT_ERR_PARAM; }

    /* 先拷进 RAM 缓存，再算 CRC（CRC 覆盖的是将要写下去的那份） */
    memcpy(&s_param, p, sizeof(BootParam_t));
    s_param.magic = BOOT_PARAM_MAGIC;
    s_param.crc   = BootCrc32_Calc((uint32_t)(uintptr_t)&s_param.magic, PARAM_CRC_LEN);

    /* 擦这一页（2 KB）—— 参数区只有这一个页，不会被别人用到 */
    r = BootFlash_EraseParamPage();
    if (r != BOOT_OK) { return r; }

    /* 32 字节 = 4 个双字，正好对齐，不用补 0xFF */
    r = BootFlash_WriteRaw(PARAM_BASE_ADDR,
                           (const uint8_t *)&s_param,
                           (uint32_t)sizeof(BootParam_t));
    if (r != BOOT_OK) { return r; }

    /* 回读校验：写失败在 Flash 上是很常见的（电源抖动、未擦干净） */
    {
        uint32_t crc = BootCrc32_Calc(PARAM_BASE_ADDR, PARAM_CRC_LEN);
        if (crc != s_param.crc) { return BOOT_ERR_VERIFY; }
    }

    return BOOT_OK;
}


/*==============================================================================
 *  升级标志
 *============================================================================*/
int BootParam_SetUpgradeFlag(uint32_t fw_len, uint32_t fw_crc)
{
    BootParam_t p;

    memcpy(&p, BootParam_Get(), sizeof(BootParam_t));
    p.fw_len = fw_len;
    p.fw_crc = fw_crc;
    p.flags |= BOOT_PARAM_FLAG_UPG;

    return BootParam_Save(&p);
}


int BootParam_CommitFw(uint32_t fw_len, uint32_t fw_crc)
{
    BootParam_t p;

    memcpy(&p, BootParam_Get(), sizeof(BootParam_t));
    p.fw_len  = fw_len;
    p.fw_crc  = fw_crc;
    p.flags  &= ~BOOT_PARAM_FLAG_UPG;      /* 升级完成，清请求位 */

    return BootParam_Save(&p);
}


int BootParam_ClearUpgradeFlag(void)
{
    BootParam_t p;

    if (s_init_done == 0u) { (void)BootParam_Init(); }

    /* 已经是 0 就别写了 —— 每次写都要擦一整页，没必要 */
    if ((s_param.flags & BOOT_PARAM_FLAG_UPG) == 0u) { return BOOT_OK; }

    memcpy(&p, &s_param, sizeof(BootParam_t));
    p.flags &= ~BOOT_PARAM_FLAG_UPG;

    return BootParam_Save(&p);
}


uint32_t BootParam_HasUpgradeFlag(void)
{
    if (s_init_done == 0u) { (void)BootParam_Init(); }
    return ((s_param.flags & BOOT_PARAM_FLAG_UPG) != 0u) ? 1u : 0u;
}
