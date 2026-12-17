/* open705 sub diagnostic firmware - STM32L051 registers (RM0377) and the IC901 pin map */
#ifndef HW_H
#define HW_H
#include <stdint.h>
#define R32(a) (*(volatile uint32_t *)(a))

#define RCC_CR       R32(0x40021000)
#define RCC_ICSCR    R32(0x40021004)
#define RCC_CFGR     R32(0x4002100C)
#define RCC_APB2RSTR R32(0x40021024)
#define RCC_APB1RSTR R32(0x40021028)
#define RCC_IOPENR   R32(0x4002102C)
#define RCC_AHBENR   R32(0x40021030)
#define RCC_APB2ENR  R32(0x40021034)
#define RCC_APB1ENR  R32(0x40021038)
#define RCC_CCIPR    R32(0x4002104C)
#define RCC_CSR      R32(0x40021050)
#define CSR_RMVF     (1u << 23)
#define CSR_SFTRSTF  (1u << 28)
#define IWDG_KR      R32(0x40003000)
#define IWDG_PR      R32(0x40003004)
#define IWDG_RLR     R32(0x40003008)
#define IWDG_SR      R32(0x4000300C)
#define PWR_CR       R32(0x40007000)
#define PWR_CSR      R32(0x40007004)
#define EXTI_IMR     R32(0x40010400)
#define EXTI_RTSR    R32(0x40010408)
#define EXTI_FTSR    R32(0x4001040C)
#define EXTI_PR      R32(0x40010414)
#define SYSCFG_EXTICR(n) R32(0x40010008 + 4 * (n))
#define SPI_CR1      R32(0x40013000)
#define SPI_CR2      R32(0x40013004)
#define SPI_SR       R32(0x40013008)
#define SPI_DR       R32(0x4001300C)
#define DMA_ISR      R32(0x40020000)
#define DMA_IFCR     R32(0x40020004)
#define DMA_CCR(n)   R32(0x40020008 + 20 * ((n) - 1))
#define DMA_CNDTR(n) R32(0x4002000C + 20 * ((n) - 1))
#define DMA_CPAR(n)  R32(0x40020010 + 20 * ((n) - 1))
#define DMA_CMAR(n)  R32(0x40020014 + 20 * ((n) - 1))
#define DMA_CSELR    R32(0x400200A8)
#define ADC_ISR      R32(0x40012400)
#define ADC_CR       R32(0x40012408)
#define ADC_CFGR1    R32(0x4001240C)
#define ADC_SMPR     R32(0x40012414)
#define ADC_CHSELR   R32(0x40012428)
#define ADC_DR       R32(0x40012440)
#define ADC_CCR      R32(0x40012708)
#define FL_PECR      R32(0x40022004)
#define FL_PEKEYR    R32(0x4002200C)
#define FL_SR        R32(0x40022018)
#define SYST_CSR     R32(0xE000E010)
#define SYST_RVR     R32(0xE000E014)
#define SYST_CVR     R32(0xE000E018)
#define NVIC_ISER    R32(0xE000E100)
#define NVIC_ICER    R32(0xE000E180)
#define NVIC_ICPR    R32(0xE000E280)
#define SCB_AIRCR    R32(0xE000ED0C)
#define SCB_SCR      R32(0xE000ED10)

struct gpio { volatile uint32_t MODER, OTYPER, OSPEEDR, PUPDR, IDR, ODR, BSRR, LCKR, AFRL, AFRH, BRR; };
#define GPIOA ((struct gpio *)0x50000000)
#define GPIOB ((struct gpio *)0x50000400)
#define GPIOC ((struct gpio *)0x50000800)
#define GPIOD ((struct gpio *)0x50000C00)
#define GPIOH ((struct gpio *)0x50001C00)

struct tim { volatile uint32_t CR1, CR2, SMCR, DIER, SR, EGR, CCMR1, CCMR2, CCER, CNT, PSC, ARR, r30, CCR1; };
#define TIM2  ((struct tim *)0x40000000)
#define TIM21 ((struct tim *)0x40010800)

struct usart { volatile uint32_t CR1, CR2, CR3, BRR, GTPR, RTOR, RQR, ISR, ICR, RDR, TDR; };
#define USART1 ((struct usart *)0x40013800)
#define USART2 ((struct usart *)0x40004400)

/* IC901 pins (IC-705 service manual p.86; functions as the stock application uses them) */
#define PB_SCRXD (1u << 4)      /* out: data to the main CPU / "report ready" low */
#define PB_SCTXD (1u << 5)      /* in:  data from the main CPU / "go" low */
#define PB_SCTXS (1u << 6)      /* in:  transmit request from the main CPU (P4_9) */
#define PB_SCACK (1u << 7)      /* out: acknowledge */
#define PC_SCTRG (1u << 13)     /* in:  frame trigger */
#define PC_TXS   (1u << 6)      /* out: transmit gates */
#define PC_VTXS  (1u << 7)
#define PC_UTXS  (1u << 8)
#define PC_PCK   (1u << 9)      /* LMX2571 clock / data / latch / chip enable */
#define PC_PDAT  (1u << 10)
#define PC_PLSTB (1u << 11)
#define PC_PLCE  (1u << 12)
#define PA_LED_RX (1u << 11)    /* RDS */
#define PA_LED_TX (1u << 12)    /* TDS */
#define PA_FPSTB (1u << 10)

static inline void irq_off(void) { __asm__ volatile("cpsid i"); }
static inline void irq_on(void)  { __asm__ volatile("cpsie i"); }
#endif
