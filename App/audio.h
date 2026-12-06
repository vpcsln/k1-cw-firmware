#ifndef AUDIO_H
#define AUDIO_H

#include "driver/gpio.h"

static inline void AUDIO_AudioPathOn(void)
{
    GPIO_SetOutputPin(GPIO_PIN_AUDIO_PATH);
}

static inline void AUDIO_AudioPathOff(void)
{
    GPIO_ResetOutputPin(GPIO_PIN_AUDIO_PATH);
}

#endif
