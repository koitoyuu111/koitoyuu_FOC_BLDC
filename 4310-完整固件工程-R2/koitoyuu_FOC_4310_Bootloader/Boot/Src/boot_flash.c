/*============================================================================
 * 文件    boot_flash.c    引导程序的 Flash 访问
 *
 * 函数索引
 *   BootFlash_EraseApp()               按固件长度擦除 App 页
 *   BootFlash_Write()                  按双字写入应用区
 *   BootCrc32_Update()                 增量更新 CRC32
 *   BootCrc32_Calc()                   计算指定存储区的 CRC32
 *   BootApp_RejectReason()             检查向量与可用镜像记录并返回拒绝原因
 *   BootApp_IsValid()                  判断应用是否可跳转
 *   BootFlash_EraseParamPage()         擦除第 56 页
 *   BootFlash_WriteRaw()               向升级参数页写入数据
 ============================================================================*/

#include "boot_flash.h"
#include "boot_param.h"
#include "stm32g4xx_hal.h"
#include <string.h>

/***********************************************************
*  说明：这里用 HAL 的 Flash API，不直接写寄存器。
*    · G431 单 Bank，`FLASH_EraseInitTypeDef.Banks` 固定 FLASH_BANK_1
*    · 页号 = (地址 − 0x08000000) / 2048，App 起始 = 第 12 页
*    · 编程必须 8 字节对齐、双字粒度、目标必须已擦成 0xFF
***********************************************************/

/* 反射 CRC32 使用 16 项查找表，每个字节先处理低四位，再处理高四位。 */
static const uint32_t s_crc_tab16[16] =
{
    0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu,
    0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
    0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
    0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu
};


/*==============================================================================
 *  擦除 App 区
 *============================================================================*/
/* 函数名  BootFlash_EraseApp()    功能  按固件长度擦除 App 页 */
int BootFlash_EraseApp(uint32_t fw_len)
{
    FLASH_EraseInitTypeDef e;
    uint32_t err = 0u;
    uint32_t pages;

    if (fw_len == 0u)          { fw_len = APP_MAX_SIZE; }   /* 0 = 全擦 */
    if (fw_len > APP_MAX_SIZE) { return BOOT_ERR_PARAM; }

    /* 向上取整到整页：固件 58 KB → 29 页 */
    pages = (fw_len + BOOT_FLASH_PAGE - 1u) / BOOT_FLASH_PAGE;
    if (pages == 0u) { return BOOT_ERR_PARAM; }

    e.TypeErase = FLASH_TYPEERASE_PAGES;
    e.Banks     = FLASH_BANK_1;
    e.Page      = (APP_BASE_ADDR - BOOT_BASE_ADDR) / BOOT_FLASH_PAGE;  /* = 12（0x6000/0x800）*/
    e.NbPages   = pages;

    HAL_FLASH_Unlock();
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS);
    if (HAL_FLASHEx_Erase(&e, &err) != HAL_OK)
    {
        HAL_FLASH_Lock();
        return BOOT_ERR_ERASE;
    }
    HAL_FLASH_Lock();

    return BOOT_OK;
}


/*==============================================================================
 *  写入 App 区（内部按双字拼装）
 *============================================================================*/
/* 函数名  BootFlash_Write()    功能  按双字写入应用区 */
int BootFlash_Write(uint32_t addr, const uint8_t *buf, uint32_t len)
{
    uint32_t i;

    if (buf == NULL)                              { return BOOT_ERR_PARAM; }
    if (len == 0u)                                { return BOOT_OK; }
    if ((addr & (FLASH_DW_SIZE - 1u)) != 0u)      { return BOOT_ERR_PARAM; }  /* 必须 8 对齐 */
    if (addr < APP_BASE_ADDR)                     { return BOOT_ERR_PARAM; }
    if ((addr + len) > APP_END_ADDR)              { return BOOT_ERR_PARAM; }

    HAL_FLASH_Unlock();
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS);

    for (i = 0u; i < len; i += FLASH_DW_SIZE)
    {
        uint8_t  tmp[8];
        uint64_t dw = 0u;
        uint32_t n  = len - i;

        if (n >= FLASH_DW_SIZE)
        {
            memcpy(tmp, &buf[i], FLASH_DW_SIZE);
        }
        else
        {
            /* 末尾不足双字：补 0xFF（Flash 擦除态），这样不会破坏已写内容 */
            memset(tmp, 0xFF, FLASH_DW_SIZE);
            memcpy(tmp, &buf[i], n);
        }

        /* 小端拼成 64 bit，和 Flash 里的字节序一致 */
        dw  = (uint64_t)tmp[0]
            | ((uint64_t)tmp[1] << 8)
            | ((uint64_t)tmp[2] << 16)
            | ((uint64_t)tmp[3] << 24)
            | ((uint64_t)tmp[4] << 32)
            | ((uint64_t)tmp[5] << 40)
            | ((uint64_t)tmp[6] << 48)
            | ((uint64_t)tmp[7] << 56);

        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_DOUBLEWORD,
                              addr + i, dw) != HAL_OK)
        {
            HAL_FLASH_Lock();
            return BOOT_ERR_WRITE;
        }
    }

    HAL_FLASH_Lock();
    return BOOT_OK;
}


/*==============================================================================
 *  CRC32
 *============================================================================*/
/* 函数名  BootCrc32_Update()    功能  增量更新 CRC32 */
uint32_t BootCrc32_Update(uint32_t crc, const uint8_t *buf, uint32_t len)
{
    if (buf == NULL) { return crc; }

    while (len-- != 0u)
    {
        crc ^= (uint32_t)(*buf++);
        crc  = (crc >> 4) ^ s_crc_tab16[crc & 0x0Fu];   /* 低 4 位 */
        crc  = (crc >> 4) ^ s_crc_tab16[crc & 0x0Fu];   /* 高 4 位 */
    }
    return crc;
}

/* 函数名  BootCrc32_Calc()    功能  计算指定存储区的 CRC32 */
uint32_t BootCrc32_Calc(uint32_t addr, uint32_t len)
{
    uint32_t crc = BootCrc32_Update(0xFFFFFFFFu, (const uint8_t *)addr, len);
    return crc ^ 0xFFFFFFFFu;                            /* 标准终值异或 */
}


/*==============================================================================
 *  App 合法性判断
 *============================================================================*/
/* 函数名  BootApp_RejectReason()    功能  检查向量与可用镜像记录并返回拒绝原因 */
uint8_t BootApp_RejectReason(void)
{
    /* 前两个字就是 Cortex-M 的向量表前两项 */
    const uint32_t sp = *(volatile const uint32_t *)(APP_BASE_ADDR + 0u);
    const uint32_t pc = *(volatile const uint32_t *)(APP_BASE_ADDR + 4u);

    /* ① 栈顶必须落在 RAM 内：G431 有 32 KB SRAM，0x20000000 ~ 0x20007FFF，
     *    栈顶指向"栈的最高地址"，所以允许等于末尾 +1（= 0x20008000） */
    if ((sp <  0x20000000u) || (sp > 0x20008000u)) { return 1u; }

    /* ② 复位向量必须落在 App 区内 */
    if ((pc <  APP_BASE_ADDR) || (pc >= APP_END_ADDR)) { return 2u; }

    /* ③ 必须是 Thumb（bit0 = 1），否则跳过去立刻 HardFault */
    if ((pc & 1u) == 0u) { return 3u; }

    /* ④ 若参数区记录了经 OTA 烧录的固件长度和 CRC32，则启动前整片回读校验，
     *    防止写到一半断电的半成品 App 通过向量表检查后 HardFault 变半砖。
     *    (SWD 直接烧录调试时参数区 fw_len=0，仍按向量表放行。) */
    {
        const BootParam_t *p = BootParam_Get();
        if ((p->magic == BOOT_PARAM_MAGIC) && (p->fw_len > 0u))
        {
            if (p->fw_len > APP_MAX_SIZE) { return 4u; }
            if (BootCrc32_Calc(APP_BASE_ADDR, p->fw_len) != p->fw_crc) { return 5u; }
        }
    }

    return 0u;
}

/* 函数名  BootApp_IsValid()    功能  判断应用是否可跳转 */
int BootApp_IsValid(void)
{
    return BootApp_RejectReason() == 0u;
}


/*==============================================================================
 *  擦参数区（单独一页）
 *============================================================================*/
/* 函数名  BootFlash_EraseParamPage()    功能  擦除第 56 页 */
int BootFlash_EraseParamPage(void)
{
    FLASH_EraseInitTypeDef e;
    uint32_t err = 0u;

    e.TypeErase = FLASH_TYPEERASE_PAGES;
    e.Banks     = FLASH_BANK_1;
    e.Page      = (PARAM_BASE_ADDR - BOOT_BASE_ADDR) / BOOT_FLASH_PAGE;  /* = 56 */
    e.NbPages   = 1u;

    HAL_FLASH_Unlock();
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS);
    if (HAL_FLASHEx_Erase(&e, &err) != HAL_OK)
    {
        HAL_FLASH_Lock();
        return BOOT_ERR_ERASE;
    }
    HAL_FLASH_Lock();

    return BOOT_OK;
}


/* 写升级参数页，按双字编程。 */
/* 函数名  BootFlash_WriteRaw()    功能  向升级参数页写入数据 */
int BootFlash_WriteRaw(uint32_t addr, const uint8_t *buf, uint32_t len)
{
    uint32_t i;

    if (buf == NULL)                              { return BOOT_ERR_PARAM; }
    if (len == 0u)                                { return BOOT_OK; }
    if ((addr & (FLASH_DW_SIZE - 1u)) != 0u)      { return BOOT_ERR_PARAM; }
    /* 参数写入仅允许落在第 56 页，应用镜像由 BootFlash_Write 处理。 */
    if (addr < PARAM_BASE_ADDR)                   { return BOOT_ERR_PARAM; }
    if ((addr + len) > (PARAM_BASE_ADDR + PARAM_SIZE)) { return BOOT_ERR_PARAM; }

    HAL_FLASH_Unlock();
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS);

    for (i = 0u; i < len; i += FLASH_DW_SIZE)
    {
        uint8_t  tmp[8];
        uint64_t dw = 0u;
        uint32_t n  = len - i;

        if (n >= FLASH_DW_SIZE) { memcpy(tmp, &buf[i], FLASH_DW_SIZE); }
        else
        {
            memset(tmp, 0xFF, FLASH_DW_SIZE);
            memcpy(tmp, &buf[i], n);
        }

        dw  = (uint64_t)tmp[0]
            | ((uint64_t)tmp[1] << 8)
            | ((uint64_t)tmp[2] << 16)
            | ((uint64_t)tmp[3] << 24)
            | ((uint64_t)tmp[4] << 32)
            | ((uint64_t)tmp[5] << 40)
            | ((uint64_t)tmp[6] << 48)
            | ((uint64_t)tmp[7] << 56);

        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_DOUBLEWORD, addr + i, dw) != HAL_OK)
        {
            HAL_FLASH_Lock();
            return BOOT_ERR_WRITE;
        }
    }

    HAL_FLASH_Lock();
    return BOOT_OK;
}
