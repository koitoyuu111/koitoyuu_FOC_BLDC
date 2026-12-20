#ifndef __BOOT_FLASH_H_
#define __BOOT_FLASH_H_

/***********************************************************
*  Bootloader —— Flash 底层（擦 / 写 / 校验 / App 合法性）
*
*  【芯片事实】STM32G431VB
*    · Flash 128 KB，地址 0x08000000 ~ 0x0801FFFF
*    · 单 Bank（无 Bank2），页大小 **2 KB**
*    · 编程粒度 **双字 = 64 bit**（一次必须写 8 字节，且写前必须是 0xFF）
*    · 擦除粒度 页（2 KB）
*
*  【分区】
*      0x08000000 ─ 0x08006000   Bootloader   24 KB   ← 本工程，永不擦
*      0x08006000 ─ 0x0801C000   App          88 KB   ← Keil IROM1 起始必须改成这个
*      0x0801C000 ─ 0x0801C800   参数区        2 KB   （升级标志 + 固件长度 + CRC，第 56 页）
*      0x0801C800 ─ 0x08020000   App 校准区   14 KB   （第 57~63 页，归 App 的 Calib.c 用）
*                                                      · 0x0801F800 是 Calib_Data + 齿槽表所在页
*                                                      · boot 只碰第 56 页，**绝不擦/写这一段**
*
*  【为什么参数区单独占一页】升级标志要能在掉电后保留，且不能和 App 共用页
*    （擦 App 时会把同页的标志一起擦掉）。0x0801C000 起正好是页边界。
*
*  【为什么 PARAM_SIZE 只能是 2 KB】原来写成 16 KB，名义上把 0x0801C800~0x08020000
*    也算进参数区 —— 那一段实际是 App 的校准页（0x0801F800）。虽然两边目前各用各的
*    页、不冲突，但"参数区 16 KB"这个说法会让越界写不被发现（BootFlash_WriteRaw
*    的边界检查就是按 PARAM_SIZE 判的）。收成 1 页 = 边界检查本身就排除越界。
***********************************************************/

#include <stdint.h>

/* ---- 地址与容量 ---- */
#define BOOT_BASE_ADDR      (0x08000000u)
#define BOOT_MAX_SIZE       (24u * 1024u)                       /* 24 KB */

#define APP_BASE_ADDR       (0x08006000u)
#define APP_END_ADDR        (0x0801C000u)
#define APP_MAX_SIZE        (APP_END_ADDR - APP_BASE_ADDR)      /* 0x16000 = 90112 B = 88 KB（写 96 KB 是错的） */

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

/***********************************************************
* @brief  App 是否可跳转（三条判据见 .c 里的注释）
* @return 1 = 可跳转，0 = 不可
***********************************************************/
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

/***********************************************************
* @brief  写任意 Flash 地址（不限 App 区，供参数区使用）
* @param  addr  必须 8 字节对齐，且落在 0x08000000 ~ 0x0801FFFF
* @param  buf   源数据
* @param  len   长度（不要求 8 的倍数，末尾补 0xFF）
* @return BOOT_OK / BOOT_ERR_*
*
*  ⚠ 这个函数**不做**"是否在 App 区"的检查 —— 误用会写坏 bootloader 自己。
*    只给 boot_param.c 用，别在协议解析里直接调。
***********************************************************/
int BootFlash_WriteRaw(uint32_t addr, const uint8_t *buf, uint32_t len);

#endif /* __BOOT_FLASH_H_ */
