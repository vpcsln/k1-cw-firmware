#include "cw/cw_rf.h"
#include "cw/cw_audio.h"

#include <string.h>

#include "py32f0xx.h"
#include "py32f071_ll_gpio.h"

#include "audio.h"
#include "driver/bk4819.h"
#include "driver/bk4819-regs.h"
#include "driver/gpio.h"
#include "driver/py25q16.h"
#include "driver/system.h"
#include "helper/battery.h"
#include "misc.h"
#include "scheduler.h"
#include "settings.h"

/* ---- Hardware timing & BK4829 constants (verified on UV-K1 + tinySA) ---- */
#define CW_CYC_PER_US        48u
#define CW_RF_STEP_US        280u      /* 15 * 280 us = 4.2 ms raised-cosine RF edge */
#define CW_PA_SETTLE_US      7500u     /* 7.5 ms non-blocking PA gate bias settle    */
#define CW_GATE_VHF_US       25000u    /* 25 ms PA gate after VHF key-up             */
#define CW_GATE_UHF_US       80000u    /* 80 ms PA gate after UHF key-up             */
#define CW_SQUEEZE_THRESH    10000u    /* REG_64 threshold for 3.5mm both (<150 left, ~32767 squeeze) */
#define CW_SQUEEZE_SAT       32000u    /* REG_64 saturation plateau (active squeeze exempt from decay) */
#define CW_MIC_SETTLE_US     50000u    /* 50 ms MIC_ADC cold-wake settle holdoff     */
#define CW_ARM_IDLE_10MS     20u       /* 200 ms continuous idle to arm              */

/* Keep BK4829 AF_DAC (bit 9) OFF during TX so PA4 12-bit DAC1 plays click-free
 * sidetone with zero BK4829 DC interference, while keeping MIC_ADC/TX_DSP when
 * 3.5mm TRS squeeze detection is active. */
#define RF_R30_TX_PA_ON_NOMIC   0xC1FAu
#define RF_R30_TX_PA_OFF_NOMIC  0xC1F2u
#define RF_R30_TX_PA_ON_MIC     0xC1FEu
#define RF_R30_TX_PA_OFF_MIC    0xC1F6u

/* 16-step raised cosine (0..255) for click-free CW RF APC edges */
static const uint8_t kRaisedCos16[16] = {
      0,   3,  10,  22,  38,  58,  80, 104,
    130, 156, 180, 203, 223, 239, 250, 255
};

/* UV-K1 band boundaries (10 Hz units) matching calibration table layout */
static const struct { uint32_t lo; uint32_t hi; } kBands[7] = {
    {  1800000u,  10800000u }, /* 0: 50 MHz (wide RX from 18 MHz) */
    { 10800000u,  13700000u }, /* 1: 108 MHz */
    { 13700000u,  17400000u }, /* 2: 137 MHz (2 m) */
    { 17400000u,  35000000u }, /* 3: 174 MHz */
    { 35000000u,  40000000u }, /* 4: 350 MHz */
    { 40000000u,  47000000u }, /* 5: 400 MHz (70 cm) */
    { 47000000u, 130000000u }, /* 6: 470 MHz+ */
};

static const int8_t kDbmCorr[7] = { -15, -25, -20, -4, -7, -6, -1 };

/* Zero-initialized state (all in .bss, 0 B in pre-overlay .data). */
static uint16_t s_rssi_cal[7][4];
static uint32_t s_cyc_prev;
static uint32_t s_cyc_acc;
static bool     s_jack_armed;
static uint32_t s_jack_idle_tick;
static uint8_t  s_idle_cand;
static uint8_t  s_idle_hits;
static uint16_t s_last_reg64;
static uint16_t s_peak_reg64;
static uint16_t s_prev_reg64;
static bool     s_prev_reg64_valid;
static uint8_t  s_reg64_decay;
static uint32_t s_last_jack_us;
static uint8_t  s_last_jack_raw;
static bool     s_last_jack_valid;
static bool     s_last_jack_sess;
static uint32_t s_mic_ready_us;
static bool     s_mic_settling;
static bool     s_mic_active;
static bool     s_rx_speaker_on;
static bool     s_rx_active;
static uint32_t s_rx_last_freq;
static uint8_t  s_rx_last_band;
static uint8_t  s_rx_dac_gain;
static uint8_t  s_sq_open_thr;
static uint8_t  s_sq_close_thr;
static uint8_t  s_last_agc;
static bool     s_agc_valid;

/* Non-blocking RX speaker fade-in state machine (keeps paddles live at 1 kHz!) */
typedef enum {
    RX_FADE_IDLE = 0,
    RX_FADE_WAIT_AMP,
    RX_FADE_RAMP_DAC
} rx_fade_st_t;

static rx_fade_st_t s_rx_fade_st;
static uint16_t     s_rx_fade_base;
static uint8_t      s_rx_fade_cur;
static uint8_t      s_rx_fade_tgt;
static uint32_t     s_rx_fade_next_us;

/* ---- 48 MHz SysTick cycle accumulator ----------------------------------- */
void CW_RF_CycReset(void)
{
    s_cyc_prev = SysTick->VAL;
    s_cyc_acc  = 0u;
}

uint32_t CW_RF_CycNow(void)
{
    const uint32_t v = SysTick->VAL;
    s_cyc_acc += (v <= s_cyc_prev) ? (s_cyc_prev - v)
                                   : (s_cyc_prev + (SysTick->LOAD + 1u - v));
    s_cyc_prev = v;
    return s_cyc_acc;
}

uint32_t CW_RF_NowUs(void)
{
    uint32_t t1, t2, sv, pend;
    do {
        t1   = SCHEDULER_GetTick10ms();
        sv   = SysTick->VAL;
        pend = (SCB->ICSR & SCB_ICSR_PENDSTSET_Msk);
        t2   = SCHEDULER_GetTick10ms();
    } while (t1 != t2);

    const uint32_t load = SysTick->LOAD + 1u;
    if (pend && sv > (load >> 1))
        t1++;
    uint32_t sub = (load - sv) / CW_CYC_PER_US;
    if (sub >= 10000u)
        sub = 9999u;
    return t1 * 10000u + sub;
}

void CW_RF_DelayUs(uint32_t us)
{
    const uint32_t t0 = CW_RF_CycNow();
    const uint32_t dt = us * CW_CYC_PER_US;
    while ((CW_RF_CycNow() - t0) < dt) {}
}

/* ---- Fast bit-banged BK4829 SPI (~2.8 MHz SCK, ~9.5 us/write) ----------- */
static inline __attribute__((always_inline)) void spi_w_delay(void)
{
    __asm volatile ("nop\n nop\n");
}

static inline __attribute__((always_inline)) void spi_cs_delay(void)
{
    __asm volatile ("nop\n nop\n nop\n nop\n");
}

static __attribute__((noinline)) void spi_r_delay(void)
{
    __asm volatile (
        "nop\n nop\n nop\n nop\n nop\n nop\n"
        "nop\n nop\n nop\n nop\n nop\n nop\n"
    );
}

static void fast_write(uint8_t reg, uint16_t val)
{
    uint32_t word = (((uint32_t)(reg & 0x7Fu) << 16) | val) << 8;
    GPIOF->BSRR = LL_GPIO_PIN_9;
    GPIOB->BRR  = LL_GPIO_PIN_8;
    spi_cs_delay();
    GPIOF->BRR  = LL_GPIO_PIN_9;
    spi_cs_delay();
    for (int i = 24; i != 0; i--) {
        GPIOB->BSRR = ((int32_t)word < 0) ? LL_GPIO_PIN_9 : (LL_GPIO_PIN_9 << 16);
        word <<= 1;
        spi_w_delay();
        GPIOB->BSRR = LL_GPIO_PIN_8;
        spi_w_delay();
        GPIOB->BRR  = LL_GPIO_PIN_8;
    }
    spi_cs_delay();
    GPIOF->BSRR = LL_GPIO_PIN_9;
    spi_cs_delay();
    GPIOB->BSRR = LL_GPIO_PIN_8 | LL_GPIO_PIN_9;
}

static uint16_t fast_read(uint8_t reg)
{
    uint8_t cmd = (uint8_t)(reg | 0x80u);
    GPIOF->BSRR = LL_GPIO_PIN_9;
    GPIOB->BRR  = LL_GPIO_PIN_8;
    spi_r_delay();
    GPIOF->BRR  = LL_GPIO_PIN_9;
    spi_r_delay();
    for (uint8_t i = 0u; i < 8u; i++) {
        if (cmd & 0x80u) GPIOB->BSRR = LL_GPIO_PIN_9;
        else             GPIOB->BRR  = LL_GPIO_PIN_9;
        cmd <<= 1;
        spi_r_delay();
        GPIOB->BSRR = LL_GPIO_PIN_8;
        spi_r_delay();
        GPIOB->BRR  = LL_GPIO_PIN_8;
    }
    GPIOB->MODER &= ~(3u << (2u * 9u));
    CW_RF_DelayUs(1u);
    uint16_t v = 0u;
    for (uint8_t i = 0u; i < 16u; i++) {
        v = (uint16_t)((v << 1) | ((GPIOB->IDR >> 9) & 1u));
        GPIOB->BSRR = LL_GPIO_PIN_8;
        spi_r_delay();
        GPIOB->BRR  = LL_GPIO_PIN_8;
        spi_r_delay();
    }
    GPIOB->MODER |= (1u << (2u * 9u));
    spi_r_delay();
    GPIOF->BSRR = LL_GPIO_PIN_9;
    spi_r_delay();
    GPIOB->BSRR = LL_GPIO_PIN_8 | LL_GPIO_PIN_9;
    return v;
}

static void fast_sync_cache(void)
{
    (void)BK4819_ReadRegister(BK4819_REG_30);
    (void)BK4819_ReadRegister(BK4819_REG_47);
}

/* ---- Read-only factory calibration loader (0x010000) -------------------- */
void CW_RF_LoadCalibration(void)
{
    PY25Q16_ReadBuffer(0x0100C0u, s_rssi_cal[3], 8u);
    memcpy(s_rssi_cal[4], s_rssi_cal[3], 8u);
    memcpy(s_rssi_cal[5], s_rssi_cal[3], 8u);
    memcpy(s_rssi_cal[6], s_rssi_cal[3], 8u);

    PY25Q16_ReadBuffer(0x0100C8u, s_rssi_cal[0], 8u);
    memcpy(s_rssi_cal[1], s_rssi_cal[0], 8u);
    memcpy(s_rssi_cal[2], s_rssi_cal[0], 8u);

    PY25Q16_ReadBuffer(0x010140u, gBatteryCalibration, 12u);
    if (gBatteryCalibration[0] >= 5000u) {
        gBatteryCalibration[0] = 1900u;
        gBatteryCalibration[1] = 2000u;
    }
    if (gBatteryCalibration[3] < 1500u || gBatteryCalibration[3] > 3500u)
        gBatteryCalibration[3] = 2000u;
    gBatteryCalibration[5] = 2300u;

    struct {
        int16_t  xtal_low;
        uint16_t r1f8a;
        uint16_t r1f8c;
        uint8_t  vol_gain;
        uint8_t  dac_gain;
    } __attribute__((packed)) misc;

    PY25Q16_ReadBuffer(0x010188u, &misc, sizeof(misc));
    gEeprom.BK4819_XTAL_FREQ_LOW = (misc.xtal_low >= -1000 && misc.xtal_low <= 1000) ? misc.xtal_low : 0;
    gEeprom.VOLUME_GAIN          = (misc.vol_gain < 64u) ? misc.vol_gain : 58u;
    gEeprom.DAC_GAIN             = (misc.dac_gain < 16u) ? misc.dac_gain : 8u;
    gEeprom.ROGER                = ROGER_MODE_OFF;

    s_rx_dac_gain  = 15u;
    s_sq_open_thr  = 95u;
    s_sq_close_thr = 89u;

    BK4819_WriteRegister(BK4819_REG_3B, (uint16_t)(22656 + gEeprom.BK4819_XTAL_FREQ_LOW));
}

static void apply_xtal_cal(int16_t xtal_cal)
{
    int32_t val = 22656 + (int32_t)gEeprom.BK4819_XTAL_FREQ_LOW + (int32_t)xtal_cal;
    if (val < 0)     val = 0;
    if (val > 65535) val = 65535;
    BK4819_WriteRegister(BK4819_REG_3B, (uint16_t)val);
}

uint16_t CW_RF_ScaleTone(uint16_t hz)
{
    if (hz == 0u)
        return 0u;
    return (uint16_t)((((uint32_t)hz * 1353245u) + (1u << 16)) >> 17);
}

/* ---- Band, power calibration, and TX guard helpers ---------------------- */
uint8_t CW_RF_GetBand(uint32_t freq_10hz)
{
    for (int i = 6; i >= 0; i--) {
        if (freq_10hz >= kBands[i].lo)
            return (uint8_t)i;
    }
    return 0u;
}

bool CW_RF_IsRxValid(uint32_t freq_10hz)
{
    if (freq_10hz < 1800000u || freq_10hz > 130000000u)
        return false;
    if (freq_10hz >= 63000000u && freq_10hz < 84000000u)
        return false; /* BK4829 VCO gap */
    return true;
}

bool CW_RF_IsTxAllowed(uint32_t freq_10hz, bool unlocked)
{
    if (!CW_RF_IsRxValid(freq_10hz))
        return false;
    if (unlocked)
        return true;
    /* Standard amateur bands: 10m, 6m, 4m, 2m, 1.25m, 70cm */
    if (freq_10hz >=  2800000u && freq_10hz <=  2970000u) return true;
    if (freq_10hz >=  5000000u && freq_10hz <=  5400000u) return true;
    if (freq_10hz >=  7000000u && freq_10hz <=  7050000u) return true;
    if (freq_10hz >= 14400000u && freq_10hz <= 14800000u) return true;
    if (freq_10hz >= 22200000u && freq_10hz <= 22500000u) return true;
    if (freq_10hz >= 42000000u && freq_10hz <= 45000000u) return true;
    return false;
}

int16_t CW_RF_RssiToDbm(uint16_t raw_rssi, uint32_t freq_10hz)
{
    const uint8_t band = CW_RF_GetBand(freq_10hz);
    int16_t dbm = (int16_t)((int16_t)(raw_rssi >> 1) - 160 + kDbmCorr[band]);
    if (dbm < -150) dbm = -150;
    if (dbm > -30)  dbm = -30;
    return dbm;
}

static uint8_t calc_tx_power_setting(uint32_t freq_10hz, uint8_t pwr)
{
    static const uint8_t div_vhf[6] = { 20, 15, 10, 8, 6, 4 };
    static const uint8_t div_uhf[6] = { 25, 19, 13, 9, 6, 4 };

    if (pwr >= CW_PWR_COUNT)
        pwr = CW_PWR_LOW1;

    const uint8_t band = CW_RF_GetBand(freq_10hz);
    const uint8_t op   = (pwr == CW_PWR_HIGH) ? 2u : (pwr == CW_PWR_MID ? 1u : 0u);
    uint8_t txp[3];
    PY25Q16_ReadBuffer(0x0100D0u + (uint32_t)band * 16u + (uint32_t)op * 3u, txp, 3u);
    if (txp[0] == 0xFFu || txp[1] == 0xFFu || txp[2] == 0xFFu) {
        txp[0] = txp[1] = txp[2] = (op == 2u) ? 0x8Cu : (op == 1u ? 0x64u : 0x32u);
    }

    const uint8_t *divs = (band == 2u) ? div_vhf : div_uhf;
    for (uint8_t i = 0u; i < 3u; i++) {
        if (pwr < 6u)
            txp[i] = (uint8_t)(((uint16_t)txp[i] * (pwr == 5u ? 3u : 4u)) / divs[pwr]);
        else
            txp[i] = (uint8_t)((txp[i] <= 231u) ? (txp[i] + 24u) : 255u);
    }

    const int32_t lo  = (int32_t)kBands[band].lo;
    const int32_t hi  = (int32_t)kBands[band].hi;
    const int32_t mid = (lo + hi) / 2;
    const int32_t f   = (int32_t)freq_10hz;

    if (f <= lo) return txp[0];
    if (f >= hi) return txp[2];
    if (f <= mid) {
        int32_t v = (int32_t)txp[0] + (((int32_t)txp[1] - (int32_t)txp[0]) * (f - lo)) / (mid - lo);
        return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
    }
    int32_t v = (int32_t)txp[1] + (((int32_t)txp[2] - (int32_t)txp[1]) * (f - mid)) / (hi - mid);
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

/* ---- Click-free non-blocking RX speaker amp helpers --------------------- */
void CW_RF_CancelRxFade(void)
{
    s_rx_fade_st = RX_FADE_IDLE;
}

static void speaker_mute_off(void)
{
    s_rx_fade_st    = RX_FADE_IDLE;
    AUDIO_AudioPathOff();
    gEnableSpeaker  = false;
    s_rx_speaker_on = false;
    const uint16_t r48 = BK4819_ReadRegister(BK4819_REG_48);
    BK4819_WriteRegister(BK4819_REG_48, r48 & 0xFFF0u);
}

void CW_RF_MuteSpeaker(void)
{
    const bool was_on = s_rx_speaker_on || gEnableSpeaker;
    speaker_mute_off();
    if (was_on)
        CW_RF_DelayUs(2000u); /* let PA8 speaker amp finish shutting down silently */
}

static void speaker_fade_in_begin(void)
{
    const uint16_t r48 = BK4819_ReadRegister(BK4819_REG_48);
    s_rx_fade_base    = r48 & 0xFFF0u;
    s_rx_fade_tgt     = s_rx_dac_gain ? s_rx_dac_gain : 15u;
    s_rx_fade_cur     = 0u;
    BK4819_WriteRegister(BK4819_REG_48, s_rx_fade_base);
    s_rx_speaker_on   = true;
    s_rx_fade_st      = RX_FADE_WAIT_AMP;
    s_rx_fade_next_us = CW_RF_NowUs() + 20000u; /* 20 ms silent AF DC settle */
}

void CW_RF_ServiceRxFade(void)
{
    if (s_rx_fade_st == RX_FADE_IDLE)
        return;

    const uint32_t now = CW_RF_NowUs();
    if ((int32_t)(now - s_rx_fade_next_us) < 0)
        return;

    if (s_rx_fade_st == RX_FADE_WAIT_AMP) {
        AUDIO_AudioPathOn();
        gEnableSpeaker    = true;
        s_rx_fade_cur     = 0u;
        s_rx_fade_st      = RX_FADE_RAMP_DAC;
        s_rx_fade_next_us = now + 8000u; /* 8 ms speaker amp wake at gain=0 */
        return;
    }

    /* RX_FADE_RAMP_DAC: 1 dB/step smooth 15 ms DAC fade-in (100% non-blocking!) */
    if (s_rx_fade_cur < s_rx_fade_tgt) {
        s_rx_fade_cur++;
        fast_write(BK4819_REG_48, (uint16_t)(s_rx_fade_base | s_rx_fade_cur));
        s_rx_fade_next_us = now + 1000u;
    } else {
        s_rx_fade_st = RX_FADE_IDLE;
    }
}

static void setup_agc(uint8_t agc_mode)
{
    if (s_agc_valid && s_last_agc == agc_mode)
        return;
    s_agc_valid = true;
    s_last_agc  = agc_mode;
    if (agc_mode == CW_AGC_MAN) {
        BK4819_WriteRegister(BK4819_REG_7E, 0x302Eu | (1u << 15)); /* disable AGC */
        BK4819_WriteRegister(BK4819_REG_13, 0x03DFu);
    } else {
        BK4819_WriteRegister(BK4819_REG_10, 0x0318u);
        BK4819_WriteRegister(BK4819_REG_11, 0x033Au);
        BK4819_WriteRegister(BK4819_REG_12, 0x03DBu);
        BK4819_WriteRegister(BK4819_REG_13, 0x03DFu);
        BK4819_WriteRegister(BK4819_REG_14, 0x0210u);
        if (agc_mode == CW_AGC_FAST)
            BK4819_WriteRegister(BK4819_REG_49, 0x2AB0u);
        else if (agc_mode == CW_AGC_SLOW)
            BK4819_WriteRegister(BK4819_REG_49, 0x2ABFu);
        else
            BK4819_WriteRegister(BK4819_REG_49, 0x2AB2u);
        BK4819_WriteRegister(BK4819_REG_7B, 0x73DCu);
        BK4819_WriteRegister(BK4819_REG_7E, 0x302Eu);
    }
}

static uint32_t compute_rx_tune_10hz(uint32_t freq_10hz, int16_t rit_10hz, uint16_t pitch_hz)
{
    /* Zero-IF USB product detector: tune below carrier by pitch_hz so an
     * incoming carrier at freq_10hz beats cleanly at pitch_hz. */
    int32_t tune = (int32_t)freq_10hz + (int32_t)rit_10hz - (int32_t)(pitch_hz / 10u);
    if (tune < 1800000)   tune = 1800000;
    if (tune > 130000000) tune = 130000000;
    return (uint32_t)tune;
}

/* ---- Pure CW RX Mode ---------------------------------------------------- */
void CW_RF_EnterRx(uint32_t freq_10hz, int16_t rit_10hz, uint16_t pitch_hz,
                   uint8_t squelch, uint8_t agc_mode, int16_t xtal_cal)
{
    CW_AudioStop();
    speaker_mute_off();
    s_mic_active      = false;
    s_mic_settling    = false;
    s_last_jack_valid = false;

    BK4819_ToggleGpioOut(BK4819_GPIO1_PIN29_PA_ENABLE, false);
    BK4819_ToggleGpioOut(BK4819_GPIO5_PIN1_RED, false);
    BK4819_ToggleGpioOut(BK4819_GPIO6_PIN2_GREEN, false);
    BK4819_WriteRegister(BK4819_REG_70, 0x0000u);
    BK4819_WriteRegister(BK4819_REG_71, 0x0000u);
    BK4819_ExitTxMute();
    BK4819_DisableVox();
    BK4819_DisableScramble();
    BK4819_SetCompander(0u);

    const uint32_t rx_freq = compute_rx_tune_10hz(freq_10hz, rit_10hz, pitch_hz);

    apply_xtal_cal(xtal_cal);
    BK4819_SetFrequency(rx_freq);

    /* Pure CW zero-IF baseband path (AF=5, narrowest ~1.7 kHz IF filter) */
    const uint16_t r31 = BK4819_ReadRegister(0x31u);
    BK4819_WriteRegister(0x31u, (uint16_t)(r31 & 0xFFFEu)); /* AM demod off */
    BK4819_WriteRegister(0x42u, 0x6B5Au);
    BK4819_WriteRegister(0x2Au, 0x7400u);
    BK4819_WriteRegister(0x2Bu, 0x0000u);
    BK4819_WriteRegister(0x2Fu, 0x9890u);
    BK4819_WriteRegister(0x54u, 0x9009u);
    BK4819_WriteRegister(0x55u, 0x31A9u);
    BK4819_WriteRegister(BK4819_REG_43, 0x0058u); /* narrowest ~1.7 kHz IF */

    /* Disable RX AF noise gate so weak CW signals are never chopped */
    const uint16_t r28 = BK4819_ReadRegister(BK4819_REG_28);
    BK4819_WriteRegister(BK4819_REG_28, (uint16_t)(r28 & ~(1u << 8)));

    BK4819_WriteRegister(BK4819_REG_3D, 0x0000u); /* zero-IF */
    const uint16_t r73 = BK4819_ReadRegister((BK4819_REGISTER_t)0x73u);
    BK4819_WriteRegister((BK4819_REGISTER_t)0x73u, (uint16_t)(r73 | (1u << 4))); /* AFC off */

    BK4819_SetAF(BK4819_AF_BASEBAND2); /* AF=5 USB baseband */
    BK4819_SetRxAudioGain();
    const uint16_t r48 = BK4819_ReadRegister(BK4819_REG_48);
    s_rx_dac_gain = 15u;
    BK4819_WriteRegister(BK4819_REG_48, (uint16_t)(r48 & 0xFFF0u));

    /* Pure RSSI squelch (noise & glitch gates disabled) using UV-K1 factory cal */
    uint8_t open_rssi = 0u, close_rssi = 0u;
    if (squelch > 0u) {
        const uint8_t s    = (squelch > 9u) ? 9u : squelch;
        const uint8_t band = CW_RF_GetBand(rx_freq);
        const uint32_t base = (band < 3u) ? 0x010060u : 0x010000u;
        PY25Q16_ReadBuffer(base + s, &open_rssi, 1u);
        PY25Q16_ReadBuffer(base + 0x10u + s, &close_rssi, 1u);
        if (open_rssi == 0u || open_rssi == 0xFFu) {
            open_rssi  = (uint8_t)(95u + s * 12u);
            close_rssi = (uint8_t)(open_rssi - 6u);
        } else if (close_rssi == 0xFFu || close_rssi >= open_rssi) {
            close_rssi = (open_rssi > 4u) ? (uint8_t)(open_rssi - 4u) : 1u;
        }
    }
    s_sq_open_thr  = open_rssi;
    s_sq_close_thr = close_rssi;
    BK4819_SetupSquelch(open_rssi, close_rssi, 127u, 127u, 255u, 255u);
    /* Restore AF_BASEBAND2 (SetupSquelch sets AF_MUTE & calls RX_TurnOn!) */
    BK4819_SetAF(BK4819_AF_BASEBAND2);

    BK4819_PickRXFilterPathBasedOnFrequency(rx_freq);
    BK4819_ToggleGpioOut(BK4819_GPIO0_PIN28_RX_ENABLE, true);
    BK4819_RX_TurnOn();

    s_agc_valid = false;
    setup_agc(agc_mode);

    s_rx_active    = true;
    s_rx_last_freq = rx_freq;
    s_rx_last_band = CW_RF_GetBand(rx_freq);

    if (squelch == 0u) {
        speaker_fade_in_begin();
        BK4819_ToggleGpioOut(BK4819_GPIO6_PIN2_GREEN, true);
    }
}

/* ---- Zero-Mute Smooth Live VFO Retuning (~40 us SPI, continuous audio!) - */
bool CW_RF_TuneRxFast(uint32_t freq_10hz, int16_t rit_10hz, uint16_t pitch_hz,
                      uint8_t squelch, uint8_t agc_mode, int16_t xtal_cal)
{
    const uint32_t rx_freq = compute_rx_tune_10hz(freq_10hz, rit_10hz, pitch_hz);
    const uint8_t  band    = CW_RF_GetBand(rx_freq);

    if (!s_rx_active || band != s_rx_last_band ||
        ((rx_freq < 28000000u) != (s_rx_last_freq < 28000000u)))
    {
        CW_RF_EnterRx(freq_10hz, rit_10hz, pitch_hz, squelch, agc_mode, xtal_cal);
        return false;
    }

    if (rx_freq == s_rx_last_freq)
        return true;

    /* Reliable zero-mute fast VFO retune (~1.2 ms VCO/PLL lock, zero pop!):
     * Write REG_38/39, pulse REG_30 = 0x0200 (keeps AF_DAC bit 9 ON so AF_OUT
     * DC bias never drops while cleanly resetting VCO_CALIB, PLL/VCO & RX_DSP)
     * for 50 us, then re-enable full RX (0xBFF1). Works reliably across any
     * same-band step from 10 Hz up to MHz without losing lock or muting audio! */
    fast_write(BK4819_REG_38, (uint16_t)(rx_freq & 0xFFFFu));
    fast_write(BK4819_REG_39, (uint16_t)(rx_freq >> 16));
    fast_write(BK4819_REG_30, 0x0200u);
    CW_RF_DelayUs(50u);
    fast_write(BK4819_REG_30, 0xBFF1u);
    fast_sync_cache();
    s_rx_last_freq = rx_freq;
    return true;
}

void CW_RF_SetRxSpeaker(bool on)
{
    if (on == s_rx_speaker_on)
        return;
    if (on)
        speaker_fade_in_begin();
    else
        speaker_mute_off();
}

uint16_t CW_RF_ReadRssi(void)
{
    return fast_read(BK4819_REG_67) & 0x01FFu;
}

bool CW_RF_PollSquelch(uint8_t squelch, uint32_t freq_10hz)
{
    (void)freq_10hz;
    if (squelch == 0u || s_sq_open_thr == 0u)
        return true;
    const uint16_t rssi = CW_RF_ReadRssi();
    return s_rx_speaker_on ? (rssi >= s_sq_close_thr) : (rssi >= s_sq_open_thr);
}

void CW_RF_SetGreenLed(bool on) { BK4819_ToggleGpioOut(BK4819_GPIO6_PIN2_GREEN, on); }
void CW_RF_SetRedLed(bool on)   { BK4819_ToggleGpioOut(BK4819_GPIO5_PIN1_RED, on);   }

/* ---- Fast CW Sub-Band RSSI Sweep for Pan-Tuner -------------------------- */
void CW_RF_BandScan(uint32_t start_10hz, uint32_t step_10hz,
                    uint8_t count, uint16_t *out_rssi)
{
    if (!out_rssi || count == 0u)
        return;

    const bool was_spk = s_rx_speaker_on;
    speaker_mute_off();

    const uint32_t saved_f = s_rx_last_freq;
    uint32_t f = start_10hz;
    for (uint8_t i = 0u; i < count; i++) {
        uint32_t tf = f;
        if (tf < 1800000u)   tf = 1800000u;
        if (tf > 130000000u) tf = 130000000u;
        fast_write(BK4819_REG_38, (uint16_t)(tf & 0xFFFFu));
        fast_write(BK4819_REG_39, (uint16_t)(tf >> 16));
        fast_write(BK4819_REG_30, 0x0000u);
        CW_RF_DelayUs(50u);
        fast_write(BK4819_REG_30, 0xBFF1u);
        CW_RF_DelayUs(3200u); /* 3.2 ms reliable PLL lock + RSSI detector settle */
        out_rssi[i] = fast_read(BK4819_REG_67) & 0x01FFu;
        f += step_10hz;
    }

    /* Restore exact RX frequency cleanly and fade speaker back in */
    fast_write(BK4819_REG_38, (uint16_t)(saved_f & 0xFFFFu));
    fast_write(BK4819_REG_39, (uint16_t)(saved_f >> 16));
    fast_write(BK4819_REG_30, 0x0000u);
    CW_RF_DelayUs(50u);
    fast_write(BK4819_REG_30, 0xBFF1u);
    s_rx_last_freq = saved_f;
    fast_sync_cache();

    if (was_spk)
        speaker_fade_in_begin();
}

/* ---- Pure A1A CW TX (Non-Blocking APC Raised-Cosine + DAC1 Sidetone) ---- */
static void env_apply(cw_rf_sess_t *s, uint8_t env_u8)
{
    if (env_u8 < s->env_min) {
        if (s->pa_on) {
            fast_write(BK4819_REG_30, s->r30_off);
            s->pa_on = false;
        }
        return;
    }
    const uint16_t r36 = s->lut[env_u8 >> 3];
    if (r36 != s->last_r36) {
        fast_write(BK4819_REG_36, r36);
        s->last_r36 = r36;
    }
    if (!s->pa_on) {
        fast_write(BK4819_REG_30, s->r30_on);
        s->pa_on = true;
    }
}

void CW_RF_TxBegin(cw_rf_sess_t *s, bool rf_en, uint32_t freq_10hz,
                   uint8_t power, uint16_t pitch_hz, uint8_t sidetone_vol,
                   int16_t xtal_cal, bool mic_for_squeeze)
{
    memset(s, 0, sizeof(*s));
    s->rf_en           = rf_en;
    s->freq_10hz       = freq_10hz;
    s->pitch_hz        = pitch_hz;
    s->mic_for_squeeze = mic_for_squeeze;
    s_rx_active        = false;

    speaker_mute_off();
    BK4819_ToggleGpioOut(BK4819_GPIO6_PIN2_GREEN, false);
    s->xtal_orig  = BK4819_ReadRegister(BK4819_REG_3B);
    s->reg19_orig = BK4819_ReadRegister(BK4819_REG_19);
    s->reg47_orig = BK4819_ReadRegister(BK4819_REG_47);
    s->reg48_orig = BK4819_ReadRegister(BK4819_REG_48);
    s->reg7d_orig = BK4819_ReadRegister(BK4819_REG_7D);
    s_last_reg64       = 0u;
    s_peak_reg64       = 0u;
    s_prev_reg64       = 0u;
    s_prev_reg64_valid = false;
    s_reg64_decay      = 0u;
    s_last_jack_valid  = false;
    s_mic_active      = false;
    s_mic_settling    = false;

    /* 1. Keep speaker amp OFF, shut off BK4829 AF_DAC immediately, and latch
     *    PA4 DAC1 at static 2048 DC (TIM6 parked!) right away so PA4 never sags
     *    and BK4829 AF_OUT discharge overlaps with TX SPI / PA setup! */
    BK4819_WriteRegister(BK4819_REG_70, 0x0000u);
    BK4819_WriteRegister(BK4819_REG_71, 0x0000u);
    BK4819_SetAF(BK4819_AF_MUTE);
    BK4819_WriteRegister(BK4819_REG_48, s->reg48_orig & 0xFFF0u);
    BK4819_WriteRegister(BK4819_REG_30, 0x0000u);
    CW_AudioStart(sidetone_vol, false);

    /* 2. Configure BK4829 final TX or zero-RF local REG_30 (AF_DAC stays 0!). */
    if (rf_en) {
        BK4819_ToggleGpioOut(BK4819_GPIO0_PIN28_RX_ENABLE, false);
        BK4819_ToggleGpioOut(BK4819_GPIO1_PIN29_PA_ENABLE, false);
        apply_xtal_cal(xtal_cal);

        const uint8_t txp = calc_tx_power_setting(freq_10hz, power);
        BK4819_SetupPowerAmplifier(txp, freq_10hz);
        const uint16_t pa = BK4819_ReadRegister(BK4819_REG_36);
        s->pa_bias = (uint8_t)(pa >> 8);
        s->pa_ctrl = (uint8_t)(pa & 0xFFu);
        s->r30_on  = mic_for_squeeze ? RF_R30_TX_PA_ON_MIC  : RF_R30_TX_PA_ON_NOMIC;
        s->r30_off = mic_for_squeeze ? RF_R30_TX_PA_OFF_MIC : RF_R30_TX_PA_OFF_NOMIC;

        const bool is_uhf = (freq_10hz >= 28000000u);
        s->env_min = 1u;
        uint8_t vr_top = s->pa_bias;
        if (!is_uhf && vr_top < 20u)
            vr_top = 20u; /* VHF APC turn-on floor */
        for (uint8_t i = 0u; i < 32u; i++) {
            const uint16_t vr = (uint16_t)(((uint32_t)vr_top * i + 15u) / 31u);
            s->lut[i] = (uint16_t)((vr << 8) | s->pa_ctrl);
        }

        BK4819_SetFrequency(freq_10hz);
        BK4819_WriteRegister(BK4819_REG_36, 0x0000u);
        BK4819_WriteRegister(BK4819_REG_51, 0x0000u);
        BK4819_WriteRegister(BK4819_REG_50, 0xBB18u); /* mute TX voice DSP -> pure A1A */
        if (mic_for_squeeze) {
            /* Disable MIC AGC (REG_19 bit 15 = 1) for deterministic REG_64 squeeze detection */
            BK4819_WriteRegister(BK4819_REG_19, (uint16_t)(s->reg19_orig | (1u << 15)));
            BK4819_WriteRegister(BK4819_REG_7D, (uint16_t)(0xE940u | 10u));
        }

        BK4819_WriteRegister(BK4819_REG_30, s->r30_on);
        SYSTEM_DelayMs(2);
        BK4819_WriteRegister(BK4819_REG_30, s->r30_off);
        if (mic_for_squeeze) {
            s_mic_active   = true;
            s_mic_ready_us = CW_RF_NowUs() + CW_MIC_SETTLE_US;
            s_mic_settling = true;
        }
        BK4819_WriteRegister(BK4819_REG_36, s->lut[0]);
        s->last_r36 = s->lut[0];
        BK4819_ToggleGpioOut(BK4819_GPIO1_PIN29_PA_ENABLE, true);
        BK4819_ToggleGpioOut(BK4819_GPIO5_PIN1_RED, true);
        s->pa_ready_us = CW_RF_NowUs() + CW_PA_SETTLE_US;
    } else {
        BK4819_ToggleGpioOut(BK4819_GPIO1_PIN29_PA_ENABLE, false);
        BK4819_ToggleGpioOut(BK4819_GPIO0_PIN28_RX_ENABLE, false);
        BK4819_WriteRegister(BK4819_REG_36, 0x0000u);
        BK4819_WriteRegister(BK4819_REG_50, 0xBB18u);
        if (mic_for_squeeze) {
            BK4819_WriteRegister(BK4819_REG_19, (uint16_t)(s->reg19_orig | (1u << 15)));
            BK4819_WriteRegister(BK4819_REG_7D, (uint16_t)(0xE940u | 10u));
            BK4819_WriteRegister(BK4819_REG_30, 0x0106u);
            s_mic_active   = true;
            s_mic_ready_us = CW_RF_NowUs() + CW_MIC_SETTLE_US;
            s_mic_settling = true;
        }
        s->pa_ready_us = CW_RF_NowUs();
    }

    /* 3. Let BOTH BK4829 AF_OUT discharge and PA4 coupling cap settle completely
     *    silently BEFORE opening PA8 speaker amp -> ZERO entry/first-key pop! */
    if (sidetone_vol > 0u) {
        SYSTEM_DelayMs(rf_en ? 24u : 45u);
        CW_AudioEnableSpeaker(true);
        SYSTEM_DelayMs(rf_en ? 6u : 10u); /* speaker amp silent wake at static 2048 DC */
    }

    CW_RF_CycReset();
}

void CW_RF_TxKeySet(cw_rf_sess_t *s, bool down)
{
    if (s->key_down == down)
        return;
    s->key_down = down;

    /* Studio-grade 24 kHz DAC1 sidetone starts its 5 ms raised-cosine edge
     * immediately in DMA hardware (zero blocking, zero pops!). */
    CW_AudioSetTone(down ? s->pitch_hz : 0u);

    if (s->rf_en) {
        s->rf_ramp_target  = down ? 15u : 0u;
        s->rf_ramp_next_us = CW_RF_NowUs();
        if (down)
            s->gate_pending = false;
        CW_RF_TxService(s);
    }
}

void CW_RF_TxService(cw_rf_sess_t *s)
{
    if (!s->rf_en)
        return;

    const uint32_t now_us = CW_RF_NowUs();

    if (s->rf_ramp_step != s->rf_ramp_target) {
        if (s->rf_ramp_target > s->rf_ramp_step) {
            /* Wait non-blockingly for initial PA gate bias settle before first RF */
            if ((int32_t)(now_us - s->pa_ready_us) < 0)
                return;
        }
        if ((int32_t)(now_us - s->rf_ramp_next_us) >= 0) {
            if (s->rf_ramp_step < s->rf_ramp_target)
                s->rf_ramp_step++;
            else
                s->rf_ramp_step--;

            const uint8_t env_raw = kRaisedCos16[s->rf_ramp_step];
            const uint8_t env     = (env_raw < s->env_min) ? s->env_min : env_raw;
            env_apply(s, env);
            s->rf_ramp_next_us = now_us + CW_RF_STEP_US;

            if (s->rf_ramp_step == 0u && s->rf_ramp_target == 0u) {
                const uint32_t gate_us = (s->freq_10hz >= 28000000u) ? CW_GATE_UHF_US : CW_GATE_VHF_US;
                s->gate_at_us   = now_us + gate_us;
                s->gate_pending = true;
            }
        }
    }

    if (s->gate_pending && (int32_t)(now_us - s->gate_at_us) >= 0) {
        s->gate_pending = false;
        env_apply(s, 0u);
    }
}

bool CW_RF_TxIsRampBusy(const cw_rf_sess_t *s)
{
    if (CW_AudioIsSounding())
        return true;
    return s->rf_en && (s->rf_ramp_step != s->rf_ramp_target || s->rf_ramp_step > 0u);
}

void CW_RF_TxEnd(cw_rf_sess_t *s)
{
    /* Smoothly finish any active RF ramp-down & DAC sidetone tail */
    CW_RF_TxKeySet(s, false);
    if (s->rf_en) {
        const uint32_t t0 = CW_RF_NowUs();
        while (s->rf_ramp_step > 0u && (CW_RF_NowUs() - t0) < 8000u)
            CW_RF_TxService(s);
    }

    CW_AudioStop();
    speaker_mute_off();

    fast_write(BK4819_REG_71, 0u);
    fast_write(BK4819_REG_70, 0x0000u);
    if (s->rf_en) {
        env_apply(s, 0u);
        fast_write(BK4819_REG_36, s->pa_ctrl);
        fast_write(BK4819_REG_51, 0x0000u);
    }
    fast_sync_cache();
    BK4819_ToggleGpioOut(BK4819_GPIO1_PIN29_PA_ENABLE, false);
    BK4819_ToggleGpioOut(BK4819_GPIO5_PIN1_RED, false);
    BK4819_WriteRegister(BK4819_REG_19, s->reg19_orig);
    BK4819_WriteRegister(BK4819_REG_47, s->reg47_orig);
    BK4819_WriteRegister(BK4819_REG_48, s->reg48_orig);
    BK4819_WriteRegister(BK4819_REG_7D, s->reg7d_orig);
    BK4819_WriteRegister(BK4819_REG_3B, s->xtal_orig);
    s_mic_active      = false;
    s_mic_settling    = false;
    s_last_jack_valid = false;
    BK4819_ExitTxMute();
}

/* ---- Hard Zero-RF Local Audio Session (Trainer / QSO Bot / Spot) -------- */
void CW_RF_LocalBegin(cw_rf_sess_t *s, uint8_t sidetone_vol, bool mic_for_squeeze)
{
    CW_RF_TxBegin(s, false, 14405000u, CW_PWR_LOW1, 700u, sidetone_vol, 0, mic_for_squeeze);
}

void CW_RF_LocalToneSet(cw_rf_sess_t *s, uint16_t hz)
{
    s->key_down = (hz > 0u);
    CW_AudioSetTone(hz);
}

void CW_RF_LocalService(cw_rf_sess_t *s)
{
    (void)s; /* 24 kHz DAC1 + TIM6 + DMA1_CH3 runs in hardware ISR */
}

void CW_RF_LocalSetVol(cw_rf_sess_t *s, uint8_t sidetone_vol)
{
    (void)s;
    CW_AudioSetVol(sidetone_vol);
}

void CW_RF_LocalSetMic(cw_rf_sess_t *s, bool on)
{
    if (s->rf_en || s->mic_for_squeeze == on)
        return;
    s->mic_for_squeeze = on;
    s_mic_active       = on;
    if (on) {
        BK4819_WriteRegister(BK4819_REG_19, (uint16_t)(s->reg19_orig | (1u << 15)));
        BK4819_WriteRegister(BK4819_REG_7D, (uint16_t)(0xE940u | 10u));
        BK4819_WriteRegister(BK4819_REG_30, 0x0106u);
        s_mic_ready_us = CW_RF_NowUs() + CW_MIC_SETTLE_US;
        s_mic_settling = true;
    } else {
        BK4819_WriteRegister(BK4819_REG_30, 0x0000u);
        BK4819_WriteRegister(BK4819_REG_19, s->reg19_orig);
        s_mic_settling = false;
    }
}

void CW_RF_LocalEnd(cw_rf_sess_t *s)
{
    s->key_down = false;
    CW_RF_TxEnd(s);
}

/* ---- Upper 3.5 mm TRS 4-state paddle + SIDE1/2 + PTT reader ------------- */
static bool read_squeeze_if_ready(bool in_session)
{
    if (!in_session) {
        s_prev_reg64_valid = false;
        s_reg64_decay      = 0u;
        return false;
    }
    if (s_mic_settling) {
        if ((int32_t)(CW_RF_NowUs() - s_mic_ready_us) < 0) {
            s_prev_reg64_valid = false;
            s_reg64_decay      = 0u;
            return false;
        }
        s_mic_settling = false;
    }
    CW_RF_DelayUs(60u);
    const uint16_t amp = fast_read(BK4819_REG_64) & 0x7FFFu;
    s_last_reg64 = amp;
    if (amp > s_peak_reg64)
        s_peak_reg64 = amp;

    /* Reject decaying REG_64 tail after Ring (DAH) opens (e.g. DAH->DIT or
     * squeeze release): a live Tip+Ring squeeze re-excites MIC+ every 1 ms
     * keeping REG_64 flat/rising near saturation, whereas an opened Ring lets
     * REG_64 fall monotonically (>1.56%/ms) below saturation. */
    if (amp >= CW_SQUEEZE_SAT) {
        s_reg64_decay = 0u;
    } else if (s_prev_reg64_valid) {
        const uint16_t step_drop = (uint16_t)(s_prev_reg64 >> 6);
        if ((uint32_t)amp + step_drop < (uint32_t)s_prev_reg64) {
            if (s_reg64_decay < 8u)
                s_reg64_decay++;
        } else if (amp > (uint16_t)(s_prev_reg64 + 128u)) {
            s_reg64_decay = 0u;
        }
    } else {
        s_reg64_decay = 0u;
    }
    s_prev_reg64       = amp;
    s_prev_reg64_valid = true;

    return (amp >= CW_SQUEEZE_THRESH) && (s_reg64_decay < 2u);
}

static uint8_t read_jack35_raw(bool in_session)
{
    const uint32_t shift  = 2u * 10u;
    const uint32_t mask2  = 3u << shift;
    const uint32_t pa_mod = GPIOA->MODER;
    const uint32_t pa_pup = GPIOA->PUPDR;
    const uint32_t pb_pup = GPIOB->PUPDR;
    uint8_t res = 0u;

    /* Step 1: check physical side PTT (pulls PB10 LOW) */
    GPIOB->PUPDR = (pb_pup & ~mask2) | (1u << shift);
    GPIOA->MODER = (pa_mod & ~mask2);
    GPIOA->PUPDR = (pa_pup & ~mask2) | (1u << shift);
    CW_RF_DelayUs(12u);
    if (((GPIOB->IDR >> 10) & 1u) == 0u) {
        GPIOA->MODER = pa_mod;
        GPIOA->PUPDR = pa_pup;
        GPIOB->PUPDR = pb_pup;
        s_prev_reg64_valid = false;
        s_reg64_decay      = 0u;
        res = CW_IN_PTT;
        s_last_jack_raw   = res;
        s_last_jack_us    = CW_RF_NowUs();
        s_last_jack_valid = true;
        s_last_jack_sess  = in_session;
        return res;
    }

    /* Step 2: IRQ-guarded fast 3 us PA10 discharge checks Tip (+3.3V/10 ohm)
     * with minimal energy into MIC+ when only Ring (DAH) is held; only extend
     * to the full 20 us squeeze impulse when Tip is actually closed! */
    __disable_irq();
    GPIOA->BRR   = (1u << 10);
    GPIOA->MODER = (pa_mod & ~mask2) | (1u << shift);
    GPIOB->PUPDR = (pb_pup & ~mask2) | (2u << shift);
    CW_RF_DelayUs(3u);
    const uint32_t is_tip = (GPIOB->IDR >> 10) & 1u;

    if (is_tip != 0u) {
        if (in_session)
            CW_RF_DelayUs(17u); /* complete full 20 us squeeze impulse */
        GPIOA->MODER = pa_mod;
        GPIOA->PUPDR = pa_pup;
        GPIOB->PUPDR = pb_pup;
        __enable_irq();
        res = CW_IN_LEFT;
        if (read_squeeze_if_ready(in_session))
            res = (uint8_t)(CW_IN_LEFT | CW_IN_RIGHT);
        s_last_jack_raw   = res;
        s_last_jack_us    = CW_RF_NowUs();
        s_last_jack_valid = true;
        s_last_jack_sess  = in_session;
        return res;
    }

    /* Release PA10 to floating input BEFORE re-enabling IRQs (zero overshoot!) */
    GPIOA->MODER = (pa_mod & ~mask2);
    GPIOA->PUPDR = (pa_pup & ~mask2);
    __enable_irq();

    /* Tip is open: invalidate REG_64 decay history so next Tip press starts fresh */
    s_prev_reg64_valid = false;
    s_reg64_decay      = 0u;

    /* Step 3: float PA10 with PB10 pull-down; Ring (MIC+) pulls HIGH in 150 us */
    CW_RF_DelayUs(150u);
    const uint32_t pb_pd150 = (GPIOB->IDR >> 10) & 1u;

    if (pb_pd150 != 0u) {
        /* Step 3b: verify Tip did not close during the 150 us float window
         * (3 us easily pulls Ring 2.2k LOW while Tip +3.3V/10 ohm stays HIGH). */
        __disable_irq();
        GPIOA->BRR   = (1u << 10);
        GPIOA->MODER = (pa_mod & ~mask2) | (1u << shift);
        CW_RF_DelayUs(3u);
        const uint32_t late_tip = (GPIOB->IDR >> 10) & 1u;
        if (late_tip != 0u) {
            if (in_session)
                CW_RF_DelayUs(17u); /* complete 20 us squeeze impulse if Tip closed late */
            GPIOA->MODER = pa_mod;
            GPIOA->PUPDR = pa_pup;
            GPIOB->PUPDR = pb_pup;
            __enable_irq();
            res = CW_IN_LEFT;
            if (read_squeeze_if_ready(in_session))
                res = (uint8_t)(CW_IN_LEFT | CW_IN_RIGHT);
        } else {
            /* Step 3c: discharge confirmed late_tip==0; float PA10 again for
             * 80 us to verify Ring (2.2k) persistently pulls PB10 HIGH (rejects
             * a transient Tip micro-bounce that closed and re-opened in Step 3). */
            GPIOA->MODER = (pa_mod & ~mask2);
            GPIOA->PUPDR = (pa_pup & ~mask2);
            __enable_irq();
            CW_RF_DelayUs(80u);
            const uint32_t pb_ring2 = (GPIOB->IDR >> 10) & 1u;
            GPIOA->MODER = pa_mod;
            GPIOA->PUPDR = pa_pup;
            GPIOB->PUPDR = pb_pup;
            res = (pb_ring2 != 0u) ? CW_IN_RIGHT : 0u;
        }
    } else {
        GPIOA->MODER = pa_mod;
        GPIOA->PUPDR = pa_pup;
        GPIOB->PUPDR = pb_pup;
        res = 0u;
    }

    s_last_jack_raw   = res;
    s_last_jack_us    = CW_RF_NowUs();
    s_last_jack_valid = true;
    s_last_jack_sess  = in_session;
    return res;
}

static uint8_t read_side_raw(void)
{
    uint8_t m = 0u;
    GPIOB->BSRR = LL_GPIO_PIN_6 | LL_GPIO_PIN_5 | LL_GPIO_PIN_4 | LL_GPIO_PIN_3;
    CW_RF_DelayUs(2u);
    const uint32_t idr = GPIOB->IDR;
    if ((idr & LL_GPIO_PIN_15) == 0u) m |= CW_IN_LEFT;
    if ((idr & LL_GPIO_PIN_14) == 0u) m |= CW_IN_RIGHT;
    return m;
}

uint8_t CW_RF_ReadInputsRaw(uint8_t key_cfg, bool in_session, bool jack_armed)
{
    uint8_t mask = 0u;
    const bool use_jack = (key_cfg == CW_KEY_JACK35 || key_cfg == CW_KEY_BOTH) && jack_armed;
    const bool use_side = (key_cfg == CW_KEY_SIDE   || key_cfg == CW_KEY_BOTH);

    if (use_jack) {
        mask |= read_jack35_raw(in_session);
    } else if (GPIO_IsPttPressed()) {
        mask |= CW_IN_PTT;
    }

    if (use_side)
        mask |= read_side_raw();

    return mask;
}

void CW_RF_ReadDiag(bool in_session, cw_hw_diag_t *out)
{
    if (!out) return;
    uint8_t jr;
    if (s_last_jack_valid &&
        (!in_session || s_last_jack_sess) &&
        (CW_RF_NowUs() - s_last_jack_us) < 2000u)
    {
        jr = s_last_jack_raw;
    } else {
        s_last_reg64 = 0u;
        jr = read_jack35_raw(in_session);
    }
    out->jack_raw   = (uint8_t)(jr & (CW_IN_LEFT | CW_IN_RIGHT));
    out->ptt_raw    = ((jr & CW_IN_PTT) != 0u) || GPIO_IsPttPressed();
    out->side_raw   = read_side_raw();
    out->jack_armed = s_jack_armed || s_mic_active;
    out->reg64_amp  = (jr & CW_IN_LEFT) ? s_last_reg64 : 0u;
    out->reg64_peak = s_peak_reg64;
}

void CW_RF_ResetJackArm(void)
{
    s_jack_armed      = false;
    s_jack_idle_tick  = 0u;
    s_idle_cand       = 0u;
    s_idle_hits       = 0u;
    s_last_jack_valid = false;
}

bool CW_RF_IsJackArmed(void)
{
    return s_jack_armed;
}

bool CW_RF_IsMicActive(void)
{
    return s_mic_active;
}

bool CW_RF_ServiceJackArm(uint8_t key_cfg, uint32_t tick_10ms, uint8_t *triggered_raw)
{
    if (key_cfg != CW_KEY_JACK35 && key_cfg != CW_KEY_BOTH) {
        s_jack_armed = false;
        return false;
    }

    const uint8_t raw = read_jack35_raw(false);
    if (!s_jack_armed) {
        if (raw == 0u) {
            if (s_jack_idle_tick == 0u)
                s_jack_idle_tick = tick_10ms;
            else if ((tick_10ms - s_jack_idle_tick) >= CW_ARM_IDLE_10MS)
                s_jack_armed = true;
        } else {
            s_jack_idle_tick = 0u;
        }
        s_idle_hits = 0u;
        return false;
    }

    if (raw == 0u || (raw & CW_IN_PTT) != 0u) {
        s_idle_cand = 0u;
        s_idle_hits = 0u;
        return false;
    }

    if (raw == s_idle_cand) {
        if (++s_idle_hits >= 2u) {
            s_idle_hits = 0u;
            s_idle_cand = 0u;
            if (triggered_raw)
                *triggered_raw = raw;
            return true;
        }
    } else {
        s_idle_cand = raw;
        s_idle_hits = 1u;
    }
    return false;
}
