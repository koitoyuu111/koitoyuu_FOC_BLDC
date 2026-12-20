#ifndef __OTA_H_
#define __OTA_H_

/* ============================================================================
 *  OTA 入口（App 侧）
 *
 *  做一件事：收到升级命令 → 停机 → 在 Flash 参数页写"请求升级"标志 → 复位。
 *  复位后 bootloader 看到标志就留在 OTA 模式，由上位机重新发固件。
 *
 *  ⚠ 不直接跳 0x08000000：App 的时钟/外设/中断还活着，bootloader 以为自己在
 *    冷启动，会在初始化时和残留状态打架。走一次真复位最干净。
 *
 *  依赖：HAL Flash 驱动（stm32g4xx_hal_flash.c / _ex.c）
 * ==========================================================================*/

#include "main.h"

/* ============================================================================
 *  一、Flash 布局 —— ⚠ 必须与 Bootloader 的 boot_param.h / boot_flash.c 完全一致
 * ==========================================================================*/
#define OTA_FLASH_BASE      (0x08000000u)   /* Flash 起始 */
#define OTA_FLASH_PAGE      (2048u)         /* 页大小（G431 = 2 KB） */

#define OTA_APP_BASE        (0x08006000u)   /* App 起始 = 第 12 页（前 24 KB 给 bootloader） */
#define OTA_PARAM_ADDR      (0x0801C000u)   /* 参数页 = 第 56 页，一页独占 */

/* 参数区格式（32 字节，4 个双字，正好对齐 G431 编程粒度） */
#define OTA_PARAM_MAGIC     (0x4F544147u)   /* "OTAG" */
#define OTA_FLAG_UPG        (0x00000001u)   /* bit0 = 请求升级 */
#define OTA_PARAM_SIZE      (32u)

/* 参数结构：必须与 Bootloader 的 BootParam_t 逐字段对应 */
typedef struct
{
    uint32_t magic;         /* OTA_PARAM_MAGIC，否则整块视为无效 */
    uint32_t fw_len;        /* 记录的固件长度（字节） */
    uint32_t fw_crc;        /* 记录的固件 CRC32 */
    uint32_t flags;         /* bit0 = 请求升级 */
    uint32_t crc;           /* 上面 16 字节的 CRC32（防半写） */
    uint32_t reserved[3];   /* 补到 32 字节 */
} Ota_Param_t;

/* 编译期自检：参数区必须落在页边界上，否则擦一页会连带别的数据 */
#if ((OTA_PARAM_ADDR - OTA_FLASH_BASE) % OTA_FLASH_PAGE) != 0
#error "OTA_PARAM_ADDR 必须落在 Flash 页边界上"
#endif

#if ((OTA_APP_BASE - OTA_FLASH_BASE) % OTA_FLASH_PAGE) != 0
#error "OTA_APP_BASE 必须落在 Flash 页边界上"
#endif

#if (OTA_PARAM_ADDR <= OTA_APP_BASE)
#error "参数区必须在 App 区之后"
#endif

/* ============================================================================
 *  二、结果码
 * ==========================================================================*/
#define OTA_OK              (0)
#define OTA_ERR_ERASE       (-1)    /* 擦参数页失败 */
#define OTA_ERR_WRITE       (-2)    /* 写双字失败 */
#define OTA_ERR_VERIFY      (-3)    /* 回读 CRC 对不上 */

/* ============================================================================
 *  三、变量组
 * ==========================================================================*/
typedef struct
{
    volatile int32_t last_err;      /* 最近一次写标志的结果（OTA_OK / OTA_ERR_*） */
    volatile uint32_t count;        /* 累计写过几次标志 */
} Ota_Stat_t;

extern Ota_Stat_t g_ota;

/* USB 中断置 1，主循环消费（不要在中断里直接做停机/复位） */
extern volatile uint8_t g_ota_req;

/* ============================================================================
 *  四、接口
 * ==========================================================================*/

/* 只写"请求升级"标志，不复位（调试 / 分步验证用）。返回 OTA_OK / OTA_ERR_* */
int  Ota_SetFlag(void);

/* 请求升级：停机 → 写标志 → 延时 → 复位。**不返回** */
void Ota_Request(void);

/* 主循环调用：检查 g_ota_req，有请求就执行（不返回） */
void Ota_Poll(void);

/* 读一次参数区，判断是否已有有效的"请求升级"标志（调试用，不写） */
int  Ota_HasUpgradeFlag(void);

/* 板级停机：断开六路 PWM + 关主输出。
 * 默认实现针对 TIM1；换工程时在新文件里重定义同名函数即可覆盖（__weak）。 */
void Ota_BoardStop(void);

#endif /* __OTA_H_ */
