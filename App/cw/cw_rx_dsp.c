#include "cw/cw_rx_dsp.h"

#include <string.h>

#ifndef HOST_TEST
#include "py32f0xx.h"
#include "py32f071_ll_adc.h"
#include "py32f071_ll_bus.h"
#include "py32f071_ll_dma.h"
#include "py32f071_ll_system.h"
#include "py32f071_ll_tim.h"
#include "scheduler.h"
#endif

cw_rx_dsp_t gCwRxDsp;

/* Quarter-wave Q15 sine LUT (0..pi/2 in 64 steps) for exact Goertzel coeffs. */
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

/* 64-entry half-Hann window (symmetric for N=128: w[n] = w[127-n], range 0..64).
 * Suppresses spectral sidelobes by >31 dB so adjacent CW tones do not bleed. */
static const uint8_t kHannHalf64[64] = {
     0,  0,  0,  0,  1,  1,  1,  2,  2,  3,  4,  5,  5,  6,  7,  8,
    10, 11, 12, 13, 15, 16, 18, 19, 21, 22, 24, 26, 27, 29, 31, 32,
    34, 36, 37, 39, 41, 42, 44, 46, 47, 49, 50, 52, 53, 54, 55, 57,
    58, 59, 60, 60, 61, 62, 62, 63, 63, 64, 64, 64, 64, 64, 64, 64
};

static int32_t cos_q15_from_hz(uint16_t hz)
{
    /* phase32 = 2^32 * hz / 8000 = hz * 536871; cos(x) = sin(x + pi/2) */
    const uint32_t ph   = (uint32_t)hz * 536871u + 0x40000000u;
    const uint32_t quad = ph >> 30;
    const uint32_t idx  = (ph >> 24) & 63u;
    const uint32_t frac = (ph >> 16) & 255u;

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

/* Fast integer log2 in Q4 (16 units = 1 octave = 3.01 dB -> 0.5 dB ≈ 2.66 Q4). */
static uint16_t log2_q4(uint32_t v)
{
    if (v <= 1u)
        return 0u;
    uint32_t msb = 0u;
    uint32_t t   = v;
    if (t >= (1u << 16)) { t >>= 16; msb += 16u; }
    if (t >= (1u <<  8)) { t >>=  8; msb +=  8u; }
    if (t >= (1u <<  4)) { t >>=  4; msb +=  4u; }
    if (t >= (1u <<  2)) { t >>=  2; msb +=  2u; }
    if (t >= (1u <<  1)) { msb += 1u; }
    const uint32_t frac = (msb >= 4u) ? ((v >> (msb - 4u)) & 0x0Fu)
                                      : ((v << (4u - msb)) & 0x0Fu);
    return (uint16_t)((msb << 4) | frac);
}

/* Integer power ratio -> 0.5 dB units (10*log10(num/den)*2 = 6.0206*log2(num/den)). */
static uint16_t power_ratio_to_hdb(uint32_t num, uint32_t den)
{
    if (num <= den || den == 0u)
        return 0u;
    const uint16_t ln = log2_q4(num);
    const uint16_t ld = log2_q4(den);
    if (ln <= ld)
        return 0u;
    const uint32_t diff_q4 = (uint32_t)(ln - ld);
    /* 6.0206 / 16 ≈ 96 / 256 (0.375 vs 0.3763, < 0.3% error) */
    uint32_t hdb = (diff_q4 * 96u + 128u) >> 8;
    if (hdb > 120u)
        hdb = 120u;
    return (uint16_t)hdb;
}

void CW_RxDspSetPitch(cw_rx_dsp_t *dsp, uint16_t pitch_hz)
{
    if (pitch_hz < 350u)  pitch_hz = 350u;
    if (pitch_hz > 1000u) pitch_hz = 1000u;
    dsp->pitch_hz = pitch_hz;

    for (uint8_t k = 0u; k < CW_DSP_BINS; k++) {
        int32_t f = (int32_t)pitch_hz + ((int32_t)k - (int32_t)CW_DSP_CENTER_BIN) * (int32_t)CW_DSP_BIN_STEP_HZ;
        if (f < 150)  f = 150;
        if (f > 2400) f = 2400;
        dsp->bin_hz[k] = (uint16_t)f;
        /* Goertzel Q14 coeff = 2 * cos(w) * 16384 = cos(w) * 32768 = cos_q15 */
        int32_t c = cos_q15_from_hz((uint16_t)f);
        if (c >  32767) c =  32767;
        if (c < -32767) c = -32767;
        dsp->bin_coeff[k] = (int16_t)c;
    }
}

void CW_RxDspResetPeaks(cw_rx_dsp_t *dsp)
{
    memset(dsp->bin_smooth, 0, sizeof(dsp->bin_smooth));
    memset(dsp->bars,       0, sizeof(dsp->bars));
    memset(dsp->peak_bars,  0, sizeof(dsp->peak_bars));
    memset(dsp->peak_age,   0, sizeof(dsp->peak_age));
    dsp->tone_snr_hdb       = 0u;
    dsp->peak_snr_hdb       = 0u;
    dsp->tone_at_pitch      = false;
    dsp->carrier_present    = false;
    dsp->zero_beat_lock     = false;
    dsp->carrier_hold_ticks = 0u;
    dsp->offset_hz          = 0;
    dsp->held_offset_hz     = 0;
    dsp->peak_hz            = dsp->pitch_hz;
    dsp->held_peak_hz       = dsp->pitch_hz;
}

void CW_RxDspInit(cw_rx_dsp_t *dsp, uint16_t pitch_hz)
{
    memset(dsp, 0, sizeof(*dsp));
    CW_RxDspSetPitch(dsp, pitch_hz);
    dsp->peak_hz      = dsp->pitch_hz;
    dsp->held_peak_hz = dsp->pitch_hz;
}

/* Minimum absolute Goertzel power floor to reject pure ADC quantization / silence
 * (~6 ADC counts p-p of quiet line noise sits well below this threshold). */
#define CW_DSP_ABS_FLOOR_PWR  180u

void CW_RxDspAnalyzeBlock(cw_rx_dsp_t *dsp, const uint16_t *samples_12b)
{
    /* 1. Compute block DC mean */
    int32_t sum = 0;
    for (uint32_t i = 0u; i < CW_DSP_WIN_N; i++)
        sum += (int32_t)(samples_12b[i] & 0x0FFFu);
    const int32_t dc = sum >> 7; /* / 128 */

    /* 2. Remove DC and apply symmetric Hann window (result fits in +-1024) */
    int16_t xw[CW_DSP_WIN_N];
    for (uint32_t i = 0u; i < 64u; i++) {
        const int32_t w = (int32_t)kHannHalf64[i];
        xw[i]        = (int16_t)(((int32_t)(samples_12b[i]        & 0x0FFFu) - dc) * w >> 7);
        xw[127u - i] = (int16_t)(((int32_t)(samples_12b[127u - i] & 0x0FFFu) - dc) * w >> 7);
    }

    /* 3. Compute all 13 Goertzel bins across pitch +/- 450 Hz */
    uint32_t peak_p = 0u;
    uint8_t  peak_k = CW_DSP_CENTER_BIN;

    for (uint8_t k = 0u; k < CW_DSP_BINS; k++) {
        const int32_t coeff = (int32_t)dsp->bin_coeff[k];
        int32_t q1 = 0, q2 = 0;
        for (uint32_t i = 0u; i < CW_DSP_WIN_N; i++) {
            const int32_t q0 = ((coeff * q1) >> 14) - q2 + (int32_t)xw[i];
            q2 = q1;
            q1 = q0;
        }
        const int32_t s1 = q1 >> 3;
        const int32_t s2 = q2 >> 3;
        const int32_t cross = ((coeff * s1) >> 14) * s2;
        int32_t p = s1 * s1 + s2 * s2 - cross;
        if (p < 0)
            p = 0;
        dsp->bin_pwr[k] = (uint32_t)p;
        if ((uint32_t)p > peak_p) {
            peak_p = (uint32_t)p;
            peak_k = k;
        }

        /* Fast attack, moderate release smoothing for pleasant visual CWT bars */
        if ((uint32_t)p > dsp->bin_smooth[k])
            dsp->bin_smooth[k] += ((uint32_t)p - dsp->bin_smooth[k]) >> 1;
        else
            dsp->bin_smooth[k] -= (dsp->bin_smooth[k] - (uint32_t)p + 3u) >> 2;
    }

    /* 4. Estimate out-of-band noise floor from bins outside peak +/- 1.
     *    Drop the single highest remaining bin (in case a second nearby CW
     *    station is present) and take the trimmed MEAN of the rest -> 9x lower
     *    variance than a single-bin median, crushing random static peaks! */
    uint32_t oob[CW_DSP_BINS];
    uint8_t  noob = 0u;
    for (uint8_t k = 0u; k < CW_DSP_BINS; k++) {
        if ((k + 1u) >= peak_k && k <= (peak_k + 1u))
            continue;
        oob[noob++] = dsp->bin_pwr[k];
    }
    for (uint8_t i = 1u; i < noob; i++) {
        const uint32_t v = oob[i];
        uint8_t j = i;
        while (j > 0u && oob[j - 1u] > v) {
            oob[j] = oob[j - 1u];
            j--;
        }
        oob[j] = v;
    }
    uint32_t trim_noise = 0u;
    if (noob > 2u) {
        const uint8_t keep = (uint8_t)(noob - 1u);
        uint32_t acc = 0u;
        for (uint8_t i = 0u; i < keep; i++)
            acc += oob[i];
        trim_noise = acc / keep;
    } else if (noob > 0u) {
        trim_noise = oob[noob >> 1];
    }
    const uint32_t eff_noise = (trim_noise > CW_DSP_ABS_FLOOR_PWR) ? trim_noise : CW_DSP_ABS_FLOOR_PWR;

    /* 5. Parabolic sub-bin interpolation for +-5 Hz carrier frequency readout */
    int32_t est_hz = (int32_t)dsp->bin_hz[peak_k];
    if (peak_k > 0u && peak_k + 1u < CW_DSP_BINS && peak_p > eff_noise) {
        /* Use log2(power) (dB) parabola — optimal for Hann-windowed tones! */
        const int32_t y_l = (int32_t)log2_q4(dsp->bin_pwr[peak_k - 1u] + 1u);
        const int32_t y_c = (int32_t)log2_q4(dsp->bin_pwr[peak_k]      + 1u);
        const int32_t y_r = (int32_t)log2_q4(dsp->bin_pwr[peak_k + 1u] + 1u);
        const int32_t den = 2 * (y_l - 2 * y_c + y_r);
        if (den != 0) {
            int32_t num = (y_l - y_r) * (int32_t)CW_DSP_BIN_STEP_HZ;
            int32_t df  = num / den;
            if (df >  (int32_t)(CW_DSP_BIN_STEP_HZ / 2u)) df =  (int32_t)(CW_DSP_BIN_STEP_HZ / 2u);
            if (df < -(int32_t)(CW_DSP_BIN_STEP_HZ / 2u)) df = -(int32_t)(CW_DSP_BIN_STEP_HZ / 2u);
            est_hz += df;
        }
    }
    dsp->peak_hz   = (uint16_t)est_hz;
    dsp->offset_hz = (int16_t)(est_hz - (int32_t)dsp->pitch_hz);

    /* 6. Razor-sharp +-75 Hz narrowband CW passband around pitch_hz:
     *    Accept either a global peak within +-75 Hz of pitch_hz OR an independent
     *    local spectral peak centered on pitch_hz (so a simultaneous off-pitch
     *    QRM carrier's filter skirt never triggers false decodes, while a real
     *    on-pitch station decodes right through nearby QRM!). */
    const uint32_t p_m1 = dsp->bin_pwr[CW_DSP_CENTER_BIN - 1u];
    const uint32_t p_0  = dsp->bin_pwr[CW_DSP_CENTER_BIN];
    const uint32_t p_p1 = dsp->bin_pwr[CW_DSP_CENTER_BIN + 1u];
    const int16_t  aoff = (dsp->offset_hz < 0) ? (int16_t)(-dsp->offset_hz) : dsp->offset_hz;
    const bool near_pitch = (aoff <= 75);
    const bool local_peak = (p_0 >= p_m1 && p_0 >= p_p1);

    uint32_t c_pwr = p_0;
    if (near_pitch) {
        if (p_m1 > c_pwr) c_pwr = (c_pwr + p_m1) >> 1;
        if (p_p1 > c_pwr) c_pwr = (c_pwr + p_p1) >> 1;
    }

    dsp->noise_bin_pwr = eff_noise;
    dsp->center_pwr    = c_pwr;
    dsp->peak_pwr      = peak_p;
    dsp->peak_bin      = peak_k;
    dsp->peak_snr_hdb  = power_ratio_to_hdb(peak_p, eff_noise);
    dsp->tone_snr_hdb  = (near_pitch || local_peak) ? power_ratio_to_hdb(c_pwr, eff_noise) : 0u;

    /* 7. Narrowband carrier & zero-beat lock indicators:
     *    Require >= +9 dB (18 hdb) narrowband peak above trimmed OOB mean, and
     *    confirm tone_at_pitch with smoothed center power (>= +7 dB = 14 hdb)
     *    so single-block white-noise spikes & impulsive QRN are rejected while
     *    even weak S2 CW tones lock on the very first 8 ms hop! */
    const uint16_t smooth_c_snr = power_ratio_to_hdb(dsp->bin_smooth[CW_DSP_CENTER_BIN], eff_noise);
    const bool carrier_now = (dsp->peak_snr_hdb >= 18u) && (peak_p >= (CW_DSP_ABS_FLOOR_PWR * 4u));
    dsp->carrier_present = carrier_now;
    dsp->tone_at_pitch   = (near_pitch || local_peak) &&
                           (dsp->tone_snr_hdb >= 16u) &&
                           (smooth_c_snr >= 14u) &&
                           (c_pwr >= (CW_DSP_ABS_FLOOR_PWR * 3u));

    if (carrier_now) {
        dsp->carrier_hold_ticks = 90u; /* ~720 ms hold across inter-element gaps */
        dsp->held_offset_hz     = dsp->offset_hz;
        dsp->held_peak_hz       = dsp->peak_hz;
        dsp->zero_beat_lock     = (aoff <= 35);
    } else {
        if (dsp->carrier_hold_ticks > 0u) {
            dsp->carrier_hold_ticks--;
        } else {
            dsp->held_offset_hz = 0;
            dsp->held_peak_hz   = dsp->pitch_hz;
        }
        dsp->zero_beat_lock = false;
    }

    /* 8. Normalize 13 CWT spectrum bars to 0..15 (0..+30 dB above noise floor) */
    for (uint8_t k = 0u; k < CW_DSP_BINS; k++) {
        const uint16_t hdb = power_ratio_to_hdb(dsp->bin_smooth[k], eff_noise);
        /* Map 4..64 hdb (2..32 dB) -> 0..15 px */
        uint8_t b = (hdb > 4u) ? (uint8_t)((hdb - 4u) >> 2) : 0u;
        if (b > 15u) b = 15u;
        dsp->bars[k] = b;

        if (b >= dsp->peak_bars[k]) {
            dsp->peak_bars[k] = b;
            dsp->peak_age[k]  = 18u; /* ~144 ms peak hold */
        } else if (dsp->peak_age[k] > 0u) {
            dsp->peak_age[k]--;
        } else if (dsp->peak_bars[k] > 0u) {
            dsp->peak_bars[k]--;
        }
    }
}

#ifndef HOST_TEST

/* ---- Hardware TIM3 + ADC1 (PA4 + CH8 Battery) + DMA1_CH1 Capture -------- */
#define RX_RING_PAIRS   128u   /* 128 pairs = 16.0 ms @ 8 kHz (power of 2) */
#define RX_RING_MASK    (RX_RING_PAIRS - 1u)
#define RX_DMA_CH       LL_DMA_CHANNEL_1
#define RX_ADC_CH4      4u
#define RX_ADC_CH8      8u
/* DAC1 EN1 + BOFF1 (output buffer OFF = high-Z 2048 mid-rail bias on PA4) */
#define RX_DAC_BIAS     (DAC_CR_EN1 | DAC_CR_BOFF1 | DAC_CR_TEN1 | DAC_CR_TSEL1)

/* All zero-initialized -> lives in .bss (0 B in pre-overlay .data). */
static uint16_t      s_rx_ring[2u * RX_RING_PAIRS];
static volatile bool s_rx_dsp_run;
static uint32_t      s_rx_last_wr;
static uint32_t      s_rx_acc_samples;
static uint32_t      s_rx_last_prog_ms;

static struct {
    uint32_t moder_pa4, clocks_added, dac_cr, dac_dhr;
    uint32_t adc_cr1, adc_cr2, sqr1, sqr3, smpr3;
} s_rx_saved;

static inline uint32_t rx_wr_pair(void)
{
    return ((2u * RX_RING_PAIRS - LL_DMA_GetDataLength(DMA1, RX_DMA_CH)) >> 1) & RX_RING_MASK;
}

void CW_RxDspStart(uint16_t pitch_hz)
{
    if (s_rx_dsp_run) {
        if (gCwRxDsp.pitch_hz != pitch_hz)
            CW_RxDspSetPitch(&gCwRxDsp, pitch_hz);
        return;
    }

    CW_RxDspInit(&gCwRxDsp, pitch_hz);

    /* One normal battery read first to seed battery slots cleanly */
    LL_ADC_REG_StartConversionSWStart(ADC1);
    for (uint32_t n = 0u; n < 20000u && !LL_ADC_IsActiveFlag_EOS(ADC1); n++) {}
    const uint16_t batt = LL_ADC_REG_ReadConversionData12(ADC1);
    LL_ADC_ClearFlag_EOS(ADC1);

    s_rx_saved.moder_pa4    = GPIOA->MODER & (3u << (2u * 4u));
    s_rx_saved.clocks_added = (RCC_APBENR1_DACEN | RCC_APBENR1_TIM3EN) & ~RCC->APBENR1;
    RCC->APBENR1           |= RCC_APBENR1_DACEN | RCC_APBENR1_TIM3EN;
    s_rx_saved.dac_cr       = DAC1->CR;
    s_rx_saved.dac_dhr      = DAC1->DHR12R1;
    s_rx_saved.adc_cr1      = ADC1->CR1;
    s_rx_saved.adc_cr2      = ADC1->CR2;
    s_rx_saved.sqr1         = ADC1->SQR1;
    s_rx_saved.sqr3         = ADC1->SQR3;
    s_rx_saved.smpr3        = ADC1->SMPR3;

    /* PA4 analog, biased gently at mid-scale by unbuffered DAC1 (high-Z!).
     * Configure BOFF1 + TEN1 + TSEL1 while EN1=0, then enable EN1. */
    GPIOA->MODER  |= (3u << (2u * 4u));
    DAC1->CR       = RX_DAC_BIAS & ~DAC_CR_EN1;
    DAC1->CR       = RX_DAC_BIAS;
    DAC1->DHR12R1  = 2048u;
    DAC1->SWTRIGR  = 1u;

    for (uint32_t i = 0u; i < RX_RING_PAIRS; i++) {
        s_rx_ring[2u * i]      = 2048u;
        s_rx_ring[2u * i + 1u] = batt;
    }

    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_DMA1);
    LL_APB1_GRP2_EnableClock(LL_APB1_GRP2_PERIPH_SYSCFG);
    LL_DMA_DisableChannel(DMA1, RX_DMA_CH);
    LL_SYSCFG_SetDMARemap(DMA1, RX_DMA_CH, LL_SYSCFG_DMA_MAP_ADC1);
    LL_DMA_ConfigTransfer(DMA1, RX_DMA_CH,
                          LL_DMA_DIRECTION_PERIPH_TO_MEMORY |
                          LL_DMA_MODE_CIRCULAR |
                          LL_DMA_PERIPH_NOINCREMENT |
                          LL_DMA_MEMORY_INCREMENT |
                          LL_DMA_PDATAALIGN_HALFWORD |
                          LL_DMA_MDATAALIGN_HALFWORD |
                          LL_DMA_PRIORITY_MEDIUM);
    LL_DMA_SetPeriphAddress(DMA1, RX_DMA_CH, (uint32_t)&ADC1->DR);
    LL_DMA_SetMemoryAddress(DMA1, RX_DMA_CH, (uint32_t)s_rx_ring);
    LL_DMA_SetDataLength(DMA1, RX_DMA_CH, 2u * RX_RING_PAIRS);
    LL_DMA_EnableChannel(DMA1, RX_DMA_CH);

    /* Configure ADC1 for 2-channel regular scan (CH4 PA4, CH8 Battery),
     * triggered by TIM3 TRGO @ 8 kHz, DMA unlimited circular. */
    const uint32_t smp8 = (s_rx_saved.smpr3 >> 24) & 7u;
    ADC1->SMPR3 = (s_rx_saved.smpr3 & ~(7u << 12)) | (smp8 << 12);
    ADC1->SQR3  = (s_rx_saved.sqr3 & ~0x3FFu) | RX_ADC_CH4 | (RX_ADC_CH8 << ADC_SQR3_SQ2_Pos);
    ADC1->SQR1  = (s_rx_saved.sqr1 & ~ADC_SQR1_L) | (1u << ADC_SQR1_L_Pos);
    ADC1->CR1   = s_rx_saved.adc_cr1 | ADC_CR1_SCAN;
    LL_ADC_REG_SetTriggerSource(ADC1, LL_ADC_REG_TRIG_EXT_TIM3_TRGO);
    LL_ADC_REG_SetDMATransfer(ADC1, LL_ADC_REG_DMA_TRANSFER_UNLIMITED);
    LL_ADC_REG_StartConversionExtTrig(ADC1, LL_ADC_REG_TRIG_EXT_RISING);

    /* TIM3: 48 MHz / 6000 = 8,000 Hz TRGO update */
    LL_TIM_DisableCounter(TIM3);
    LL_TIM_SetPrescaler(TIM3, 0u);
    LL_TIM_SetAutoReload(TIM3, (SystemCoreClock / CW_DSP_RATE_HZ) - 1u);
    LL_TIM_SetTriggerOutput(TIM3, LL_TIM_TRGO_UPDATE);
    LL_TIM_SetCounter(TIM3, 0u);
    s_rx_last_wr      = 0u;
    s_rx_acc_samples  = 0u;
    s_rx_last_prog_ms = SCHEDULER_NowMs();
    LL_TIM_EnableCounter(TIM3);
    s_rx_dsp_run      = true;
}

void CW_RxDspStop(void)
{
    if (!s_rx_dsp_run)
        return;
    s_rx_dsp_run = false;

    LL_TIM_DisableCounter(TIM3);
    for (volatile uint32_t n = 0u; n < 400u; n++) {} /* let any in-flight conv finish */
    LL_DMA_DisableChannel(DMA1, RX_DMA_CH);

    ADC1->CR2   = s_rx_saved.adc_cr2;
    ADC1->CR1   = s_rx_saved.adc_cr1;
    ADC1->SQR1  = s_rx_saved.sqr1;
    ADC1->SQR3  = s_rx_saved.sqr3;
    ADC1->SMPR3 = s_rx_saved.smpr3;
    for (volatile uint32_t n = 0u; n < 200u; n++) {}
    (void)ADC1->DR;
    ADC1->SR    = 0u;

    DAC1->CR     &= ~DAC_CR_EN1;
    DAC1->CR      = s_rx_saved.dac_cr;
    DAC1->DHR12R1 = s_rx_saved.dac_dhr;
    GPIOA->MODER  = (GPIOA->MODER & ~(3u << (2u * 4u))) | s_rx_saved.moder_pa4;
    RCC->APBENR1 &= ~s_rx_saved.clocks_added;
}

bool CW_RxDspIsRunning(void)
{
    return s_rx_dsp_run;
}

bool CW_RxDspGetBatteryRaw(uint16_t *out_adc12)
{
    if (!s_rx_dsp_run || !out_adc12)
        return false;
    const uint32_t idx = (rx_wr_pair() - 1u) & RX_RING_MASK;
    *out_adc12 = s_rx_ring[2u * idx + 1u] & 0x0FFFu;
    return true;
}

bool CW_RxDspPoll(void)
{
    if (!s_rx_dsp_run)
        return false;

    const uint32_t wr   = rx_wr_pair();
    const uint32_t diff = (wr - s_rx_last_wr) & RX_RING_MASK;
    if (diff == 0u) {
        /* Self-healing ADC/DMA stall recovery (if DMA stops > 120 ms) */
        const uint32_t now_ms = SCHEDULER_NowMs();
        if ((now_ms - s_rx_last_prog_ms) >= 120u) {
            const uint16_t pitch = gCwRxDsp.pitch_hz;
            CW_RxDspStop();
            CW_RxDspStart(pitch);
        }
        return false;
    }
    s_rx_last_wr      = wr;
    s_rx_last_prog_ms = SCHEDULER_NowMs();
    s_rx_acc_samples += diff;
    if (s_rx_acc_samples < CW_DSP_HOP_N)
        return false;
    s_rx_acc_samples = 0u;

    /* Copy the latest 128 PA4 samples in chronological order (< 15 us -> 0 DMA race) */
    uint16_t snap[CW_DSP_WIN_N];
    uint32_t rd = (wr - CW_DSP_WIN_N) & RX_RING_MASK;
    for (uint32_t i = 0u; i < CW_DSP_WIN_N; i++) {
        snap[i] = s_rx_ring[2u * rd];
        rd = (rd + 1u) & RX_RING_MASK;
    }

    CW_RxDspAnalyzeBlock(&gCwRxDsp, snap);
    return true;
}

#else /* HOST_TEST stubs */
static bool s_host_dsp_run;
void CW_RxDspStart(uint16_t pitch_hz) { CW_RxDspInit(&gCwRxDsp, pitch_hz); s_host_dsp_run = true; }
void CW_RxDspStop(void)               { s_host_dsp_run = false; }
bool CW_RxDspIsRunning(void)          { return s_host_dsp_run; }
bool CW_RxDspPoll(void)               { return false; }
bool CW_RxDspGetBatteryRaw(uint16_t *out_adc12) { (void)out_adc12; return false; }
#endif
