/*
 * Bootloader (sector 0, 16 KB). Picks the slot, checks the image, jumps.
 * No HAL: only CMSIS register access, so it stays small.
 */
#include "stm32f4xx.h"
#include "boot_ctl.h"

static int check_slot(unsigned slot)
{
    return boot_image_check((const uint8_t *)boot_slot_base(slot),
                            boot_slot_base(slot), boot_slot_size(slot));
}

static void jump_to_image(uint32_t image_base)
{
    uint32_t sp = *(volatile uint32_t *)image_base;
    uint32_t pc = *(volatile uint32_t *)(image_base + 4u);

    __disable_irq();
    SysTick->CTRL = 0;
    SysTick->LOAD = 0;
    SysTick->VAL = 0;
    for (unsigned i = 0; i < 8u; i++) {     /* clear all enabled / pending IRQs */
        NVIC->ICER[i] = 0xFFFFFFFFu;
        NVIC->ICPR[i] = 0xFFFFFFFFu;
    }
    SCB->VTOR = image_base;                 /* vector table of the chosen slot */
    __DSB();
    __ISB();
    __set_MSP(sp);
    __enable_irq();
    ((void (*)(void))pc)();
    for (;;) { }
}

int main(void)
{
    boot_ctl_t c;
    int reverted;

    boot_ctl_load(&c);
    unsigned slot = boot_select(&c, check_slot, &reverted);
    boot_ctl_store(&c);
    jump_to_image(boot_image_base(slot));
    for (;;) { }
}
