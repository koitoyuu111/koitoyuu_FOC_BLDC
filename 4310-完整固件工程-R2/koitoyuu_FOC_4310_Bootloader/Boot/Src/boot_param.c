/*============================================================================
 * 文件    boot_param.c    升级参数记录
 *
 * 函数索引
 *   param_set_default()                在 RAM 建立默认记录
 *   BootParam_Init()                   读取并检查升级参数页
 *   BootParam_Get()                    返回当前记录缓存
 *   BootParam_Save()                   重写参数页并回读检查
 *   BootParam_SetUpgradeFlag()         设置升级请求位
 *   BootParam_CommitFw()               记录镜像长度、校验值并清请求
 *   BootParam_ClearUpgradeFlag()       清除已置位的请求
 *   BootParam_HasUpgradeFlag()         查询是否存在升级请求
 ============================================================================*/

#include "boot_param.h"
#include "boot_flash.h"
#include "stm32g4xx_hal.h"
#include <string.h>

/* RAM 缓存：上电读一次，之后都从这里取，避免反复读 Flash */
static BootParam_t s_param;
static uint8_t     s_init_done = 0u;

/* 前 16 字节参与 CRC（magic / fw_len / fw_crc / flags） */
#define PARAM_CRC_LEN   (16u)


/* 函数名  param_set_default()    功能  在 RAM 建立默认记录 */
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
/* 函数名  BootParam_Init()    功能  读取并检查升级参数页 */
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


/* 函数名  BootParam_Get()    功能  返回当前记录缓存 */
const BootParam_t *BootParam_Get(void)
{
    if (s_init_done == 0u) { (void)BootParam_Init(); }
    return &s_param;
}


/*==============================================================================
 *  写入
 *============================================================================*/
/* 函数名  BootParam_Save()    功能  重写参数页并回读检查 */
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
/* 函数名  BootParam_SetUpgradeFlag()    功能  设置升级请求位 */
int BootParam_SetUpgradeFlag(uint32_t fw_len, uint32_t fw_crc)
{
    BootParam_t p;

    memcpy(&p, BootParam_Get(), sizeof(BootParam_t));
    p.fw_len = fw_len;
    p.fw_crc = fw_crc;
    p.flags |= BOOT_PARAM_FLAG_UPG;

    return BootParam_Save(&p);
}


/* 函数名  BootParam_CommitFw()    功能  记录镜像长度、校验值并清请求 */
int BootParam_CommitFw(uint32_t fw_len, uint32_t fw_crc)
{
    BootParam_t p;

    memcpy(&p, BootParam_Get(), sizeof(BootParam_t));
    p.fw_len  = fw_len;
    p.fw_crc  = fw_crc;
    p.flags  &= ~BOOT_PARAM_FLAG_UPG;      /* 升级完成，清请求位 */

    return BootParam_Save(&p);
}


/* 函数名  BootParam_ClearUpgradeFlag()    功能  清除已置位的请求 */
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


/* 函数名  BootParam_HasUpgradeFlag()    功能  查询是否存在升级请求 */
uint32_t BootParam_HasUpgradeFlag(void)
{
    if (s_init_done == 0u) { (void)BootParam_Init(); }
    return ((s_param.flags & BOOT_PARAM_FLAG_UPG) != 0u) ? 1u : 0u;
}
