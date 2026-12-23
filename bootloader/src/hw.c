/*
 * hw.c - see hw.h.
 */
#include "hw.h"

#include <string.h>

#include "ota_spi3.h"
#include "stm32f4xx.h"

/* Same values as src/core/platform.cpp. */
#define BOOTLOADER_MAGIC   0xDF00B007ul
#define SYSTEM_MEMORY      0x1FFF0000ul

#define HSI_HZ             16000000ul

/* ---------------- watchdog ---------------- */

void hw_watchdog_start(void) {
    IWDG->KR = 0xCCCC;               /* start (also starts the LSI)  */
    IWDG->KR = 0x5555;               /* unlock PR/RLR                */
    IWDG->PR = 6;                    /* /256                         */
    IWDG->RLR = 0xFFF;
    while (IWDG->SR & (IWDG_SR_PVU | IWDG_SR_RVU)) {}
    IWDG->KR = 0xAAAA;
}

void hw_watchdog_kick(void) { IWDG->KR = 0xAAAA; }

/* ---------------- ROM DFU request ---------------- */

void hw_rom_dfu_check(void) {
    RCC->APB1ENR |= RCC_APB1ENR_PWREN;
    (void)RCC->APB1ENR;
    if (RTC->BKP19R != BOOTLOADER_MAGIC) {
        RCC->APB1ENR &= ~RCC_APB1ENR_PWREN;   /* as reset left it */
        return;
    }
    PWR->CR |= PWR_CR_DBP;
    RTC->BKP19R = 0;                 /* once only */
    PWR->CR &= ~PWR_CR_DBP;

    /* Map system memory at 0, as BOOT0 would, and start the ROM with its own
     * stack. Nothing else has been touched yet: the chip is in reset state. */
    RCC->APB2ENR |= RCC_APB2ENR_SYSCFGEN;
    (void)RCC->APB2ENR;
    SYSCFG->MEMRMP = SYSCFG_MEMRMP_MEM_MODE_0;
    uint32_t sp = *(volatile uint32_t *)SYSTEM_MEMORY;
    uint32_t pc = *(volatile uint32_t *)(SYSTEM_MEMORY + 4);
    __asm volatile("msr msp, %0\n bx %1" : : "r"(sp), "r"(pc));
    for (;;) {}
}

void hw_reboot_to_rom_dfu(void) {
    RCC->APB1ENR |= RCC_APB1ENR_PWREN;
    (void)RCC->APB1ENR;
    PWR->CR |= PWR_CR_DBP;
    RTC->BKP19R = BOOTLOADER_MAGIC;
    NVIC_SystemReset();
}

void hw_reset(void) { NVIC_SystemReset(); }

/* ---------------- option bytes ---------------- */

void hw_bor_ensure(void) {
    /* BOR_LEV 00 = level 3 (highest threshold). Flash programming at x32
     * needs VDD >= 2.7 V, so nothing below that may ever write flash. */
    if ((FLASH->OPTCR & FLASH_OPTCR_BOR_LEV) == 0) return;
    while (FLASH->SR & FLASH_SR_BSY) {}
    FLASH->OPTKEYR = 0x08192A3Bu;
    FLASH->OPTKEYR = 0x4C5D6E7Fu;
    FLASH->OPTCR &= ~FLASH_OPTCR_BOR_LEV;
    FLASH->OPTCR |= FLASH_OPTCR_OPTSTRT;
    while (FLASH->SR & FLASH_SR_BSY) hw_watchdog_kick();
    FLASH->OPTCR |= FLASH_OPTCR_OPTLOCK;
}

/* ---------------- internal flash ---------------- */

#define FLASH_ERR (FLASH_SR_PGSERR | FLASH_SR_PGPERR | FLASH_SR_PGAERR | \
                   FLASH_SR_WRPERR | FLASH_SR_OPERR)

static void flash_unlock(void) {
    if (FLASH->CR & FLASH_CR_LOCK) {
        FLASH->KEYR = 0x45670123u;
        FLASH->KEYR = 0xCDEF89ABu;
    }
    FLASH->SR = FLASH_ERR | FLASH_SR_EOP;    /* clear stale flags */
}

static bool flash_wait(void) {
    while (FLASH->SR & FLASH_SR_BSY) hw_watchdog_kick();
    bool ok = (FLASH->SR & FLASH_ERR) == 0;
    FLASH->SR = FLASH_ERR | FLASH_SR_EOP;
    return ok;
}

bool hw_int_erase(void *ctx, int sector) {
    (void)ctx;
    if (sector < 2 || sector > 11) return false;
    flash_unlock();
    FLASH->CR = FLASH_CR_PSIZE_1 | FLASH_CR_SER | ((uint32_t)sector << FLASH_CR_SNB_Pos);
    FLASH->CR |= FLASH_CR_STRT;
    bool ok = flash_wait();
    FLASH->CR = FLASH_CR_LOCK;
    return ok;
}

static bool program_byte(uint32_t addr, uint8_t v) {
    FLASH->CR = FLASH_CR_PG;                              /* PSIZE x8 */
    *(volatile uint8_t *)addr = v;
    return flash_wait();
}

bool hw_int_program(void *ctx, uint32_t addr, const uint8_t *src, uint32_t len) {
    (void)ctx;
    if (addr < 0x08008000u || addr + len > 0x08100000u || addr + len < addr) return false;
    bool ok = true;
    flash_unlock();
    while (ok && len && (addr & 3u)) { ok = program_byte(addr++, *src++); --len; }
    if (ok && len >= 4) {
        FLASH->CR = FLASH_CR_PSIZE_1 | FLASH_CR_PG;       /* x32 */
        while (ok && len >= 4) {
            uint32_t w;
            memcpy(&w, src, 4);
            *(volatile uint32_t *)addr = w;
            ok = flash_wait();
            addr += 4; src += 4; len -= 4;
        }
    }
    while (ok && len) { ok = program_byte(addr++, *src++); --len; }
    FLASH->CR = FLASH_CR_LOCK;
    return ok;
}

void hw_int_read(void *ctx, uint32_t addr, uint8_t *dst, uint32_t len) {
    (void)ctx;
    memcpy(dst, (const void *)addr, len);
}

/* ---------------- LED, delay ---------------- */

static void gpio_out(GPIO_TypeDef *g, int pin) {
    g->MODER = (g->MODER & ~(3u << (pin * 2))) | (1u << (pin * 2));
}

void hw_led_init(void) {
#ifdef BL_LED_PORT
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN << (((uint32_t)BL_LED_PORT - GPIOA_BASE) / 0x400u);
    (void)RCC->AHB1ENR;
    gpio_out(BL_LED_PORT, BL_LED_PIN);
#endif
}

void hw_led(bool on) {
#ifdef BL_LED_PORT
    BL_LED_PORT->BSRR = on ? (1u << BL_LED_PIN) : (1u << (BL_LED_PIN + 16));
#else
    (void)on;
#endif
}

void hw_delay_ms(uint32_t ms) {
    /* SysTick on the core clock, polled: no interrupt. */
    SysTick->LOAD = HSI_HZ / 1000u - 1u;
    SysTick->VAL = 0;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_ENABLE_Msk;
    while (ms--) {
        while (!(SysTick->CTRL & SysTick_CTRL_COUNTFLAG_Msk)) {}
        if ((ms & 63u) == 0) hw_watchdog_kick();
    }
    SysTick->CTRL = 0;
}

/* ---------------- jump ---------------- */

void hw_jump_to_app(uint32_t vector_addr) {
    /* Back to reset state: whatever this bootloader touched. */
    ota_spi3_end();
    RCC->AHB1RSTR |= RCC_AHB1RSTR_GPIOARST | RCC_AHB1RSTR_GPIOBRST | RCC_AHB1RSTR_GPIOCRST;
    RCC->AHB1RSTR &= ~(RCC_AHB1RSTR_GPIOARST | RCC_AHB1RSTR_GPIOBRST | RCC_AHB1RSTR_GPIOCRST);
    RCC->APB1ENR &= ~(RCC_APB1ENR_SPI3EN | RCC_APB1ENR_PWREN);
    RCC->AHB1ENR &= ~(RCC_AHB1ENR_GPIOAEN | RCC_AHB1ENR_GPIOBEN | RCC_AHB1ENR_GPIOCEN);
    SysTick->CTRL = 0;
    /* RCC_CSR reset flags are left alone: the app reports them (#454). */

    const volatile uint32_t *vec = (const volatile uint32_t *)vector_addr;
    uint32_t sp = vec[0], pc = vec[1];
    SCB->VTOR = vector_addr;
    __DSB();
    __ISB();
    __asm volatile("msr msp, %0\n bx %1" : : "r"(sp), "r"(pc));
    for (;;) {}
}
