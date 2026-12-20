/* Host-only register doubles for encoder.c and calib_cog.c. No board access. */
#ifndef FEEDBACK_FAKE_HAL_H
#define FEEDBACK_FAKE_HAL_H
#include <stdint.h>
#define __IO volatile
#define __NOP() ((void)0)
typedef int TIM_HandleTypeDef, ADC_HandleTypeDef, UART_HandleTypeDef;
typedef struct { unsigned Pin, Mode, Pull, Speed, Alternate; } GPIO_InitTypeDef;
typedef struct {
    void *Instance;
    struct {
        unsigned Mode, Direction, DataSize, CLKPolarity, CLKPhase, NSS;
        unsigned BaudRatePrescaler, FirstBit, TIMode, CRCCalculation;
        unsigned CRCPolynomial, CRCLength, NSSPMode;
    } Init;
} SPI_HandleTypeDef;
static struct { unsigned DR, SR, CR2; } spi;
static struct { unsigned BRR, BSRR; } cs;
static struct { unsigned ISR, IFCR; } dma;
static struct { unsigned CCR, CNDTR, CPAR, CMAR; } rx, tx, mux_rx, mux_tx;
static struct { unsigned CCR1, CCR2, CCR3; } tim;
#define SPI1 (&spi)
#define GPIOD (&cs)
#define DMA1 (&dma)
#define DMA1_Channel3 (&rx)
#define DMA1_Channel4 (&tx)
#define DMAMUX1_Channel2 (&mux_rx)
#define DMAMUX1_Channel3 (&mux_tx)
#define TIM1 (&tim)
enum {
    GPIO_PIN_2 = 4, GPIO_PIN_3 = 8, GPIO_PIN_4 = 16, GPIO_PIN_5 = 32,
    GPIO_MODE_AF_PP, GPIO_MODE_OUTPUT_PP, GPIO_NOPULL, GPIO_SPEED_FREQ_VERY_HIGH,
    GPIO_AF5_SPI1, SPI_MODE_MASTER, SPI_DIRECTION_2LINES, SPI_DATASIZE_8BIT,
    SPI_POLARITY_HIGH, SPI_PHASE_2EDGE, SPI_NSS_SOFT, SPI_BAUDRATEPRESCALER_16,
    SPI_FIRSTBIT_MSB, SPI_TIMODE_DISABLE, SPI_CRCCALCULATION_DISABLE,
    SPI_CRC_LENGTH_DATASIZE, SPI_NSS_PULSE_DISABLE, DMA_REQUEST_SPI1_RX,
    DMA_REQUEST_SPI1_TX, DMA_IFCR_CGIF3 = 1, DMA_IFCR_CGIF4 = 2,
    DMA_ISR_TCIF3 = 1, DMA_ISR_TEIF3 = 2, DMA_ISR_TEIF4 = 4,
    DMA_CCR_EN = 1, DMA_CCR_MINC = 2, DMA_CCR_PL_1 = 4, DMA_CCR_DIR = 8,
    SPI_SR_RXNE = 1, SPI_SR_OVR = 2, SPI_SR_BSY = 4,
    SPI_CR2_RXDMAEN = 1, SPI_CR2_TXDMAEN = 2, SPI_CR2_FRXTH = 4
};
#define __HAL_RCC_SPI1_CLK_ENABLE() ((void)0)
#define __HAL_RCC_GPIOB_CLK_ENABLE() ((void)0)
#define __HAL_RCC_GPIOD_CLK_ENABLE() ((void)0)
#define __HAL_RCC_DMA1_CLK_ENABLE() ((void)0)
#define __HAL_RCC_DMAMUX1_CLK_ENABLE() ((void)0)
#define __HAL_SPI_ENABLE(handle) ((void)(handle))
#define HAL_GPIO_Init(port, cfg) ((void)(cfg))
#define HAL_GPIO_WritePin(port, pin, value) ((void)0)
#define HAL_SPI_Init(handle) ((void)(handle))
#endif
