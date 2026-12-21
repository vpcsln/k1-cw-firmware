#include "cw/cw_audio.h"

#include <string.h>

#ifndef HOST_TEST
#include "py32f0xx.h"
#include "py32f071_ll_bus.h"
#include "py32f071_ll_dac.h"
#include "py32f071_ll_dma.h"
#include "py32f071_ll_gpio.h"
#include "py32f071_ll_system.h"
#include "py32f071_ll_tim.h"
#include "audio.h"
#include "cw/cw_rf.h"
#include "driver/system.h"
#include "misc.h"
#endif

/* Quarter-wave 16-bit signed sine LUT (0..pi/2 in 64 steps, Q15: 0..32767).
 * With linear interpolation across 64 steps, SFDR exceeds 78 dB. */
static const uint16_t kSinQ15[65] = {
        0,   804,  1608,  2410,  3212,  4011,  4808,  5602,
     6393,  7179,  7962,  8739,  9512, 10278, 11039, 11793,
    12539, 13279, 14010, 14732, 15446, 16151, 16846, 17530,
    18204, 18868, 19519, 20159, 20787, 21403, 22005, 22594,
    23170, 23731, 24279, 24811, 25329, 25832, 26319, 26790,
    27245, 27683, 28105, 28510, 28898, 29268, 29621, 29956,
    30273, 30571, 30852, 31113, 31356, 31580, 31785, 31971,
    32137, 32285, 32412, 32521, 32609, 32678, 32728, 32757,
    32767
};

/* 121-entry exact raised-cosine envelope: round(255 * 0.5 * (1 - cos(pi * i / 120)))
 * Over 24 kHz this yields an exact 5.0 ms C1-smooth click-free attack & release. */
static const uint8_t kEnvCos120[CW_AUDIO_ENV_SAMPLES + 1u] = {
      0,   0,   0,   0,   1,   1,   2,   2,   3,   4,
      4,   5,   6,   7,   8,  10,  11,  13,  14,  16,
     17,  19,  21,  23,  24,  26,  28,  31,  33,  35,
     37,  40,  42,  45,  47,  50,  53,  55,  58,  61,
     64,  67,  70,  73,  76,  79,  82,  85,  88,  92,
     95,  98, 101, 105, 108, 111, 115, 118, 121, 124,
    128, 131, 134, 137, 141, 144, 147, 150, 154, 157,
    160, 163, 167, 170, 173, 176, 179, 182, 185, 188,
    191, 194, 197, 200, 202, 205, 208, 210, 213, 215,
    218, 220, 222, 224, 227, 229, 231, 232, 234, 236,
    238, 239, 241, 242, 244, 245, 247, 248, 249, 250,
    251, 251, 252, 253, 253, 254, 254, 255, 255, 255,
    255
};

/* Perceptual ~2 dB/step volume curve for 12-bit DAC1 (max ±1600 keeps DAC
 * buffer cleanly inside its linear headroom [448..3648] with zero clipping). */
static const uint16_t kVolAmp[16] = {
       0,   56,   74,   98,  130,  172,  228,  302,
     400,  530,  700,  880, 1080, 1280, 1450, 1600
};

/* Phase increment for 24,000 Hz sample rate: round(2^32 / 24000) = 178957 */
#define CW_NCO_SCALE_24K 178957u

uint16_t CW_AudioVolToAmp(uint8_t vol)
{
    if (vol > 15u)
        vol = 15u;
    return kVolAmp[vol];
}

static inline int32_t sin_lookup_q15(uint32_t phase)
{
    /* Top 2 bits = quadrant, next 6 bits = table index (0..63), next 8 bits = frac */
    const uint32_t quad = phase >> 30;
    const uint32_t idx  = (phase >> 24) & 63u;
    const uint32_t frac = (phase >> 16) & 255u;

    uint32_t a, b;
    if ((quad & 1u) == 0u) {
        a = kSinQ15[idx];
        b = kSinQ15[idx + 1u];
    } else {
        a = kSinQ15[64u - idx];
        b = kSinQ15[63u - idx];
    }
    int32_t v = (int32_t)a + (((int32_t)b - (int32_t)a) * (int32_t)frac >> 8);
    return (quad & 2u) ? -v : v;
}

void CW_AudioSynthInit(cw_synth_t *s, uint8_t vol)
{
    memset(s, 0, sizeof(*s));
    s->amp = CW_AudioVolToAmp(vol);
}

void CW_AudioSynthSetVol(cw_synth_t *s, uint8_t vol)
{
    s->amp = CW_AudioVolToAmp(vol);
}

void CW_AudioSynthSetTone(cw_synth_t *s, uint16_t hz)
{
    if (hz > 0u) {
        s->target_hz = hz;
        s->target_on = true;
    } else {
        s->target_on = false;
    }
}

void CW_AudioSynthRender(cw_synth_t *s, uint16_t *dst, uint32_t count)
{
    /* Snapshot lock-free control fields */
    const bool     want_on = s->target_on;
    const uint16_t want_hz = s->target_hz;
    const uint16_t amp     = s->amp;

    if (want_on && want_hz != s->cur_hz && want_hz > 0u) {
        s->cur_hz    = want_hz;
        s->phase_inc = (uint32_t)want_hz * CW_NCO_SCALE_24K;
        if (s->env_idx == 0u)
            s->phase = 0u; /* start fresh element cleanly at zero-crossing */
    }

    uint32_t phase     = s->phase;
    const uint32_t inc = s->phase_inc;
    uint16_t env_idx   = s->env_idx;

    /* Fast path: completely silent and staying silent -> exact steady DC mid-scale */
    if (!want_on && env_idx == 0u) {
        for (uint32_t i = 0u; i < count; i++)
            dst[i] = CW_AUDIO_MID_DAC;
        s->phase = 0u;
        return;
    }

    for (uint32_t i = 0u; i < count; i++) {
        if (want_on) {
            if (env_idx < CW_AUDIO_ENV_SAMPLES)
                env_idx++;
        } else {
            if (env_idx > 0u)
                env_idx--;
        }

        if (env_idx == 0u || amp == 0u) {
            dst[i] = CW_AUDIO_MID_DAC;
            phase  = 0u;
            continue;
        }

        const int32_t  sin_q15 = sin_lookup_q15(phase);
        phase += inc;

        const uint32_t env_u8  = kEnvCos120[env_idx];
        const int32_t  gain    = (int32_t)((amp * env_u8 + 127u) >> 8);
        const int32_t  sample  = (int32_t)CW_AUDIO_MID_DAC + ((sin_q15 * gain) >> 15);
        dst[i] = (uint16_t)sample;
    }

    s->phase   = phase;
    s->env_idx = env_idx;
}

#ifndef HOST_TEST

#define CW_DAC_HALF_N  48u               /* 2.0 ms per half-buffer @ 24 kHz */
#define CW_DAC_BUF_N   (2u * CW_DAC_HALF_N)
#define CW_DAC_DMA_CH  LL_DMA_CHANNEL_3

/* All static globals zero-initialized -> lives in .bss (0 B in pre-overlay .data). */
static uint16_t          s_dac_buf[CW_DAC_BUF_N];
static volatile bool     s_audio_running;
static volatile bool     s_spk_on;
static volatile bool     s_tim_paused;
static volatile uint8_t  s_quiet_halves;
static cw_synth_t        s_synth;

static inline void service_half_isr(uint16_t *half_buf)
{
    if (!s_audio_running || s_tim_paused)
        return;
    CW_AudioSynthRender(&s_synth, half_buf, CW_DAC_HALF_N);
    if (!s_synth.target_on && s_synth.env_idx == 0u) {
        if (++s_quiet_halves >= 3u) {
            /* Both DMA halves are pure 2048 DC and final tail has clocked out:
             * park TIM6 so silence produces zero DMA traffic and zero 500 Hz IRQ! */
            LL_TIM_DisableCounter(TIM6);
            s_tim_paused = true;
        }
    } else {
        s_quiet_halves = 0u;
    }
}

void DMA1_Channel2_3_IRQHandler(void)
{
    if (LL_DMA_IsActiveFlag_HT3(DMA1)) {
        LL_DMA_ClearFlag_HT3(DMA1);
        service_half_isr(&s_dac_buf[0]);
    }
    if (LL_DMA_IsActiveFlag_TC3(DMA1)) {
        LL_DMA_ClearFlag_TC3(DMA1);
        service_half_isr(&s_dac_buf[CW_DAC_HALF_N]);
    }
}

void CW_AudioStart(uint8_t vol, bool enable_speaker)
{
    if (s_audio_running) {
        CW_AudioSetVol(vol);
        if (enable_speaker && vol > 0u)
            CW_AudioEnableSpeaker(true);
        return;
    }

    AUDIO_AudioPathOff();
    gEnableSpeaker = false;
    s_spk_on       = false;

    CW_AudioSynthInit(&s_synth, vol);
    for (uint32_t i = 0u; i < CW_DAC_BUF_N; i++)
        s_dac_buf[i] = CW_AUDIO_MID_DAC;

    /* Enable peripheral clocks */
    LL_IOP_GRP1_EnableClock(LL_IOP_GRP1_PERIPH_GPIOA);
    LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_DAC1);
    LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_TIM6);
    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_DMA1);
    LL_APB1_GRP2_EnableClock(LL_APB1_GRP2_PERIPH_SYSCFG);

    /* PA4 analog for DAC1_OUT1 */
    LL_GPIO_SetPinMode(GPIOA, LL_GPIO_PIN_4, LL_GPIO_MODE_ANALOG);

    /* Stop any previous TIM6 / DMA3 / DAC1 activity cleanly */
    LL_TIM_DisableCounter(TIM6);
    LL_DMA_DisableChannel(DMA1, CW_DAC_DMA_CH);
    LL_DMA_DisableIT_HT(DMA1, CW_DAC_DMA_CH);
    LL_DMA_DisableIT_TC(DMA1, CW_DAC_DMA_CH);
    LL_DMA_ClearFlag_GI3(DMA1);
    LL_DAC_Disable(DAC1, LL_DAC_CHANNEL_1);
    LL_DAC_DisableTrigger(DAC1, LL_DAC_CHANNEL_1);
    LL_DAC_DisableDMAReq(DAC1, LL_DAC_CHANNEL_1);
    DAC1->CR = 0u;
    DAC1->SR = DAC_SR_DMAUDR1;

    /* Configure DMA1 Channel 3 -> DAC1 DHR12R1 (circular double-buffered) */
    LL_SYSCFG_SetDMARemap(DMA1, CW_DAC_DMA_CH, LL_SYSCFG_DMA_MAP_DAC1);
    LL_DMA_ConfigTransfer(DMA1, CW_DAC_DMA_CH,
                          LL_DMA_DIRECTION_MEMORY_TO_PERIPH |
                          LL_DMA_MODE_CIRCULAR |
                          LL_DMA_PERIPH_NOINCREMENT |
                          LL_DMA_MEMORY_INCREMENT |
                          LL_DMA_PDATAALIGN_HALFWORD |
                          LL_DMA_MDATAALIGN_HALFWORD |
                          LL_DMA_PRIORITY_VERYHIGH);
    LL_DMA_SetMemoryAddress(DMA1, CW_DAC_DMA_CH, (uint32_t)s_dac_buf);
    LL_DMA_SetPeriphAddress(DMA1, CW_DAC_DMA_CH,
                            LL_DAC_DMA_GetRegAddr(DAC1, LL_DAC_CHANNEL_1,
                                                  LL_DAC_DMA_REG_DATA_12BITS_RIGHT_ALIGNED));
    LL_DMA_SetDataLength(DMA1, CW_DAC_DMA_CH, CW_DAC_BUF_N);

    /* Configure DAC1 Channel 1: buffered output, latch steady 2048 DC BEFORE
     * enabling TIM6 hardware trigger so DOR1 holds exact 1.65 V immediately! */
    LL_DAC_SetOutputBuffer(DAC1, LL_DAC_CHANNEL_1, LL_DAC_OUTPUT_BUFFER_ENABLE);
    LL_DAC_SetTriggerSource(DAC1, LL_DAC_CHANNEL_1, LL_DAC_TRIG_EXT_TIM6_TRGO);
    LL_DAC_Enable(DAC1, LL_DAC_CHANNEL_1);
    LL_DAC_ConvertData12RightAligned(DAC1, LL_DAC_CHANNEL_1, CW_AUDIO_MID_DAC);
    CW_RF_DelayUs(20u);
    LL_DAC_EnableDMAReq(DAC1, LL_DAC_CHANNEL_1);
    LL_DAC_EnableTrigger(DAC1, LL_DAC_CHANNEL_1);

    /* Configure TIM6: 48 MHz / 2000 = 24,000 Hz TRGO update (parked while silent!) */
    LL_TIM_SetPrescaler(TIM6, 0u);
    LL_TIM_SetAutoReload(TIM6, (SystemCoreClock / CW_AUDIO_RATE_HZ) - 1u);
    LL_TIM_SetTriggerOutput(TIM6, LL_TIM_TRGO_UPDATE);
    LL_TIM_SetCounter(TIM6, 0u);

    s_tim_paused    = true;
    s_quiet_halves  = 3u;
    s_audio_running = true;
    LL_DMA_EnableIT_HT(DMA1, CW_DAC_DMA_CH);
    LL_DMA_EnableIT_TC(DMA1, CW_DAC_DMA_CH);
    NVIC_SetPriority(DMA1_Channel2_3_IRQn, 1u);
    NVIC_EnableIRQ(DMA1_Channel2_3_IRQn);

    if (enable_speaker && vol > 0u) {
        /* Silent settle for PA4 AC-coupling cap before opening speaker PA */
        SYSTEM_DelayMs(28u);
        CW_AudioEnableSpeaker(true);
    }
}

void CW_AudioEnableSpeaker(bool on)
{
    if (!s_audio_running)
        return;
    if (on && !s_spk_on) {
        AUDIO_AudioPathOn();
        gEnableSpeaker = true;
        s_spk_on       = true;
    } else if (!on && s_spk_on) {
        AUDIO_AudioPathOff();
        gEnableSpeaker = false;
        s_spk_on       = false;
    }
}

void CW_AudioSetTone(uint16_t hz)
{
    CW_AudioSynthSetTone(&s_synth, hz);
    if (hz > 0u && s_audio_running) {
        __disable_irq();
        const bool was_paused = s_tim_paused;
        if (was_paused) {
            s_tim_paused   = false;
            s_quiet_halves = 0u;
        }
        __enable_irq();
        if (was_paused) {
            LL_TIM_DisableCounter(TIM6);
            LL_DMA_DisableChannel(DMA1, CW_DAC_DMA_CH);
            LL_DMA_ClearFlag_GI3(DMA1);
            DAC1->SR = DAC_SR_DMAUDR1;
            LL_DMA_SetDataLength(DMA1, CW_DAC_DMA_CH, CW_DAC_BUF_N);
            CW_AudioSynthRender(&s_synth, &s_dac_buf[0], CW_DAC_HALF_N);
            CW_AudioSynthRender(&s_synth, &s_dac_buf[CW_DAC_HALF_N], CW_DAC_HALF_N);
            LL_DMA_EnableChannel(DMA1, CW_DAC_DMA_CH);
            LL_TIM_SetCounter(TIM6, 0u);
            LL_TIM_EnableCounter(TIM6);
        }
    }
}

void CW_AudioSetVol(uint8_t vol)
{
    CW_AudioSynthSetVol(&s_synth, vol);
}

bool CW_AudioIsActive(void)
{
    return s_audio_running;
}

bool CW_AudioIsSounding(void)
{
    return s_audio_running && (s_synth.target_on || s_synth.env_idx > 0u);
}

void CW_AudioWaitQuiet(uint32_t max_ms)
{
    if (!s_audio_running)
        return;
    s_synth.target_on = false;
    if (s_tim_paused && s_synth.env_idx == 0u)
        return;
    const uint32_t t0 = CW_RF_NowUs();
    const uint32_t limit_us = max_ms * 1000u;
    while (!s_tim_paused && (CW_RF_NowUs() - t0) < limit_us) {
        /* DMA IRQ smoothly completes the 5.0 ms raised-cosine release and parks TIM6 */
    }
}

void CW_AudioStop(void)
{
    if (!s_audio_running)
        return;

    CW_AudioWaitQuiet(12u);

    AUDIO_AudioPathOff();
    gEnableSpeaker = false;
    s_spk_on       = false;
    CW_RF_DelayUs(2000u);

    s_audio_running = false;
    s_tim_paused    = true;
    LL_TIM_DisableCounter(TIM6);
    NVIC_DisableIRQ(DMA1_Channel2_3_IRQn);
    LL_DMA_DisableIT_HT(DMA1, CW_DAC_DMA_CH);
    LL_DMA_DisableIT_TC(DMA1, CW_DAC_DMA_CH);
    LL_DMA_DisableChannel(DMA1, CW_DAC_DMA_CH);
    LL_DMA_ClearFlag_GI3(DMA1);
    LL_DAC_DisableTrigger(DAC1, LL_DAC_CHANNEL_1);
    LL_DAC_DisableDMAReq(DAC1, LL_DAC_CHANNEL_1);
    LL_DAC_Disable(DAC1, LL_DAC_CHANNEL_1);
}

#else /* HOST_TEST stubs */
static cw_synth_t s_host_synth;
static bool       s_host_run;
void CW_AudioStart(uint8_t vol, bool enable_speaker) { (void)enable_speaker; CW_AudioSynthInit(&s_host_synth, vol); s_host_run = true; }
void CW_AudioEnableSpeaker(bool on) { (void)on; }
void CW_AudioSetTone(uint16_t hz) { CW_AudioSynthSetTone(&s_host_synth, hz); }
void CW_AudioSetVol(uint8_t vol) { CW_AudioSynthSetVol(&s_host_synth, vol); }
bool CW_AudioIsActive(void) { return s_host_run; }
bool CW_AudioIsSounding(void) { return s_host_run && (s_host_synth.target_on || s_host_synth.env_idx > 0u); }
void CW_AudioWaitQuiet(uint32_t max_ms) { (void)max_ms; s_host_synth.target_on = false; s_host_synth.env_idx = 0u; }
void CW_AudioStop(void) { s_host_run = false; }
#endif
