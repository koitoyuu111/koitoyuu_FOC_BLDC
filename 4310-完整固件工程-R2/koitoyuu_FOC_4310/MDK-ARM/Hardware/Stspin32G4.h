#ifndef __STSPIN32G4_H_
#define __STSPIN32G4_H_

/**** 头文件 ****/
#include "main.h"
#include "i2c.h"


/* STSPIN32G4 内部寄存器配置（走 I2C3：PC8=SCL / PC9=SDA） */

/* 一、I2C 从机地址 */
#define STSPIN_I2C_ADDR_7BIT        (0x47u)
#define STSPIN_I2C_ADDR_HAL         ((uint16_t)(STSPIN_I2C_ADDR_7BIT << 1))   /* = 0x8E */


/* 二、寄存器地址（Table 17 ~ Table 25） */
#define STSPIN_REG_POWMNG           (0x01u)
#define STSPIN_REG_LOGIC            (0x02u)
#define STSPIN_REG_READY            (0x07u)
#define STSPIN_REG_NFAULT           (0x08u)
#define STSPIN_REG_CLEAR            (0x09u)
#define STSPIN_REG_STBY             (0x0Au)
#define STSPIN_REG_LOCK             (0x0Bu)
#define STSPIN_REG_RESET            (0x0Cu)
#define STSPIN_REG_STATUS           (0x80u)


/* 三、LOCK 寄存器（Table 23）—— 这一段是整块代码最容易踩坑的地方 */
#define STSPIN_LOCK_UNLOCK          (0x5Au)
#define STSPIN_LOCK_LOCK            (0x00u)


/* 四、POWMNG（Table 17）—— VCC_VAL 编码（bit[1:0]） */
#define STSPIN_VCC_8V               (0x0u)
#define STSPIN_VCC_10V              (0x1u)
#define STSPIN_VCC_12V              (0x2u)
#define STSPIN_VCC_15V              (0x3u)
#define STSPIN_POWMNG_VCC_MASK      (0x03u)

/* POWMNG 其余位 */
#define STSPIN_POWMNG_REG3V3_DIS    (1u << 6)   /* 1 = 关掉内部 3.3V LDO */
#define STSPIN_POWMNG_VCC_DIS       (1u << 5)   /* 1 = 关掉 VCC buck     */
#define STSPIN_POWMNG_STBY_REG_EN   (1u << 4)   /* 1 = 开待机 LDO        */

/* 板上没有外部 3V3 LDO → 内部 LDO 保持使能，REG3V3_DIS 恒为 0 */


/* 五、STATUS 寄存器（Table 25）位定义 */
#define STSPIN_STATUS_LOCK          (1u << 7)
#define STSPIN_STATUS_RESET         (1u << 3)
#define STSPIN_STATUS_VDS_P         (1u << 2)
#define STSPIN_STATUS_THSD          (1u << 1)
#define STSPIN_STATUS_VCC_UVLO      (1u << 0)


/*==============================================================================
 * 六、函数
 *============================================================================*/

/**** 底层读写（8 位寄存器地址，单字节）****/
HAL_StatusTypeDef Stspin_ReadReg (uint8_t reg, uint8_t* val);
HAL_StatusTypeDef Stspin_WriteReg(uint8_t reg, uint8_t val);

/**** 解锁 / 上锁 ****/
HAL_StatusTypeDef Stspin_Unlock(void);
HAL_StatusTypeDef Stspin_Lock(void);

/**** 清锁存故障（写 CLEAR = 0xFF）****/
HAL_StatusTypeDef Stspin_ClearFault(void);

/* *** 写 POWMNG 的 VCC 档位（读改写，只动 bit[1:0]）—— 调用者必须【已解锁】*** */
HAL_StatusTypeDef Stspin_WriteVccVal(uint8_t vcc_val);

/**** 便利封装：内部自己 解锁 → 写 → 上锁（以后想单独改 VCC 时用这个）****/
HAL_StatusTypeDef Stspin_SetVcc(uint8_t vcc_val);

/**** 上电总入口：解锁 → VCC=12V → 清故障 → 上锁 → 回读校验 ****/
HAL_StatusTypeDef Stspin_Init(void);


/*==============================================================================
 * 七、失败步骤码（照参考工程的做法，出错时能一眼看出卡在哪一步）
 *============================================================================*/
#define STSPIN_STEP_OK              (0u)    /* 全过 */
#define STSPIN_STEP_READ_STATUS     (1u)    /* 读 STATUS 失败（I2C 不通/器件不应答）*/
#define STSPIN_STEP_UNLOCK          (2u)    /* 写 LOCK=0x5A 解锁失败 */
#define STSPIN_STEP_SET_VCC         (3u)    /* 写 POWMNG 设 12V 或回读档位失败*/
#define STSPIN_STEP_CLEAR           (4u)    /* 写 CLEAR=0xFF 清故障失败 */
#define STSPIN_STEP_LOCK            (5u)    /* 写 LOCK=0x00 上锁失败 */
#define STSPIN_STEP_FAULT           (7u)    /* 驱动故障或 READY / nFAULT 低 */
#define STSPIN_STEP_VERIFY          (6u)    /* 回读校验不通过 */


/*==============================================================================
 * 八、给调试器看的全局量（失败时在这里查原因）
 *============================================================================*/
extern uint8_t           Stspin_PowerUpStatus;  /* 上电后第 1 次读到的 STATUS */
extern uint8_t           Stspin_AfterStatus;    /* 配置完成后读到的 STATUS */
extern uint8_t           Stspin_LiveStatus;  /* 最近一次实时 STATUS 原始字节（0x60 或轮询刷新） */
extern uint8_t           Stspin_Powmng;         /* POWMNG 回读（正常应为 0x02 = 12V）*/
extern uint8_t           Stspin_NfaultCfg;      /* NFAULT 配置寄存器回读 */
extern HAL_StatusTypeDef Stspin_InitResult;     /* 总结果：HAL_OK = 全部成功 */
extern uint8_t           Stspin_ErrorStep;      /* 卡在第几步，见上面的 STSPIN_STEP_xx */


#endif // __STSPIN32G4_H_
