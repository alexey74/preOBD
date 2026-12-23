/*
 * ota_spi3.c - see ota_spi3.h.
 */
#include "ota_spi3.h"

/* PlatformIO's library finder doesn't evaluate #if, so a board that never
 * builds OTA still finds this library through ota_update.cpp's includes and
 * compiles it: build nothing off STM32F4. */
#if defined(STM32F4xx) || defined(STM32F405xx)

#include "stm32f4xx.h"

static void pin_mode(GPIO_TypeDef *g, int pin, uint32_t mode, uint32_t af) {
    g->MODER   = (g->MODER   & ~(3u << (pin * 2))) | (mode << (pin * 2));
    g->OSPEEDR = (g->OSPEEDR & ~(3u << (pin * 2))) | (2u << (pin * 2));     /* fast */
    g->PUPDR  &= ~(3u << (pin * 2));
    volatile uint32_t *afr = &g->AFR[pin >> 3];
    *afr = (*afr & ~(0xFu << ((pin & 7) * 4))) | (af << ((pin & 7) * 4));
}

static void sel(void *ctx, bool on) {
    (void)ctx;
    if (on) {
        GPIOA->BSRR = 1u << (15 + 16);
    } else {
        while (SPI3->SR & SPI_SR_BSY) {}
        GPIOA->BSRR = 1u << 15;
    }
}

static void xfer(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len) {
    (void)ctx;
    for (uint32_t i = 0; i < len; ++i) {
        while (!(SPI3->SR & SPI_SR_TXE)) {}
        *(volatile uint8_t *)&SPI3->DR = tx ? tx[i] : 0xFF;
        while (!(SPI3->SR & SPI_SR_RXNE)) {}
        uint8_t v = *(volatile uint8_t *)&SPI3->DR;
        if (rx) rx[i] = v;
    }
}

static ota_nor_bus_t s_bus = { 0, sel, xfer, 0 };

const ota_nor_bus_t *ota_spi3_begin(void (*kick)(void *ctx)) {
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN | RCC_AHB1ENR_GPIOBEN;
    RCC->APB1ENR |= RCC_APB1ENR_SPI3EN;
    (void)RCC->APB1ENR;
    GPIOA->BSRR = 1u << 15;                 /* CS high before it drives */
    pin_mode(GPIOA, 15, 1, 0);              /* CS: output               */
    pin_mode(GPIOB, 3, 2, 6);               /* SPI3 SCK  AF6            */
    pin_mode(GPIOB, 4, 2, 6);               /* SPI3 MISO AF6            */
    pin_mode(GPIOB, 5, 2, 6);               /* SPI3 MOSI AF6            */
    /* Master, mode 0, software CS, PCLK1/2. */
    SPI3->CR1 = SPI_CR1_MSTR | SPI_CR1_SSM | SPI_CR1_SSI;
    SPI3->CR1 |= SPI_CR1_SPE;
    s_bus.kick = kick;
    return &s_bus;
}

void ota_spi3_end(void) {
    while (SPI3->SR & SPI_SR_BSY) {}
    SPI3->CR1 = 0;
    RCC->APB1RSTR |= RCC_APB1RSTR_SPI3RST;
    RCC->APB1RSTR &= ~RCC_APB1RSTR_SPI3RST;
    RCC->APB1ENR &= ~RCC_APB1ENR_SPI3EN;
    /* Pins back to their reset modes: PA15, PB3, PB4 are JTAG (AF0) at
     * reset, with pull-ups on PA15 and PB4; PB5 is an input. */
    pin_mode(GPIOA, 15, 2, 0);
    pin_mode(GPIOB, 3, 2, 0);
    pin_mode(GPIOB, 4, 2, 0);
    pin_mode(GPIOB, 5, 0, 0);
    GPIOA->PUPDR |= 1u << (15 * 2);
    GPIOB->PUPDR |= 1u << (4 * 2);
}

#endif /* STM32F4 */
