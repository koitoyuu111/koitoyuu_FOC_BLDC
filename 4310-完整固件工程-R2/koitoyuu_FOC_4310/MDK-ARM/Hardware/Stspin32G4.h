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

/* 是否在初始化阶段强制切换 VCC 到 12V（0 = 保持芯片上电默认档位 8V，不做 12V 改档与拦截；
 * 1 = 强制解锁写 12V 并回读校验。现场实测写 12V 会导致该板 STSPIN 内部复位回 0x88/0x00） */
#ifndef STSPIN_CONFIG_VCC_12V
#define STSPIN_CONFIG_VCC_12V       (0u)
#endif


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

/* *** 写 POWMNG 的 VCC 档位（读改写，只动 bit[1:0] 并确保 VCC/3V3 使能）—— 调用者必须【已解锁】*** */
HAL_StatusTypeDef Stspin_WriteVccVal(uint8_t vcc_val);

/**** 便利封装：内部自己 解锁 → 写 → 上锁（以后想单独改 VCC 时用这个）****/
HAL_StatusTypeDef Stspin_SetVcc(uint8_t vcc_val);

/**** 上电与受控重初始化总入口：状态机驱动（读 STATUS → 默认保持 VCC，选配 12V 时解锁并回读 → 清故障 → 上锁 → 终检就绪） ****/
HAL_StatusTypeDef Stspin_Init(void);


/*==============================================================================
 * 七、粗粒度失败步骤码（0..7，保持与现有 0x6F 协议及上位机完全兼容）
 *============================================================================*/
#define STSPIN_STEP_OK              (0u)    /* 全过 */
#define STSPIN_STEP_READ_STATUS     (1u)    /* 读 STATUS 失败（I2C 不通/器件不应答）*/
#define STSPIN_STEP_UNLOCK          (2u)    /* 写 LOCK=0x5A 解锁或解锁校验失败 */
#define STSPIN_STEP_SET_VCC         (3u)    /* 写 POWMNG 设 12V 或回读档位失败*/
#define STSPIN_STEP_CLEAR           (4u)    /* 写 CLEAR=0xFF 清故障失败 */
#define STSPIN_STEP_LOCK            (5u)    /* 写 LOCK=0x00 上锁失败 */
#define STSPIN_STEP_VERIFY          (6u)    /* 回读校验不通过 */
#define STSPIN_STEP_FAULT           (7u)    /* 驱动故障或 READY / nFAULT 低 */


/*==============================================================================
 * 八、初始化状态机状态 & 细分错误码（明确区分读/写/回读/不匹配/未解锁/超时）
 *============================================================================*/
typedef enum
{
    STSPIN_FSM_IDLE             = 0u,
    STSPIN_FSM_READ_STATUS      = 1u,
    STSPIN_FSM_UNLOCK_VERIFY    = 2u,
    STSPIN_FSM_CONFIG_VCC       = 3u,
    STSPIN_FSM_CLEAR_FAULT      = 4u,
    STSPIN_FSM_LOCK             = 5u,
    STSPIN_FSM_VERIFY_READY     = 6u,
    STSPIN_FSM_READY            = 7u,
    STSPIN_FSM_FAILED           = 8u
} Stspin_FsmState_t;

typedef enum
{
    STSPIN_ERR_NONE                 = 0u,   /* 无错误 */

    /* Step 1: 读初始 STATUS */
    STSPIN_ERR_INIT_TIMEOUT         = 80u,   /* 初始化时间预算耗尽 */
    STSPIN_ERR_STATUS_I2C_READ      = 10u,  /* 初始读 STATUS I2C 失败 */

    /* Step 2: 解锁与即时校验 */
    STSPIN_ERR_UNLOCK_I2C_WRITE     = 20u,  /* 写 LOCK=0x5A I2C 失败 */
    STSPIN_ERR_UNLOCK_STATUS_READ   = 21u,  /* 解锁后回读 STATUS I2C 失败 */
    STSPIN_ERR_UNLOCK_NOT_CLEARED   = 22u,  /* 写 0x5A 后 STATUS.LOCK 仍为 1（未解锁） */

    /* Step 3: VCC 12V 供电档位配置（拆分原错误码 3） */
    STSPIN_ERR_VCC_POWMNG_READ      = 30u,  /* 改档前读 POWMNG I2C 失败 */
    STSPIN_ERR_VCC_POWMNG_WRITE     = 31u,  /* 写 POWMNG (12V) I2C 失败 */
    STSPIN_ERR_VCC_READBACK_I2C     = 32u,  /* 写后回读 POWMNG I2C 失败 */
    STSPIN_ERR_VCC_MISMATCH         = 33u,  /* 回读 POWMNG 档位/使能位与 12V 不匹配 */
    STSPIN_ERR_VCC_RELOCKED         = 34u,  /* 配置 12V 期间芯片意外重新上锁 */

    /* Step 4: 清锁存故障 */
    STSPIN_ERR_CLEAR_I2C_WRITE      = 40u,  /* 写 CLEAR=0xFF I2C 失败 */

    /* Step 5: 重新上锁 */
    STSPIN_ERR_LOCK_I2C_WRITE       = 50u,  /* 写 LOCK=0x00 I2C 失败 */

    /* Step 6: 上锁后回读校验 */
    STSPIN_ERR_VERIFY_POWMNG_READ   = 60u,  /* 终检读 POWMNG I2C 失败 */
    STSPIN_ERR_VERIFY_STATUS_READ   = 61u,  /* 终检读 STATUS I2C 失败 */
    STSPIN_ERR_VERIFY_NOT_LOCKED    = 62u,  /* 上锁后 STATUS.LOCK 仍为 0（未上锁） */
    STSPIN_ERR_VERIFY_VCC_MISMATCH  = 63u,  /* 终检 POWMNG 档位与 12V 不匹配 */

    /* Step 7: 上锁后故障位与 READY/nFAULT 检查 */
    STSPIN_ERR_FAULT_STATUS_BITS    = 70u,  /* STATUS 仍有锁存/实时故障位 */
    STSPIN_ERR_FAULT_READY_LOW      = 71u,  /* PE14 READY 持续为低 */
    STSPIN_ERR_FAULT_NFAULT_LOW     = 72u,  /* PE15 nFAULT 持续为低 */
    STSPIN_ERR_FAULT_BOTH_PINS_LOW  = 73u   /* PE14 READY 与 PE15 nFAULT 均为低 */
} Stspin_DetailErr_t;

typedef struct
{
    uint8_t  fsm_state;         /* 退出/当前状态机状态 (Stspin_FsmState_t) */
    uint8_t  detail_err;        /* 细分错误码 (Stspin_DetailErr_t) */
    uint8_t  last_hal_status;   /* 最近一次失败的 HAL_StatusTypeDef */
    uint8_t  last_reg;          /* 最近一次失败涉及的寄存器地址 */
    uint8_t  last_write_val;    /* 期望写入的字节 */
    uint8_t  last_read_val;     /* 实际回读到的字节 */
    uint8_t  unlock_status;     /* 解锁后即时回读的 STATUS（正常 bit7=0） */
    uint8_t  powmng_before;     /* 改档前读到的 POWMNG 原始值 */
    uint8_t  i2c_retries;       /* 本次初始化累计 I2C 重试次数 */
    uint8_t  step_retries;      /* 本次初始化累计步骤级重试次数（解锁/改档） */
    uint16_t init_count;        /* 累计初始化调用次数（含受控重初始化） */
    uint16_t elapsed_ms;        /* 本次初始化总耗时 ms */
    uint32_t last_i2c_error;    /* 最近一次 I2C 外设 ErrorCode */
} Stspin_Diag_t;


/*==============================================================================
 * 九、给调试器与诊断上报看的全局量（失败时在这里查原因）
 *============================================================================*/
extern uint8_t           Stspin_PowerUpStatus;  /* 上电后第 1 次读到的 STATUS */
extern uint8_t           Stspin_AfterStatus;    /* 配置完成后读到的 STATUS */
extern uint8_t           Stspin_LiveStatus;     /* 最近一次实时 STATUS 原始字节（0x60 刷新） */
extern uint8_t           Stspin_Powmng;         /* POWMNG 回读（正常应为 0x02 = 12V）*/
extern uint8_t           Stspin_NfaultCfg;      /* NFAULT 配置寄存器回读 */
extern HAL_StatusTypeDef Stspin_InitResult;     /* 总结果：HAL_OK = 全部成功 */
extern uint8_t           Stspin_ErrorStep;      /* 粗粒度步骤码 0..7，见 STSPIN_STEP_xx */
extern Stspin_Diag_t     Stspin_Diag;           /* 细粒度状态机与 I2C 诊断上下文 */


#endif // __STSPIN32G4_H_
