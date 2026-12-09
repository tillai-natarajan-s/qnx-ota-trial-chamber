/* boot_hw.c - RTC backup registers on STM32F410 (CMSIS only, no HAL). */
#include "stm32f4xx.h"
#include "boot_ctl.h"

static void bkp_access(void)
{
    RCC->APB1ENR |= RCC_APB1ENR_PWREN;
    (void)RCC->APB1ENR;
    PWR->CR |= PWR_CR_DBP;                  /* unlock the backup domain */
}

uint32_t boot_bkp_read(unsigned idx)
{
    bkp_access();
    return (&RTC->BKP0R)[idx];
}

void boot_bkp_write(unsigned idx, uint32_t v)
{
    bkp_access();
    (&RTC->BKP0R)[idx] = v;
}
