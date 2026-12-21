#include "scheduler.h"
#include "misc.h"
#include "py32f0xx.h"

static volatile uint32_t gGlobalSysTickCounter;

uint32_t SCHEDULER_GetTick10ms(void)
{
    return gGlobalSysTickCounter;
}

uint32_t SCHEDULER_NowMs(void)
{
    uint32_t t1, t2, sv, pend;
    do {
        t1   = gGlobalSysTickCounter;
        sv   = SysTick->VAL;
        pend = (SCB->ICSR & SCB_ICSR_PENDSTSET_Msk);
        t2   = gGlobalSysTickCounter;
    } while (t1 != t2);

    const uint32_t load = SysTick->LOAD + 1u;
    if (pend && sv > (load >> 1))
        t1++;

    uint32_t sub = (load - sv) / 48000u;
    if (sub > 9u)
        sub = 9u;
    return t1 * 10u + sub;
}

void SysTick_Handler(void)
{
    gGlobalSysTickCounter++;
    gNextTimeslice = true;

    if ((gGlobalSysTickCounter % 50u) == 0u) {
        gNextTimeslice_500ms = true;
        if (gSerialConfigCountDown_500ms > 0u)
            gSerialConfigCountDown_500ms--;
    }

    if ((gGlobalSysTickCounter & 3u) == 0u)
        gNextTimeslice40ms = true;

    if (boot_counter_10ms > 0u)
        boot_counter_10ms--;
}
