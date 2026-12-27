/*============================================================================
 * 文件    Stspin32G4.c    驱动芯片配置与诊断
 *
 * 函数索引
 *   Stspin_Remaining()                 计算本次初始化剩余时间
 *   Stspin_Wait()                      在时间预算内等待
 *   Stspin_I2cRecover()                尝试恢复 I²C 总线
 *   Stspin_RecordErr()                 记录故障阶段与底层错误
 *   Stspin_ReadReg()                   读取单个寄存器
 *   Stspin_WriteReg()                  写入单个寄存器
 *   Stspin_ReadRegRetry()              带重试读取寄存器
 *   Stspin_WriteRegRetry()             带重试写入寄存器
 *   Stspin_Unlock()                    请求解锁受保护寄存器
 *   Stspin_Lock()                      请求锁定配置
 *   Stspin_ClearFault()                发送清故障请求
 *   Stspin_EnsureLocked()              在退出路径尝试重新上锁
 *   Stspin_UnlockAndVerify()           解锁并读回验证
 *   Stspin_WriteVccVal()               修改供电配置字段
 *   Stspin_SetVcc()                    解锁、配置供电并恢复锁定
 *   Stspin_Init()                      执行驱动初始化并报告终检结果
 ============================================================================*/

#include "Stspin32G4.h"

#include <string.h>


/* ============================================================================
 *  调试与诊断量（上电后可在调试器 / 0x6F / 0x62 / 心跳诊断中查看）
 * ==========================================================================*/
uint8_t           Stspin_PowerUpStatus = 0u;    /* 上电第一次读到的 STATUS */
uint8_t           Stspin_AfterStatus   = 0u;    /* 初始化完成后回读的 STATUS */
uint8_t           Stspin_LiveStatus    = 0u;    /* 命令 0x60 实时读的 STATUS */
uint8_t           Stspin_Powmng        = 0u;    /* 回读的 POWMNG（看 VCC 档位） */
uint8_t           Stspin_NfaultCfg     = 0u;    /* 回读的 NFAULT 配置 */
HAL_StatusTypeDef Stspin_InitResult    = HAL_ERROR;
uint8_t           Stspin_ErrorStep     = STSPIN_STEP_OK;
Stspin_Diag_t     Stspin_Diag;

#define STSPIN_I2C_TIMEOUT          (50u)       /* 单字节传输超时 ms */
#define STSPIN_I2C_MAX_RETRY        (3u)        /* 单次 I2C 读写最多尝试次数 */
#define STSPIN_I2C_RETRY_DELAY_MS   (2u)        /* I2C 重试间隔 ms */
#define STSPIN_BOOT_READY_TIMEOUT_MS (200u)     /* 冷启动等待 STSPIN I2C 首包应答上限 ms */
#define STSPIN_BOOT_POLL_MS         (5u)        /* 冷启动 I2C 就绪轮询间隔 ms */
#define STSPIN_UNLOCK_MAX_ATTEMPTS  (3u)        /* 解锁并回读确认最多尝试次数 */
#define STSPIN_VCC_MAX_ATTEMPTS     (3u)        /* 12V 配置与校验最多尝试次数 */
#define STSPIN_VCC_SETTLE_MS        (10u)       /* 改 VCC 后等 buck 软启动稳定（手册典型 3.3 ms） */
#define STSPIN_READY_TIMEOUT_MS     (20u)       /* 上锁后等待 READY/nFAULT 与状态位稳定上限 ms */
#define STSPIN_READY_POLL_MS        (2u)        /* 就绪轮询间隔 ms */
#define STSPIN_INIT_BUDGET_MS       (400u)      /* 单次 Stspin_Init 总时间预算 ms */

#define STSPIN_UNLOCK_BUDGET_MS     (STSPIN_INIT_BUDGET_MS - 10u)
#define STSPIN_POWMNG_CHECK_MASK    (STSPIN_POWMNG_REG3V3_DIS | STSPIN_POWMNG_VCC_DIS | STSPIN_POWMNG_VCC_MASK)
#define STSPIN_STATUS_FAULT_MASK    (STSPIN_STATUS_RESET | STSPIN_STATUS_VDS_P | STSPIN_STATUS_THSD | STSPIN_STATUS_VCC_UVLO)


/* ============================================================================
 *  I2C 故障捕获与受控总线恢复
 * ==========================================================================*/
/* 仅主循环执行驱动初始化。所有阶段共用起点，无符号减法允许 tick 回绕。
 * budget 为 0 时表示初始化之外的常规寄存器访问。 */
static uint32_t s_init_start, s_budget_ms;
/* 函数名  Stspin_Remaining()    功能  计算本次初始化剩余时间 */
static uint32_t Stspin_Remaining(void)
{
    uint32_t elapsed;
    if (s_budget_ms == 0u) { return STSPIN_I2C_TIMEOUT; }
    elapsed = HAL_GetTick() - s_init_start;
    return elapsed < s_budget_ms ? s_budget_ms - elapsed : 0u;
}

/* 函数名  Stspin_Wait()    功能  在时间预算内等待 */
static void Stspin_Wait(uint32_t delay)
{
    uint32_t left = Stspin_Remaining();
    if (left != 0u) { HAL_Delay(delay < left ? delay : left); }
}

/* 函数名  Stspin_I2cRecover()    功能  尝试恢复 I²C 总线 */
static void Stspin_I2cRecover(void)
{
    if (Stspin_Remaining() == 0u) { return; }
#ifdef HAL_I2C_MODULE_ENABLED
    uint32_t err = hi2c3.ErrorCode;
    Stspin_Diag.last_i2c_error = err;

    /* 仅在总线真正异常/锁死（非单纯从机 AF 无应答）时才重配 GPIO 并做 9 脉冲恢复 */
    if (((err & (uint32_t)~HAL_I2C_ERROR_AF) != HAL_I2C_ERROR_NONE) ||
        (hi2c3.State != HAL_I2C_STATE_READY) ||
        (__HAL_I2C_GET_FLAG(&hi2c3, I2C_FLAG_BUSY) != RESET))
    {
        GPIO_InitTypeDef gpio = {0};
        uint8_t pulse;
        volatile uint32_t d;

        (void)HAL_I2C_DeInit(&hi2c3);

        /* 若从机在半字节处把 SDA(PC9) 拉低，以开漏发 9 个 SCL(PC8) 脉冲 + STOP 释放总线 */
        __HAL_RCC_GPIOC_CLK_ENABLE();
        gpio.Pin   = GPIO_PIN_8 | GPIO_PIN_9;
        gpio.Mode  = GPIO_MODE_OUTPUT_OD;
        gpio.Pull  = GPIO_NOPULL;
        gpio.Speed = GPIO_SPEED_FREQ_LOW;
        HAL_GPIO_Init(GPIOC, &gpio);

        HAL_GPIO_WritePin(GPIOC, GPIO_PIN_8 | GPIO_PIN_9, GPIO_PIN_SET);
        for (d = 0u; d < 200u; ++d) { }

        if (HAL_GPIO_ReadPin(GPIOC, GPIO_PIN_9) == GPIO_PIN_RESET)
        {
            for (pulse = 0u; pulse < 9u; ++pulse)
            {
                HAL_GPIO_WritePin(GPIOC, GPIO_PIN_8, GPIO_PIN_RESET);
                for (d = 0u; d < 200u; ++d) { }
                HAL_GPIO_WritePin(GPIOC, GPIO_PIN_8, GPIO_PIN_SET);
                for (d = 0u; d < 200u; ++d) { }
                if (HAL_GPIO_ReadPin(GPIOC, GPIO_PIN_9) == GPIO_PIN_SET) { break; }
            }
            /* 生成 STOP：SCL 低 -> SDA 低 -> SCL 高 -> SDA 高 */
            HAL_GPIO_WritePin(GPIOC, GPIO_PIN_8, GPIO_PIN_RESET);
            for (d = 0u; d < 200u; ++d) { }
            HAL_GPIO_WritePin(GPIOC, GPIO_PIN_9, GPIO_PIN_RESET);
            for (d = 0u; d < 200u; ++d) { }
            HAL_GPIO_WritePin(GPIOC, GPIO_PIN_8, GPIO_PIN_SET);
            for (d = 0u; d < 200u; ++d) { }
            HAL_GPIO_WritePin(GPIOC, GPIO_PIN_9, GPIO_PIN_SET);
            for (d = 0u; d < 200u; ++d) { }
        }

        MX_I2C3_Init();
    }
    __HAL_I2C_ENABLE(&hi2c3);
#else
    __HAL_I2C_ENABLE(&hi2c3);
#endif
}

/* 函数名  Stspin_RecordErr()    功能  记录故障阶段与底层错误 */
static void Stspin_RecordErr(uint8_t detail_err, HAL_StatusTypeDef hal_st,
                             uint8_t reg, uint8_t wr_val, uint8_t rd_val)
{
    Stspin_Diag.detail_err      = detail_err;
    Stspin_Diag.last_hal_status = (uint8_t)hal_st;
    Stspin_Diag.last_reg        = reg;
    Stspin_Diag.last_write_val  = wr_val;
    Stspin_Diag.last_read_val   = rd_val;
#ifdef HAL_I2C_MODULE_ENABLED
    if (hal_st != HAL_OK)
    {
        Stspin_Diag.last_i2c_error = hi2c3.ErrorCode;
    }
#endif
}


/* ============================================================================
 *  底层读写
 * ==========================================================================*/
/* 函数名  Stspin_ReadReg()    功能  读取单个寄存器 */
HAL_StatusTypeDef Stspin_ReadReg(uint8_t reg, uint8_t* val)
{
    uint32_t left = Stspin_Remaining();
    HAL_StatusTypeDef result;
    if (!left) { return HAL_TIMEOUT; }
    result = HAL_I2C_Mem_Read(&hi2c3, STSPIN_I2C_ADDR_HAL, reg,
                            I2C_MEMADD_SIZE_8BIT, val, 1u, left < STSPIN_I2C_TIMEOUT ? left : STSPIN_I2C_TIMEOUT);
    return Stspin_Remaining() ? result : HAL_TIMEOUT;
}

/* 函数名  Stspin_WriteReg()    功能  写入单个寄存器 */
HAL_StatusTypeDef Stspin_WriteReg(uint8_t reg, uint8_t val)
{
    uint32_t left = Stspin_Remaining();
    HAL_StatusTypeDef result;
    if (!left) { return HAL_TIMEOUT; }
    result = HAL_I2C_Mem_Write(&hi2c3, STSPIN_I2C_ADDR_HAL, reg,
                             I2C_MEMADD_SIZE_8BIT, &val, 1u, left < STSPIN_I2C_TIMEOUT ? left : STSPIN_I2C_TIMEOUT);
    return Stspin_Remaining() ? result : HAL_TIMEOUT;
}

/* 函数名  Stspin_ReadRegRetry()    功能  带重试读取寄存器 */
static HAL_StatusTypeDef Stspin_ReadRegRetry(uint8_t reg, uint8_t* val,
                                             uint8_t max_tries, uint8_t err_code)
{
    uint8_t i;
    HAL_StatusTypeDef st = HAL_ERROR;

    for (i = 0u; i < max_tries; ++i)
    {
        st = Stspin_ReadReg(reg, val);
        if (st == HAL_OK)
        {
            return HAL_OK;
        }
        Stspin_RecordErr(err_code, st, reg, 0u, 0u);
        if ((uint8_t)(i + 1u) < max_tries)
        {
            if (Stspin_Diag.i2c_retries < 255u) { Stspin_Diag.i2c_retries++; }
            Stspin_Wait(STSPIN_I2C_RETRY_DELAY_MS);
            Stspin_I2cRecover();
        }
    }
    return st;
}

/* 函数名  Stspin_WriteRegRetry()    功能  带重试写入寄存器 */
static HAL_StatusTypeDef Stspin_WriteRegRetry(uint8_t reg, uint8_t val,
                                              uint8_t max_tries, uint8_t err_code)
{
    uint8_t i;
    HAL_StatusTypeDef st = HAL_ERROR;

    for (i = 0u; i < max_tries; ++i)
    {
        st = Stspin_WriteReg(reg, val);
        if (st == HAL_OK)
        {
            return HAL_OK;
        }
        Stspin_RecordErr(err_code, st, reg, val, 0u);
        if ((uint8_t)(i + 1u) < max_tries)
        {
            if (Stspin_Diag.i2c_retries < 255u) { Stspin_Diag.i2c_retries++; }
            Stspin_Wait(STSPIN_I2C_RETRY_DELAY_MS);
            Stspin_I2cRecover();
        }
    }
    return st;
}

/* 解锁：LOCK = 0x5A（NLOCK=0x5 / LOCK=0xA 互为反码） */
/* 函数名  Stspin_Unlock()    功能  请求解锁受保护寄存器 */
HAL_StatusTypeDef Stspin_Unlock(void)
{
    return Stspin_WriteReg(STSPIN_REG_LOCK, STSPIN_LOCK_UNLOCK);
}

/* 上锁：恢复"受保护寄存器只读 + 栅极可输出"。忘了这步 = 栅极永远不出力 */
/* 函数名  Stspin_Lock()    功能  请求锁定配置 */
HAL_StatusTypeDef Stspin_Lock(void)
{
    return Stspin_WriteReg(STSPIN_REG_LOCK, STSPIN_LOCK_LOCK);
}

/* 清所有锁存故障（CLEAR 写 0xFF）。上电必须清，否则驱动一直锁死 */
/* 函数名  Stspin_ClearFault()    功能  发送清故障请求 */
HAL_StatusTypeDef Stspin_ClearFault(void)
{
    return Stspin_WriteReg(STSPIN_REG_CLEAR, 0xFFu);
}

/* 退出前确保芯片已重新上锁，避免异常路径遗留解锁态（栅极永久拉低） */
/* 函数名  Stspin_EnsureLocked()    功能  在退出路径尝试重新上锁 */
static void Stspin_EnsureLocked(void)
{
    uint8_t i;
    for (i = 0u; i < STSPIN_I2C_MAX_RETRY; ++i)
    {
        if (Stspin_Lock() == HAL_OK) { return; }
        Stspin_Wait(STSPIN_I2C_RETRY_DELAY_MS);
        Stspin_I2cRecover();
    }
}

/* 解锁并立即回读 STATUS，确认 bit7 (LOCK) 确实清零 */
/* 函数名  Stspin_UnlockAndVerify()    功能  解锁并读回验证 */
static HAL_StatusTypeDef Stspin_UnlockAndVerify(void)
{
    uint8_t attempt;
    uint8_t st_reg = 0u;

    for (attempt = 0u; attempt < STSPIN_UNLOCK_MAX_ATTEMPTS; ++attempt)
    {
        if (attempt != 0u)
        {
            if (Stspin_Diag.step_retries < 255u) { Stspin_Diag.step_retries++; }
            Stspin_Wait(STSPIN_I2C_RETRY_DELAY_MS);
        }

        if (Stspin_WriteRegRetry(STSPIN_REG_LOCK, STSPIN_LOCK_UNLOCK,
                                 STSPIN_I2C_MAX_RETRY, STSPIN_ERR_UNLOCK_I2C_WRITE) != HAL_OK)
        {
            continue;
        }

        if (Stspin_ReadRegRetry(STSPIN_REG_STATUS, &st_reg,
                                STSPIN_I2C_MAX_RETRY, STSPIN_ERR_UNLOCK_STATUS_READ) != HAL_OK)
        {
            continue;
        }

        Stspin_Diag.unlock_status = st_reg;
        if ((st_reg & STSPIN_STATUS_LOCK) == 0u)
        {
            return HAL_OK;
        }

        Stspin_RecordErr(STSPIN_ERR_UNLOCK_NOT_CLEARED, HAL_OK,
                         STSPIN_REG_STATUS, 0u, st_reg);
    }

    return HAL_ERROR;
}


/* ============================================================================
 *  VCC 输出电压
 * ==========================================================================*/
/* 读改写：设定 VCC_VAL 两位，同时确保内部 buck (VCC_DIS=0) 与 3.3V LDO (REG3V3_DIS=0) 开启 */
/* 函数名  Stspin_WriteVccVal()    功能  修改供电配置字段 */
HAL_StatusTypeDef Stspin_WriteVccVal(uint8_t vcc_val)
{
    uint8_t reg = 0u;

    if (Stspin_ReadReg(STSPIN_REG_POWMNG, &reg) != HAL_OK) { return HAL_ERROR; }

    reg = (uint8_t)((reg & (uint8_t)~STSPIN_POWMNG_CHECK_MASK)
                    | (vcc_val & STSPIN_POWMNG_VCC_MASK));

    return Stspin_WriteReg(STSPIN_REG_POWMNG, reg);
}

/* 便利封装：解锁 → 写 → 上锁（无论成败都要上锁） */
/* 函数名  Stspin_SetVcc()    功能  解锁、配置供电并恢复锁定 */
HAL_StatusTypeDef Stspin_SetVcc(uint8_t vcc_val)
{
    HAL_StatusTypeDef st;

    if (Stspin_UnlockAndVerify() != HAL_OK) { Stspin_EnsureLocked(); return HAL_ERROR; }

    st = Stspin_WriteVccVal(vcc_val);

    if (Stspin_Lock() != HAL_OK) { return HAL_ERROR; }

    return st;
}


/* ============================================================================
 *  上电与受控重初始化状态机
 *
 *  READ_STATUS → UNLOCK_VERIFY → CONFIG_VCC → CLEAR_FAULT → LOCK → VERIFY_READY
 *
 *  两条硬约束（来自 datasheet 5.5.1）：
 *    ① 上电必须先清故障，否则栅极驱动一直锁死，MCU 侧 PWM 波形全好但电机不响应
 *    ② 解锁期间六路栅极被硬件强制拉低，任何成功或失败路径退出前都必须把锁上好
 * ==========================================================================*/
/* 函数名  Stspin_Init()    功能  执行驱动初始化并报告终检结果 */
HAL_StatusTypeDef Stspin_Init(void)
{
    uint32_t t_start;
    uint16_t prev_count;
    uint8_t  unlocked = 0u;
    uint8_t  fsm = (uint8_t)STSPIN_FSM_READ_STATUS;

    s_init_start = t_start = HAL_GetTick();
    s_budget_ms = STSPIN_INIT_BUDGET_MS;
    Stspin_PowerUpStatus = Stspin_AfterStatus = Stspin_Powmng = Stspin_NfaultCfg = 0u;
    prev_count = Stspin_Diag.init_count;

    memset(&Stspin_Diag, 0, sizeof(Stspin_Diag));
    Stspin_Diag.init_count = (uint16_t)(prev_count + 1u);
    Stspin_Diag.fsm_state  = fsm;

    Stspin_InitResult = HAL_ERROR;
    Stspin_ErrorStep  = STSPIN_STEP_OK;

    /* 0. 确保 I2C 处于就绪状态（异常复位或上次总线卡死后先做受控恢复） */
    Stspin_I2cRecover();

    while ((fsm != (uint8_t)STSPIN_FSM_READY) && (fsm != (uint8_t)STSPIN_FSM_FAILED))
    {
        Stspin_Diag.fsm_state = fsm;
        if (!Stspin_Remaining()) { break; }

        switch (fsm)
        {
            /* 1. 读上电 STATUS：加宽冷启动等待窗（最长 200 ms），避免 24V/芯片刚上电时 NACK 即刻放弃 */
            case STSPIN_FSM_READ_STATUS:
            {
                s_budget_ms = STSPIN_BOOT_READY_TIMEOUT_MS;
                HAL_StatusTypeDef st = HAL_ERROR;

                for (;;)
                {
                    st = Stspin_ReadReg(STSPIN_REG_STATUS, &Stspin_PowerUpStatus);
                    if (st == HAL_OK)
                    {
                        break;
                    }
                    Stspin_RecordErr(STSPIN_ERR_STATUS_I2C_READ, st, STSPIN_REG_STATUS, 0u, 0u);
                    if (!Stspin_Remaining())
                    {
                        break;
                    }
                    if (Stspin_Diag.i2c_retries < 255u) { Stspin_Diag.i2c_retries++; }
                    Stspin_Wait(STSPIN_BOOT_POLL_MS);
                    Stspin_I2cRecover();
                }

                s_budget_ms = STSPIN_INIT_BUDGET_MS;
                if (st != HAL_OK)
                {
                    Stspin_ErrorStep = STSPIN_STEP_READ_STATUS;
                    fsm = (uint8_t)STSPIN_FSM_FAILED;
                }
                else
                {
#if STSPIN_CONFIG_VCC_12V
                    fsm = (uint8_t)STSPIN_FSM_UNLOCK_VERIFY;
#else
                    /* 不强行改档 12V：仅回读当前 POWMNG 供诊断，随后直接清故障并确保上锁 */
                    (void)Stspin_ReadReg(STSPIN_REG_POWMNG, &Stspin_Powmng);
                    Stspin_Diag.powmng_before = Stspin_Powmng;
                    fsm = (uint8_t)STSPIN_FSM_CLEAR_FAULT;
#endif
                }
                break;
            }

            /* 2. 写 LOCK=0x5A 解锁，并立即回读 STATUS 确认 LOCK 位确实清零 */
            case STSPIN_FSM_UNLOCK_VERIFY:
                /* 写入已生效但回读失败时也须尝试上锁。留 10 ms 给失败清理。 */
                unlocked = 1u;
                s_budget_ms = STSPIN_UNLOCK_BUDGET_MS;
                if (Stspin_UnlockAndVerify() != HAL_OK)
                {
                    Stspin_ErrorStep = STSPIN_STEP_UNLOCK;
                    fsm = (uint8_t)STSPIN_FSM_FAILED;
                }
                else
                {
                    fsm = (uint8_t)STSPIN_FSM_CONFIG_VCC;
                }
                break;

            /* 3. 配置 12V 供电档位（细分读/写/回读/档位不匹配/意外上锁，带有限重试） */
            case STSPIN_FSM_CONFIG_VCC:
            {
                uint8_t attempt;
                uint8_t vcc_ok = 0u;

                for (attempt = 0u; attempt < STSPIN_VCC_MAX_ATTEMPTS; ++attempt)
                {
                    uint8_t cur_pm = 0u;
                    uint8_t target_pm = 0u;
                    uint8_t rb_pm = 0u;
                    uint8_t st_chk = 0u;

                    if ((HAL_GetTick() - t_start) >= STSPIN_INIT_BUDGET_MS)
                    {
                        break;
                    }
                    if (attempt != 0u)
                    {
                        if (Stspin_Diag.step_retries < 255u) { Stspin_Diag.step_retries++; }
                        Stspin_Wait(STSPIN_I2C_RETRY_DELAY_MS);
                    }

                    /* 3a. 改档前读当前 POWMNG */
                    if (Stspin_ReadRegRetry(STSPIN_REG_POWMNG, &cur_pm,
                                            STSPIN_I2C_MAX_RETRY, STSPIN_ERR_VCC_POWMNG_READ) != HAL_OK)
                    {
                        continue;
                    }
                    Stspin_Diag.powmng_before = cur_pm;
                    Stspin_Powmng             = cur_pm;

                    target_pm = (uint8_t)((cur_pm & (uint8_t)~STSPIN_POWMNG_CHECK_MASK)
                                          | STSPIN_VCC_12V);

                    /* 3b. 若尚未处于 12V（或使能位未打开），写入并等待 buck 软启动稳定 */
                    if (cur_pm != target_pm)
                    {
                        if (Stspin_WriteRegRetry(STSPIN_REG_POWMNG, target_pm,
                                                 STSPIN_I2C_MAX_RETRY, STSPIN_ERR_VCC_POWMNG_WRITE) != HAL_OK)
                        {
                            continue;
                        }
                        Stspin_Wait(STSPIN_VCC_SETTLE_MS);
                    }

                    /* 3c. 回读 POWMNG 核对档位与使能位 */
                    if (Stspin_ReadRegRetry(STSPIN_REG_POWMNG, &rb_pm,
                                            STSPIN_I2C_MAX_RETRY, STSPIN_ERR_VCC_READBACK_I2C) != HAL_OK)
                    {
                        continue;
                    }
                    Stspin_Powmng = rb_pm;

                    if ((rb_pm & STSPIN_POWMNG_CHECK_MASK) == STSPIN_VCC_12V)
                    {
                        vcc_ok = 1u;
                        break;
                    }

                    /* 3d. 回读档位不匹配：检查是否被意外重新上锁，如是则补解锁后再试 */
                    Stspin_RecordErr(STSPIN_ERR_VCC_MISMATCH, HAL_OK,
                                     STSPIN_REG_POWMNG, target_pm, rb_pm);

                    if (Stspin_ReadReg(STSPIN_REG_STATUS, &st_chk) == HAL_OK)
                    {
                        Stspin_Diag.unlock_status = st_chk;
                        if ((st_chk & STSPIN_STATUS_LOCK) != 0u)
                        {
                            Stspin_RecordErr(STSPIN_ERR_VCC_RELOCKED, HAL_OK,
                                             STSPIN_REG_STATUS, 0u, st_chk);
                            (void)Stspin_UnlockAndVerify();
                        }
                    }
                }

                if (vcc_ok != 0u)
                {
                    fsm = (uint8_t)STSPIN_FSM_CLEAR_FAULT;
                }
                else
                {
                    Stspin_ErrorStep = STSPIN_STEP_SET_VCC;
                    fsm = (uint8_t)STSPIN_FSM_FAILED;
                }
                break;
            }

            /* 4. 配置结束时才清上电锁存与软启动期间可能置位的 UVLO 锁存 */
            case STSPIN_FSM_CLEAR_FAULT:
                if (Stspin_WriteRegRetry(STSPIN_REG_CLEAR, 0xFFu,
                                         STSPIN_I2C_MAX_RETRY, STSPIN_ERR_CLEAR_I2C_WRITE) != HAL_OK)
                {
                    Stspin_ErrorStep = STSPIN_STEP_CLEAR;
                    fsm = (uint8_t)STSPIN_FSM_FAILED;
                }
                else
                {
                    fsm = (uint8_t)STSPIN_FSM_LOCK;
                }
                break;

            /* 5. 重新上锁：恢复受保护寄存器只读并放开栅极输出 */
            case STSPIN_FSM_LOCK:
                if (Stspin_WriteRegRetry(STSPIN_REG_LOCK, STSPIN_LOCK_LOCK,
                                         STSPIN_I2C_MAX_RETRY, STSPIN_ERR_LOCK_I2C_WRITE) != HAL_OK)
                {
                    Stspin_ErrorStep = STSPIN_STEP_LOCK;
                    fsm = (uint8_t)STSPIN_FSM_FAILED;
                }
                else
                {
                    unlocked = 0u;
                    s_budget_ms = STSPIN_INIT_BUDGET_MS;
                    fsm = (uint8_t)STSPIN_FSM_VERIFY_READY;
                }
                break;

            /* 6 & 7. 终检：核对 POWMNG、STATUS.LOCK、故障位及有时间限制的 READY/nFAULT 轮询 */
            case STSPIN_FSM_VERIFY_READY:
            {
                uint32_t t_ready;
                uint32_t pins;
                uint8_t  fault_bits;

                Stspin_Wait(1u);  /* 等待 READY / nFAULT 随解锁阶段结束更新 */

                if (Stspin_ReadRegRetry(STSPIN_REG_POWMNG, &Stspin_Powmng,
                                        STSPIN_I2C_MAX_RETRY, STSPIN_ERR_VERIFY_POWMNG_READ) != HAL_OK)
                {
                    Stspin_ErrorStep = STSPIN_STEP_VERIFY;
                    fsm = (uint8_t)STSPIN_FSM_FAILED;
                    break;
                }
#if STSPIN_CONFIG_VCC_12V
                if ((Stspin_Powmng & STSPIN_POWMNG_CHECK_MASK) != STSPIN_VCC_12V)
                {
                    Stspin_RecordErr(STSPIN_ERR_VERIFY_VCC_MISMATCH, HAL_OK,
                                     STSPIN_REG_POWMNG, STSPIN_VCC_12V, Stspin_Powmng);
                    Stspin_ErrorStep = STSPIN_STEP_VERIFY;
                    fsm = (uint8_t)STSPIN_FSM_FAILED;
                    break;
                }
#endif

                /* 回读 NFAULT 配置（诊断用，不阻塞主判定） */
                (void)Stspin_ReadReg(STSPIN_REG_NFAULT, &Stspin_NfaultCfg);

                if (Stspin_ReadRegRetry(STSPIN_REG_STATUS, &Stspin_AfterStatus,
                                        STSPIN_I2C_MAX_RETRY, STSPIN_ERR_VERIFY_STATUS_READ) != HAL_OK)
                {
                    Stspin_ErrorStep = STSPIN_STEP_VERIFY;
                    fsm = (uint8_t)STSPIN_FSM_FAILED;
                    break;
                }
                if ((Stspin_AfterStatus & STSPIN_STATUS_LOCK) == 0u)
                {
                    /* 若首次上锁未生效，受控补写一次再复核 */
                    if (Stspin_WriteRegRetry(STSPIN_REG_LOCK, STSPIN_LOCK_LOCK,
                                             STSPIN_I2C_MAX_RETRY, STSPIN_ERR_LOCK_I2C_WRITE) != HAL_OK)
                    {
                        Stspin_ErrorStep = STSPIN_STEP_LOCK;
                        fsm = (uint8_t)STSPIN_FSM_FAILED;
                        break;
                    }
                    Stspin_Wait(1u);
                    if (Stspin_ReadRegRetry(STSPIN_REG_STATUS, &Stspin_AfterStatus,
                                            STSPIN_I2C_MAX_RETRY, STSPIN_ERR_VERIFY_STATUS_READ) != HAL_OK)
                    {
                        Stspin_ErrorStep = STSPIN_STEP_VERIFY;
                        fsm = (uint8_t)STSPIN_FSM_FAILED;
                        break;
                    }
                    if ((Stspin_AfterStatus & STSPIN_STATUS_LOCK) == 0u)
                    {
                        unlocked = 1u;
                        Stspin_RecordErr(STSPIN_ERR_VERIFY_NOT_LOCKED, HAL_OK,
                                         STSPIN_REG_STATUS, STSPIN_STATUS_LOCK, Stspin_AfterStatus);
                        Stspin_ErrorStep = STSPIN_STEP_VERIFY;
                        fsm = (uint8_t)STSPIN_FSM_FAILED;
                        break;
                    }
                }

                /* 有时间限制的就绪检查：同时核对 STATUS 故障位与 PE14(READY)/PE15(nFAULT) */
                t_ready = HAL_GetTick();
                if ((t_ready - t_start + STSPIN_READY_TIMEOUT_MS) < STSPIN_INIT_BUDGET_MS)
                {
                    s_budget_ms = t_ready - t_start + STSPIN_READY_TIMEOUT_MS;
                }
                for (;;)
                {
                    fault_bits = (uint8_t)(Stspin_AfterStatus & STSPIN_STATUS_FAULT_MASK);
                    pins       = GPIOE->IDR & (GPIO_PIN_14 | GPIO_PIN_15);

                    if ((Stspin_AfterStatus & STSPIN_STATUS_LOCK) == 0u)
                    {
                        unlocked = 1u;
                        Stspin_RecordErr(STSPIN_ERR_VERIFY_NOT_LOCKED, HAL_OK,
                                         STSPIN_REG_STATUS, STSPIN_STATUS_LOCK, Stspin_AfterStatus);
                        Stspin_ErrorStep = STSPIN_STEP_VERIFY;
                        fsm = (uint8_t)STSPIN_FSM_FAILED;
                        break;
                    }
                    if (Stspin_Remaining() && (fault_bits == 0u) && (pins == (GPIO_PIN_14 | GPIO_PIN_15)))
                    {
                        fsm = (uint8_t)STSPIN_FSM_READY;
                        break;
                    }

                    if (((HAL_GetTick() - t_ready) >= STSPIN_READY_TIMEOUT_MS) ||
                        ((HAL_GetTick() - t_start) >= STSPIN_INIT_BUDGET_MS))
                    {
                        if (fault_bits != 0u)
                        {
                            Stspin_RecordErr(STSPIN_ERR_FAULT_STATUS_BITS, HAL_OK,
                                             STSPIN_REG_STATUS, STSPIN_STATUS_LOCK, Stspin_AfterStatus);
                        }
                        else if (pins == 0u)
                        {
                            Stspin_RecordErr(STSPIN_ERR_FAULT_BOTH_PINS_LOW, HAL_OK,
                                             STSPIN_REG_STATUS, 0x03u, 0x00u);
                        }
                        else if ((pins & GPIO_PIN_14) == 0u)
                        {
                            Stspin_RecordErr(STSPIN_ERR_FAULT_READY_LOW, HAL_OK,
                                             STSPIN_REG_STATUS, 0x03u, 0x02u);
                        }
                        else
                        {
                            Stspin_RecordErr(STSPIN_ERR_FAULT_NFAULT_LOW, HAL_OK,
                                             STSPIN_REG_STATUS, 0x03u, 0x01u);
                        }
                        Stspin_ErrorStep = STSPIN_STEP_FAULT;
                        fsm = (uint8_t)STSPIN_FSM_FAILED;
                        break;
                    }

                    Stspin_Wait(STSPIN_READY_POLL_MS);
                    if (Stspin_Remaining())
                    {
                        uint8_t fresh = 0u;
                        HAL_StatusTypeDef st = Stspin_ReadReg(STSPIN_REG_STATUS, &fresh);
                        if (st != HAL_OK)
                        {
                            Stspin_RecordErr(STSPIN_ERR_VERIFY_STATUS_READ, st, STSPIN_REG_STATUS, 0u, 0u);
                            Stspin_ErrorStep = STSPIN_STEP_VERIFY;
                            fsm = (uint8_t)STSPIN_FSM_FAILED;
                            break;
                        }
                        Stspin_AfterStatus = fresh;
                    }
                }
                break;
            }

            default:
                fsm = (uint8_t)STSPIN_FSM_FAILED;
                break;
        }
    }

    if (((s_budget_ms == STSPIN_UNLOCK_BUDGET_MS) && !Stspin_Remaining()) || ((HAL_GetTick() - t_start) >= STSPIN_INIT_BUDGET_MS))
    {
        fsm = (uint8_t)STSPIN_FSM_FAILED;
        if (Stspin_ErrorStep == STSPIN_STEP_OK) { Stspin_ErrorStep = Stspin_Diag.fsm_state; }
        Stspin_Diag.detail_err = STSPIN_ERR_INIT_TIMEOUT;
        Stspin_Diag.last_hal_status = HAL_TIMEOUT;
    }
    s_budget_ms = STSPIN_INIT_BUDGET_MS;
    if ((fsm == (uint8_t)STSPIN_FSM_FAILED) && (unlocked != 0u))
    {
        Stspin_EnsureLocked();
    }

    s_budget_ms = 0u;
    Stspin_Diag.fsm_state  = fsm;
    Stspin_Diag.elapsed_ms = (uint16_t)(HAL_GetTick() - t_start);

    if (fsm == (uint8_t)STSPIN_FSM_READY)
    {
        Stspin_Diag.detail_err = (uint8_t)STSPIN_ERR_NONE;
        Stspin_ErrorStep       = STSPIN_STEP_OK;
        Stspin_InitResult      = HAL_OK;
        return HAL_OK;
    }

    Stspin_InitResult = HAL_ERROR;
    return HAL_ERROR;
}
