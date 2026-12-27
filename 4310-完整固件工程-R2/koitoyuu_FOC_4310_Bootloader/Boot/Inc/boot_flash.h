#ifndef __BOOT_FLASH_H_
#define __BOOT_FLASH_H_

/* boot_flash.h  STM32G431 的 Flash 边界，以下地址均含首尾。
 * 0x08000000～0x08005FFF 为引导程序，0x08006000～0x0801BFFF 为 App。
 * 第 56 页为升级参数。第 57～63 页留给应用，其中 59～60 为编码器拟合，61～62 为调参，63 为校准与齿槽。 */

#include <stdint.h>

/* ---- 地址与容量 ---- */
#define BOOT_BASE_ADDR      (0x08000000u)
#define BOOT_MAX_SIZE       (24u * 1024u)                       /* 24 KB */

#define APP_BASE_ADDR       (0x08006000u)
#define APP_END_ADDR        (0x0801C000u)
#define APP_MAX_SIZE        (APP_END_ADDR - APP_BASE_ADDR)      /* 88 KiB，结束地址 APP_END_ADDR 不计入。 */

#define PARAM_BASE_ADDR     (0x0801C000u)
#define PARAM_SIZE          (2u * 1024u)                        /* ★ 只占第 56 页。再往后 0x0801C800~0x08020000
                                                                 *   是 App 校准页（第 57~63 页），boot 不许碰。
                                                                 *   BootFlash_WriteRaw 的边界检查按这个值判。 */

#define BOOT_FLASH_PAGE     (2048u)                             /* G431 每页 2 KB（原 FLASH_PAGE_SIZE，改名避免和 HAL 冲突）*/
#define FLASH_DW_SIZE       (8u)                                /* 双字编程粒度 */

/* ---- 返回值（统一用 int，0 = 成功，负 = 错误码）---- */
#define BOOT_OK             (0)
#define BOOT_ERR_PARAM      (-1)    /* 参数非法（长度越界 / 未对齐） */
#define BOOT_ERR_ERASE      (-2)    /* 擦除失败 */
#define BOOT_ERR_WRITE      (-3)    /* 编程失败 */
#define BOOT_ERR_VERIFY     (-4)    /* 回读校验失败 */

/***********************************************************
* @brief  擦除整个 App 区（按需擦到 fw_len 覆盖的最后一个整页）
* @param  fw_len  固件实际长度（字节），0 表示擦满整个 App 区（87.5 KB / 44 页）
* @return BOOT_OK / BOOT_ERR_*
*
*  ⚠ 只擦"固件覆盖到的页"，比擦满整个 App 区快很多：
*    60 KB 固件 = 30 页 = 约 0.6 秒；擦满 44 页 = 约 1 秒。
*  ⚠ 必须从 APP_BASE_ADDR 开始擦，不能跳页 —— 中间留洞的话，
*    以后跳到 App 会跑到未擦除的旧代码里。
***********************************************************/
int BootFlash_EraseApp(uint32_t fw_len);

/***********************************************************
* @brief  写数据到 App 区（内部按双字拼装，不足补 0xFF）
* @param  addr  目标地址，必须 8 字节对齐，且在 App 区内
* @param  buf   源数据
* @param  len   长度（字节），不要求 8 的倍数
* @return BOOT_OK / BOOT_ERR_*
*
*  ⚠ G431 只能按双字编程，所以末尾不足 8 字节的要补 0xFF 再写。
*    补的 0xFF 不影响 CRC（CRC 只算 len 个字节）。
***********************************************************/
int BootFlash_Write(uint32_t addr, const uint8_t *buf, uint32_t len);

/***********************************************************
* @brief  增量 CRC32（多项式 0xEDB88320，标准 ZIP/以太网 CRC）
* @param  crc  上一次的结果，首次传 0xFFFFFFFF
* @return 更新后的 crc（最终结果要再异或 0xFFFFFFFF）
*
*  ★ 为什么用 CRC32 而不是简单累加和：
*    累加和对"字节顺序颠倒""两块互换"完全不敏感，而 Flash 编程错误
*    恰恰常表现为整块错位。CRC32 能抓住。
*  ★ 上位机必须用同一个多项式和同样的初值/终值处理，否则永远校验不过。
***********************************************************/
uint32_t BootCrc32_Update(uint32_t crc, const uint8_t *buf, uint32_t len);

/***********************************************************
* @brief  直接对 Flash 里的内容算 CRC32（用于回读校验）
* @param  addr  起始地址（App 区内）
* @param  len   长度
* @return CRC32 值（已做终值异或）
***********************************************************/
uint32_t BootCrc32_Calc(uint32_t addr, uint32_t len);

/* @brief 判断 App 是否可跳转。检查初始栈、复位向量和 Thumb 位，有固件长度记录时还校验长度与 CRC32。 */
uint8_t BootApp_RejectReason(void);
int BootApp_IsValid(void);

/***********************************************************
* @brief  擦除参数区那一页（0x0801C000，第 56 页，2 KB）
* @return BOOT_OK / BOOT_ERR_*
*
*  ⚠ 单独开一个函数而不是复用 EraseApp，是为了让调用点一眼看出
*    "这里擦的是参数区不是 App 区"—— 擦错区在 OTA 里是灾难级错误。
***********************************************************/
int BootFlash_EraseParamPage(void);

/* @brief 写入升级参数页。addr 须按 8 字节对齐，写入范围受 PARAM_BASE_ADDR 和 PARAM_SIZE 限制。
 * 末尾不满双字时补 0xFF。返回 BOOT_OK 或 BOOT_ERR_*。 */
int BootFlash_WriteRaw(uint32_t addr, const uint8_t *buf, uint32_t len);

#endif /* __BOOT_FLASH_H_ */
