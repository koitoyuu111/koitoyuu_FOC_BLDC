#include "Stspin32G4.h"


/* ============================================================================
 *  调试量（上电后可直接在调试器/VOFA 里看）
 * ==========================================================================*/
uint8_t           Stspin_PowerUpStatus = 0;     /* 上电第一次读到的 STATUS */
uint8_t           Stspin_AfterStatus   = 0;     /* 初始化完成后回读的 STATUS */
uint8_t           Stspin_LiveStatus    = 0;     /* 命令 0x60 实时读的 STATUS */
uint8_t           Stspin_Powmng        = 0;     /* 回读的 POWMNG（看 VCC 档位） */
uint8_t           Stspin_NfaultCfg     = 0;     /* 回读的 NFAULT 配置 */
HAL_StatusTypeDef Stspin_InitResult    = HAL_ERROR;
uint8_t           Stspin_ErrorStep     = STSPIN_STEP_OK;

#define STSPIN_I2C_TIMEOUT      (50u)       /* 单字节传输超时 ms（400kHz 下 2 字节约 50us） */
#define STSPIN_VCC_SETTLE_MS    (10u)       /* 改 VCC 后等 buck 重新 soft-start */


/* ============================================================================
 *  底层读写
 * ==========================================================================*/
HAL_StatusTypeDef Stspin_ReadReg(uint8_t reg, uint8_t* val)
{
    return HAL_I2C_Mem_Read(&hi2c3, STSPIN_I2C_ADDR_HAL, reg,
                            I2C_MEMADD_SIZE_8BIT, val, 1u, STSPIN_I2C_TIMEOUT);
}

HAL_StatusTypeDef Stspin_WriteReg(uint8_t reg, uint8_t val)
{
    return HAL_I2C_Mem_Write(&hi2c3, STSPIN_I2C_ADDR_HAL, reg,
                             I2C_MEMADD_SIZE_8BIT, &val, 1u, STSPIN_I2C_TIMEOUT);
}

/* 解锁：LOCK = 0x5A（NLOCK=0x5 / LOCK=0xA 互为反码） */
HAL_StatusTypeDef Stspin_Unlock(void)
{
    return Stspin_WriteReg(STSPIN_REG_LOCK, STSPIN_LOCK_UNLOCK);
}

/* 上锁：恢复"受保护寄存器只读 + 栅极可输出"。忘了这步 = 栅极永远不出力 */
HAL_StatusTypeDef Stspin_Lock(void)
{
    return Stspin_WriteReg(STSPIN_REG_LOCK, STSPIN_LOCK_LOCK);
}

/* 清所有锁存故障（CLEAR 写 0xFF）。上电必须清，否则驱动一直锁死 */
HAL_StatusTypeDef Stspin_ClearFault(void)
{
    return Stspin_WriteReg(STSPIN_REG_CLEAR, 0xFFu);
}


/* ============================================================================
 *  VCC 输出电压
 * ==========================================================================*/
/* 读改写，只动 VCC_VAL 两位；板上没有外部 3V3 LDO，内部 LDO 保持使能 */
HAL_StatusTypeDef Stspin_WriteVccVal(uint8_t vcc_val)
{
    uint8_t reg;

    if (Stspin_ReadReg(STSPIN_REG_POWMNG, &reg) != HAL_OK) { return HAL_ERROR; }

    reg = (uint8_t)((reg & (uint8_t)~STSPIN_POWMNG_VCC_MASK)
                    | (vcc_val & STSPIN_POWMNG_VCC_MASK));
    reg = (uint8_t)(reg & (uint8_t)~STSPIN_POWMNG_REG3V3_DIS);

    return Stspin_WriteReg(STSPIN_REG_POWMNG, reg);
}

/* 便利封装：解锁 → 写 → 上锁（无论成败都要上锁） */
HAL_StatusTypeDef Stspin_SetVcc(uint8_t vcc_val)
{
    HAL_StatusTypeDef st;

    if (Stspin_Unlock() != HAL_OK) { return HAL_ERROR; }

    st = Stspin_WriteVccVal(vcc_val);

    if (Stspin_Lock() != HAL_OK) { return HAL_ERROR; }

    return st;
}


/* ============================================================================
 *  上电初始化
 *
 *  读 STATUS → 解锁 → VCC 改 12V → 等 buck 稳定 → 清锁存故障 → 上锁 → 回读校验
 *
 *  两条硬约束（来自 datasheet 5.5.1）：
 *    ① 上电必须先清故障，否则栅极驱动一直锁死，MCU 侧 PWM 波形全好但电机不响应
 *    ② 解锁期间六路栅极被硬件强制拉低，必须在开 PWM 之前把锁上好
 * ==========================================================================*/
HAL_StatusTypeDef Stspin_Init(void)
{
    uint8_t attempt;

    Stspin_InitResult = HAL_ERROR;
    Stspin_ErrorStep  = STSPIN_STEP_OK;

    /* 0. 确保 I2C 使能（传输失败后 HAL 可能把它关了） */
    __HAL_I2C_ENABLE(&hi2c3);

    /* 冷启动仅重试尚未写寄存器的读操作，不重复清故障。 */
    for (attempt = 0u; attempt < 3u; ++attempt)
    {
        if (Stspin_ReadReg(STSPIN_REG_STATUS, &Stspin_PowerUpStatus) == HAL_OK) { break; }
        HAL_Delay(2u);
        __HAL_I2C_ENABLE(&hi2c3);
    }
    if (attempt == 3u)
    {
        Stspin_ErrorStep = STSPIN_STEP_READ_STATUS;
        return HAL_ERROR;
    }

    /* 2. 解锁 */
    if (Stspin_Unlock() != HAL_OK)
    {
        Stspin_ErrorStep = STSPIN_STEP_UNLOCK;
        return HAL_ERROR;
    }

    /* 改档会触发软启动。在栅极保持关闭期间等待并核对实际寄存器档位。 */
    if (Stspin_WriteVccVal(STSPIN_VCC_12V) != HAL_OK)
    {
        (void)Stspin_Lock();
        Stspin_ErrorStep = STSPIN_STEP_SET_VCC;
        return HAL_ERROR;
    }
    HAL_Delay(STSPIN_VCC_SETTLE_MS);
    if (Stspin_ReadReg(STSPIN_REG_POWMNG, &Stspin_Powmng) != HAL_OK ||
        (Stspin_Powmng & (STSPIN_POWMNG_VCC_DIS | STSPIN_POWMNG_VCC_MASK)) != STSPIN_VCC_12V)
    {
        (void)Stspin_Lock();
        Stspin_ErrorStep = STSPIN_STEP_SET_VCC;
        return HAL_ERROR;
    }

    /* 配置结束时才清上电锁存。 */
    if (Stspin_ClearFault() != HAL_OK)
    {
        (void)Stspin_Lock();
        Stspin_ErrorStep = STSPIN_STEP_CLEAR;
        return HAL_ERROR;
    }

    /* 6. 上锁：放开栅极输出 */
    if (Stspin_Lock() != HAL_OK)
    {
        Stspin_ErrorStep = STSPIN_STEP_LOCK;
        return HAL_ERROR;
    }

    HAL_Delay(1u);  /* 等待 READY / nFAULT 输出随解锁阶段结束而更新 */
    /* 7. 回读校验：必须回到锁定态 */
    if ((Stspin_ReadReg(STSPIN_REG_POWMNG, &Stspin_Powmng)  != HAL_OK) ||
        (Stspin_ReadReg(STSPIN_REG_STATUS, &Stspin_AfterStatus) != HAL_OK))
    {
        Stspin_ErrorStep = STSPIN_STEP_VERIFY;
        return HAL_ERROR;
    }
    if ((Stspin_AfterStatus & STSPIN_STATUS_LOCK) == 0u)
    {
        Stspin_ErrorStep = STSPIN_STEP_VERIFY;
        return HAL_ERROR;
    }

    /* 8. 回读 NFAULT 配置（诊断用） */
    (void)Stspin_ReadReg(STSPIN_REG_NFAULT, &Stspin_NfaultCfg);

    /* 上锁后检查故障位与板内 READY / nFAULT，不把 I2C 写成功当作电源就绪。 */
    if ((Stspin_AfterStatus & (STSPIN_STATUS_RESET | STSPIN_STATUS_VDS_P |
         STSPIN_STATUS_THSD | STSPIN_STATUS_VCC_UVLO)) != 0u ||
        (GPIOE->IDR & (GPIO_PIN_14 | GPIO_PIN_15)) != (GPIO_PIN_14 | GPIO_PIN_15))
    {
        Stspin_ErrorStep = STSPIN_STEP_FAULT;
        return HAL_ERROR;
    }

    Stspin_ErrorStep  = STSPIN_STEP_OK;
    Stspin_InitResult = HAL_OK;
    return HAL_OK;
}
