// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 the lofree-flow2-vial authors
// Deep sleep. See docs/SLEEP.md.
//
// The way in is stock's (0x08002A10, 0x08002BC0), whose core is ChibiOS-Contrib's
// WB32 RTC demo, stop_mode_entry() in demos/WB32/RT-WB32F3G71-RTC/main.c. Its two
// regulator blobs are copied below; they are byte for byte stock's. The steps are
// numbered as in docs/SLEEP.md.
//
// After the sleep instruction only the regulator is restored (the post-sleep blob,
// step 9), the black box notes the wake, and the chip restarts. No clock restart,
// no resume: start-up brings everything up the way the lights build does. (The
// in-place resume of the old "stage 2" is gone.)
#include "sleep.h"
#include <ch.h>
#include <hal.h>
#include "quantum.h"
#include "lights.h"
#include "blackbox.h"

static const pin_t     cols[] = MATRIX_COL_PINS;
static const pin_t     rows[] = MATRIX_ROW_PINS;
static const IRQn_Type irqs[] = {EXTI0_IRQn, EXTI1_IRQn, EXTI2_IRQn, EXTI3_IRQn, EXTI4_IRQn, EXTI9_5_IRQn, EXTI15_10_IRQn}; // 6-10, 16, 33 as stock

// The two sequences below are machine code from ChibiOS-Contrib,
// demos/WB32/RT-WB32F3G71-RTC/main.c (pre_lp_code, post_lp_code):
//   Copyright (C) 2023 Westberry Technology Corp., Ltd
//   Licensed under the Apache License, Version 2.0
//   (http://www.apache.org/licenses/LICENSE-2.0)
// pre: unlock the analog registers; if the regulator setting (ANCTL + 4, low 4 bits)
// is above 8, write 8. Leaves them unlocked.
// post: unlock; write the factory value (byte at 0x1FFFF310, low 4 bits) back if it
// differs; count to 35.
static const uint32_t pre_lp_code[]  = {553863175u, 554459777u, 1208378049u, 4026624001u, 688390415u, 554227969u, 3204472833u, 1198571264u, 1073807360u, 1073808388u};
static const uint32_t post_lp_code[] = {553863177u, 554459777u, 1208509121u, 51443856u, 4026550535u, 1745485839u, 3489677954u, 536895496u, 673389632u, 1198578684u, 1073807360u, 536866816u, 1073808388u};
#define PRE_LP() ((void (*)(void))((uint32_t)pre_lp_code | 1))()
#define POST_LP() ((void (*)(void))((uint32_t)post_lp_code | 1))()

#define SETTLE() __asm__ volatile(".rept 18\n\tnop\n\t.endr") // as stock, after each pull-up

// As stock (0x0800BE4C): port, edges, clear, unmask; an interrupt, not an event.
static void arm(uint8_t line, uint32_t port, bool rising, bool falling) {
    uint32_t shift = line % 4 * 4, bit = 1u << line;
    chSysLock(); // stock raises BASEPRI around each line
    AFIO->EXTICR[line / 4] = (AFIO->EXTICR[line / 4] & ~(0xFu << shift)) | port << shift;
    EXTI->RTSR             = rising ? EXTI->RTSR | bit : EXTI->RTSR & ~bit;
    EXTI->FTSR             = falling ? EXTI->FTSR | bit : EXTI->FTSR & ~bit;
    EXTI->PR               = bit;
    EXTI->IMR |= bit;
    EXTI->EMR &= ~bit;
    chSysUnlock();
}

static bool keys_armed; // this sleep arms the rows (not for low battery)

// Anything that should keep it awake (or would have woken it): a key (when the
// keys are armed), the radio sending, the cable, or the slider off wireless.
static bool something_active(void) {
    for (uint8_t i = 0; keys_armed && i < ARRAY_SIZE(rows); i++) {
        if (!gpio_read_pin(rows[i])) return true;
    }
    return !gpio_read_pin(B9) || !gpio_read_pin(C14) || gpio_read_pin(C15) || !gpio_read_pin(UART_RX_PIN);
}

// Back to how the main loop wants the pins.
static void pins_back(void) {
    palSetLineMode(UART_RX_PIN, PAL_MODE_ALTERNATE(UART_RX_PAL_MODE) | PAL_OUTPUT_TYPE_PUSHPULL | PAL_OUTPUT_SPEED_HIGHEST);
    for (uint8_t i = 0; i < ARRAY_SIZE(cols); i++) gpio_set_pin_input_high(cols[i]);
    lights_attach();
}

static void disarm(void) {
    EXTI->IMR &= ~WAKE_LINES;
    EXTI->PR = 0x7FFFF;
    for (uint8_t i = 0; i < ARRAY_SIZE(irqs); i++) {
        NVIC_DisableIRQ(irqs[i]);
        NVIC_ClearPendingIRQ(irqs[i]);
    }
}

static void note_wake(uint32_t lines) {
    blackbox.woke_by = lines;
    blackbox.detail  = NVIC->ISPR[0]; // which interrupts were pending: what ended the sleep
    blackbox.detail2 = NVIC->ISPR[1];
    if (!(lines & WAKE_DIDNT_SLEEP)) blackbox.sleeps++;
    // Only lines this sleep armed count: a row bit can't mean a key after a
    // low-battery sleep, which leaves the rows unarmed.
    if (!(lines & ((keys_armed ? WAKE_ROWS : 0) | WAKE_SLIDER | WAKE_CABLE | WAKE_DIDNT_SLEEP))) blackbox.spurious++;
}

// Steps 3-9: interrupts off until the end. Kept out of line so that the emulator
// can find its sleep instruction.
static _Noreturn void __attribute__((noinline)) sleep_stop(void) {
    // 3. Interrupts held back by PRIMASK: BASEPRI would stop the wake-up too.
    __set_BASEPRI(0);
    __disable_irq();
    // 4.
    SysTick->CTRL &= ~SysTick_CTRL_ENABLE_Msk;
    // 5. To the 8 MHz internal clock, PLL off (stock 0x08002BC0).
    PWR->ANAKEY1    = 0x03;
    PWR->ANAKEY2    = 0x0C;
    CACHE->CR       = 0x03000014; // 4 wait states: safe at both speeds
    RCC->MAINCLKSRC = RCC_MAINCLKSRC_MHSI;
    RCC->MAINCLKUEN = RCC_MAINCLKUEN_ENA;
    CACHE->CR       = 0x03000010; // 0 wait states
    ANCTL->PLLENR   = 0;
    PWR->ANAKEY1    = 0;
    PWR->ANAKEY2    = 0;
    blackbox_at(AT_SLOW_CLOCK);
    // 6. Nothing pending; only the wake lines can end the sleep. Stock's own loop
    // here clears almost nothing (a bug); this clears all. Unlike stock, every other
    // interrupt is also disabled in the NVIC, so that a peripheral (USB, a timer)
    // can't end the sleep at once.
    EXTI->PR = 0x7FFFF;
    for (uint8_t i = 0; i < 2; i++) {
        NVIC->ICER[i] = 0xFFFFFFFF;
        NVIC->ICPR[i] = 0xFFFFFFFF;
    }
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk; // stock: |=; the other bits are write-1 or read-only
    for (uint8_t i = 0; i < ARRAY_SIZE(irqs); i++) {
        NVIC_SetPriority(irqs[i], 6);
        NVIC_EnableIRQ(irqs[i]);
    }

    uint32_t lines;
    if (something_active()) {
        // A key went down (or the cable came) after the first check, and step 6
        // cleared its edge. Don't sleep; go on as if it had woken us.
        lines = (EXTI->PR & 0x7FFFF) | WAKE_DIDNT_SLEEP;
        blackbox_at(AT_WOKEN);
    } else {
        // 7. "STOP LP4 MODE S32KON" in the demo. The old values go back after the
        // wake: whether a reset clears them on this chip isn't known.
        uint32_t cr0 = PWR->CR0, cfgr = PWR->CFGR;
        blackbox_pwr.cr0_before  = cr0;
        blackbox_pwr.cfgr_before = cfgr;
        PWR->CR0 &= 0x09U;
        PWR->CR0 |= 0x3B004U;
        PWR->CFGR               = 0x3B3;
        blackbox_pwr.cr0_sleep  = PWR->CR0;
        blackbox_pwr.cfgr_sleep = PWR->CFGR;
        blackbox_at(AT_ASLEEP);
        // 8.
        PRE_LP();
        SCB->SCR |= SCB_SCR_SLEEPDEEP_Msk;
        __WFI(); // an enabled interrupt ends this even though PRIMASK holds it back
        // 9. Immediately: the regulator back to its factory setting.
        POST_LP();
        SCB->SCR &= ~SCB_SCR_SLEEPDEEP_Msk;
        PWR->CR0                = cr0;
        PWR->CFGR               = cfgr;
        blackbox_pwr.cr0_after  = PWR->CR0;
        blackbox_pwr.cfgr_after = PWR->CFGR;
        blackbox_at(AT_WOKEN);
        lines       = EXTI->PR & 0x7FFFF;
    }
    note_wake(lines);
    blackbox.why = WHY_WAKE;
    __DSB();
    NVIC_SystemReset();
}

void deep_sleep(sleep_reason_t reason, uint8_t battery) {
    // Only from the main loop, never inside a ChibiOS lock or an interrupt.
    if (__get_IPSR() || __get_PRIMASK() || __get_BASEPRI()) return;
    if (reason != SLEEP_IDLE && reason != SLEEP_LOW_BATTERY && reason != SLEEP_PAIRING) return;
    blackbox_at(AT_GET_READY);
    // Before anything that could end in the restart: the start after it reads these.
    blackbox_sleep.reason  = reason;
    blackbox_sleep.battery = battery;
    keys_armed             = reason != SLEEP_LOW_BATTERY;
    // Outside stock's function: its lights code does this before. The battery
    // light's timers stop too, and could stop with the light on.
    gpio_set_pin_input_low(A8);
    gpio_set_pin_input_low(B6);

    // 1. EXTI and AFIO clocks on, then both reset.
    RCC->APB1ENR |= RCC_APB1ENR_EXTIEN | RCC_APB1ENR_AFIOEN;
    (void)RCC->APB1ENR;
    RCC->APB1RSTR |= RCC_APB1RSTR_EXTIRST | RCC_APB1RSTR_AFIORST;
    (void)RCC->APB1RSTR;
    RCC->APB1RSTR &= ~(RCC_APB1RSTR_EXTIRST | RCC_APB1RSTR_AFIORST);
    (void)RCC->APB1RSTR;

    // 2. Any key now pulls its row low. Not for low battery: stock (0x08002A44)
    // skips the columns and rows for every reason but idle, so keys can't wake it.
    for (uint8_t i = 0; keys_armed && i < ARRAY_SIZE(cols); i++) {
        gpio_set_pin_output_open_drain(cols[i]);
        gpio_write_pin_low(cols[i]);
    }
    for (uint8_t i = 0; keys_armed && i < ARRAY_SIZE(rows); i++) {
        gpio_set_pin_input_high(rows[i]);
        SETTLE();
        arm(PAL_PAD(rows[i]), PAL_PORT(rows[i]) == GPIOA ? 0 : 2, false, true); // A0-A4, C13
    }
    gpio_set_pin_input_high(UART_RX_PIN); // C11: the radio sending
    SETTLE();
    arm(11, 2, false, true);
    // As stock: rising edges only. Plugging the cable in wakes it; the slider
    // leaving wireless doesn't (off cuts the power; wired waits for a key or the cable).
    arm(15, 2, true, false); // C15, cable
    arm(9, 1, true, false);  // B9, slider
    arm(14, 2, true, false); // C14, slider
    blackbox_at(AT_ARMED);

    // After arming, so that a press in between isn't missed.
    if (something_active()) {
        disarm();
        pins_back();
        blackbox_at(AT_NOT_NOW);
        return;
    }
    if (reason == SLEEP_LOW_BATTERY) {
        if (blackbox_sleep.low_sleeps < 0xFFFF) blackbox_sleep.low_sleeps++;
    } else if (reason == SLEEP_PAIRING) {
        if (blackbox_sleep.pairing_sleeps < 0xFFFF) blackbox_sleep.pairing_sleeps++;
    }
    sleep_stop();
}
