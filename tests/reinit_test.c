#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#define HW_BOARD3_INLINE_SENSE 1
#define IC_SOURCE_DIRECT 1
enum {HAL_OK, moto_Calib, moto_Start};
enum {moto_Stop, IDLE_Mode=0, TIM_BDTR_MOE=1, TIM_CR1_CEN=1, ADC_ISR_JEOS=1, ADC_ISR_JEOC=2};
static struct {int State,Mode; float ADC_offet_Ia, ADC_offet_Ib, ADC_offet_Ic;
    float if_target_rpm,spd_target_rpm,Id_tgt,Iq_tgt,ol_w;} M0_Param;
static struct {unsigned BDTR, CR1, CCR4, ARR, CNT, ISR, a,b,c;} regs;
#define TIM1 (&regs)
#define ADC1 (&regs)
static unsigned irq,adc,fail,stop,enabled,start_count,tick;
static uint8_t g_init_step, g_stop_reason, s_sampling_ready, Stspin_InitResult;
static uint32_t s_offset_a,s_offset_b,s_offset_c,s_offset_count,s_offset_ready;
static uint8_t Moto_SamplingReady(void){return s_sampling_ready;}
#define CALIB_CNT_MAX 4
#define ADC_MaxVal 4095
#define ADCi_2_A 1
#define CUR_TGT_MAX_A 50
#define I_SENSE_GAIN_A 1
#define I_SENSE_GAIN_B 1
#define I_SENSE_GAIN_C 1
#define ADC_Get_I_A() (fail==9 ? 0:2048)
#define ADC_Get_I_B() 2050
#define ADC_Get_I_C() 2046
#define Moto_Set_State(x) (M0_Param.State=(x))
#define Moto_Set_Mode(x) (M0_Param.Mode=(x))
#define Vofa_ProtoStopPending() stop
#define PWM_Set_CCR_A(x) (regs.a=(x))
#define PWM_Set_CCR_B(x) (regs.b=(x))
#define PWM_Set_CCR_C(x) (regs.c=(x))
#define HAL_NVIC_DisableIRQ(x) (irq=0)
#define NVIC_ClearPendingIRQ(x) ((void)0)
#define VOFA_DiscardPendingSample() assert(!irq)
#define Moto_NVIC_Init() (irq=1)
#define HAL_TIM_PWM_Stop(...) 0
#define HAL_TIMEx_PWMN_Stop(...) 0
#define HAL_ADCEx_InjectedStop_IT(...) (adc &= ~1u)
#define HAL_ADCEx_InjectedStop(...) (adc &= ~2u)
#define HAL_ADCEx_Calibration_Start(...) (fail==g_init_step)
static int pwm_start(void) {
    regs.CR1=1; regs.BDTR=fail!=7;
    return ++start_count==4 && fail==4;
}
#define HAL_TIM_PWM_Start(...) pwm_start()
#define HAL_TIMEx_PWMN_Start(...) pwm_start()
#define HAL_ADCEx_InjectedStart(...) (adc|=2,fail==5)
#define HAL_ADCEx_InjectedStart_IT(...) (adc|=1,fail==6)
#define __get_IPSR() 0
#define __get_PRIMASK() 0
#define Moto_ConfirmStopped() 1
#define SMO_Reset() ((void)0)
#define HAL_Delay(x) ((void)0)
#define Moto_Driver_Enable() (++enabled)
static int Stspin_Init(void) {
    assert(!irq && !adc && !s_offset_ready);
    if(fail==10) stop=1;
    return Stspin_InitResult=(fail==1);
}
static uint32_t HAL_GetTick(void);
#include "startup.inc"
static uint32_t HAL_GetTick(void) {
    if (fail==11) stop=1;
    if (M0_Param.State==moto_Calib && fail!=8 && !stop) Moto_Current_Offset_Calib();
    return tick++;
}
int main(void) {
    tick=0xfffffff0u;
    for(unsigned i=1;i<=11;i++) {
        fail=stop=start_count=0;
        assert(Moto_ControlledReinit() && Moto_CurrentOffsetReady());
        assert(irq && adc==3 && M0_Param.ADC_offet_Ib==2050 && !M0_Param.State);
        M0_Param.Iq_tgt=1;
        enabled=start_count=0;
        fail=i;
        assert(!Moto_ControlledReinit());
        assert(!enabled && !irq && !adc && !s_sampling_ready && !s_offset_ready && !s_offset_count);
        assert(!M0_Param.Iq_tgt && !M0_Param.Mode && !M0_Param.State);
        assert(!regs.CR1 && !regs.BDTR && !regs.a && !regs.b && !regs.c);
        assert(g_init_step==(i==10 ? 1 : i==11 ? 8 : i));
        assert(g_stop_reason==(i==9 ? 9 : 10));
    }
    puts("PASS 11 startup failures, stop during driver init/calibration, complete rollback and fresh offsets");
}
