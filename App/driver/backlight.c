#include "driver/backlight.h"
#include "py32f071_ll_system.h"
#include "py32f071_ll_dma.h"
#include "py32f071_ll_bus.h"
#include "py32f071_ll_tim.h"
#include "driver/gpio.h"
#include "driver/systick.h"
#include "driver/system.h"
#include "misc.h"
#include "settings.h"

#define PWM_FREQ          4000u
#define DUTY_CYCLE_LEVELS 32u
#define DUTY_CYCLE_ON_VALUE  GPIO_PIN_MASK(GPIO_PIN_BACKLIGHT)
#define DUTY_CYCLE_OFF_VALUE (DUTY_CYCLE_ON_VALUE << 16)
#define TIMx        TIM7
#define DMA_CHANNEL LL_DMA_CHANNEL_7

static uint32_t dutyCycle[DUTY_CYCLE_LEVELS];

uint16_t gBacklightCountdown_500ms = 0u;
bool     gUpdateBacklight          = false;
bool     backlightOn               = false;

static uint8_t currentIndex      = 0u;
static int16_t currentBrightness = 0;
static int16_t targetBrightness  = 0;
static int16_t fadeStep          = 0;

static const uint8_t kBlTable[11] = {
    0, 8, 16, 24, 32, 48, 72, 104, 150, 200, 255
};

static void BACKLIGHT_SetHardwareBrightness(uint8_t brightness)
{
    if (brightness == 0u) {
        LL_TIM_DisableCounter(TIMx);
        LL_DMA_DisableChannel(DMA1, DMA_CHANNEL);
        SYSTICK_DelayUs(1);
        GPIO_TurnOffBacklight();
    } else {
        const uint32_t level = (uint32_t)brightness * DUTY_CYCLE_LEVELS / 255u;
        if (level >= DUTY_CYCLE_LEVELS) {
            LL_TIM_DisableCounter(TIMx);
            LL_DMA_DisableChannel(DMA1, DMA_CHANNEL);
            GPIO_TurnOnBacklight();
        } else {
            for (uint32_t i = 0u; i < DUTY_CYCLE_LEVELS; i++)
                dutyCycle[i] = (i < level) ? DUTY_CYCLE_ON_VALUE : DUTY_CYCLE_OFF_VALUE;
            __COMPILER_BARRIER();
            if (!LL_TIM_IsEnabledCounter(TIMx)) {
                LL_DMA_EnableChannel(DMA1, DMA_CHANNEL);
                LL_TIM_EnableCounter(TIMx);
            }
        }
    }
}

void BACKLIGHT_InitHardware(void)
{
    LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_TIM7);
    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_DMA1);

    LL_APB1_GRP1_ForceReset(LL_APB1_GRP1_PERIPH_TIM7);
    LL_APB1_GRP1_ReleaseReset(LL_APB1_GRP1_PERIPH_TIM7);

    LL_TIM_SetPrescaler(TIMx, 0);
    LL_TIM_SetAutoReload(TIMx, SystemCoreClock / PWM_FREQ / DUTY_CYCLE_LEVELS - 1u);
    LL_TIM_EnableARRPreload(TIMx);
    LL_TIM_EnableDMAReq_UPDATE(TIMx);
    LL_TIM_EnableUpdateEvent(TIMx);

    LL_DMA_DisableChannel(DMA1, DMA_CHANNEL);
    LL_SYSCFG_SetDMARemap(DMA1, DMA_CHANNEL, LL_SYSCFG_DMA_MAP_TIM7_UP);

    LL_DMA_ConfigTransfer(DMA1, DMA_CHANNEL,
                          LL_DMA_DIRECTION_MEMORY_TO_PERIPH |
                          LL_DMA_MODE_CIRCULAR |
                          LL_DMA_PERIPH_NOINCREMENT |
                          LL_DMA_MEMORY_INCREMENT |
                          LL_DMA_PDATAALIGN_WORD |
                          LL_DMA_MDATAALIGN_WORD |
                          LL_DMA_PRIORITY_HIGH);

    LL_DMA_SetMemoryAddress(DMA1, DMA_CHANNEL, (uint32_t)dutyCycle);
    LL_DMA_SetPeriphAddress(DMA1, DMA_CHANNEL, (uint32_t)(&GPIO_PORT(GPIO_PIN_BACKLIGHT)->BSRR));
    LL_DMA_SetDataLength(DMA1, DMA_CHANNEL, DUTY_CYCLE_LEVELS);
}

void BACKLIGHT_SetBrightness(uint8_t targetIndex)
{
    if (targetIndex > 10u)
        targetIndex = 10u;
    if (currentIndex == targetIndex && currentBrightness == kBlTable[targetIndex])
        return;

    currentIndex     = targetIndex;
    targetBrightness = kBlTable[targetIndex];

    const int16_t diff = targetBrightness - currentBrightness;
    if (diff == 0) {
        gUpdateBacklight = false;
        return;
    }
    fadeStep = (diff > 0) ? -(-diff >> 3) : (diff >> 3);
    if (fadeStep == 0)
        fadeStep = (diff > 0) ? 1 : -1;
    gUpdateBacklight = true;
}

uint8_t BACKLIGHT_GetBrightness(void)
{
    return currentIndex;
}

void BACKLIGHT_Update(void)
{
    if (!gUpdateBacklight)
        return;

    currentBrightness += fadeStep;
    if ((fadeStep > 0 && currentBrightness >= targetBrightness) ||
        (fadeStep < 0 && currentBrightness <= targetBrightness))
    {
        currentBrightness = targetBrightness;
        gUpdateBacklight  = false;
    }
    BACKLIGHT_SetHardwareBrightness((uint8_t)currentBrightness);
}

void BACKLIGHT_UpdateTickless(void)
{
    while (gUpdateBacklight) {
        BACKLIGHT_Update();
        SYSTEM_DelayMs(8);
    }
}

void BACKLIGHT_TurnOn(void)
{
    if (gEeprom.BACKLIGHT_TIME == 0u) {
        BACKLIGHT_TurnOff();
        return;
    }

    backlightOn = true;
    uint8_t lvl = gEeprom.BACKLIGHT_MAX;
    if (lvl == 0u)
        lvl = 8u;
    BACKLIGHT_SetBrightness(lvl);
    if (gK5startup) {
        BACKLIGHT_UpdateTickless();
        gK5startup = false;
    }

    if (gEeprom.BACKLIGHT_TIME >= 61u)
        gBacklightCountdown_500ms = 0u; /* always on */
    else
        gBacklightCountdown_500ms = (uint16_t)(1u + (uint16_t)gEeprom.BACKLIGHT_TIME * 10u);
}

void BACKLIGHT_TurnOff(void)
{
    BACKLIGHT_SetBrightness(gEeprom.BACKLIGHT_MIN);
    gBacklightCountdown_500ms = 0u;
    backlightOn = false;
}

bool BACKLIGHT_IsOn(void)
{
    return backlightOn;
}
