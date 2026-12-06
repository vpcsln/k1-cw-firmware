#include "cw/cw_rf.h"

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
#define CW_RAMP_US           4200u     /* 4.2 ms raised-cosine keying edge */
#define CW_GATE_VHF_US       25000u    /* 25 ms PA gate after VHF key-up   */
#define CW_GATE_UHF_US       80000u    /* 80 ms PA gate after UHF key-up   */
#define CW_SQUEEZE_THRESH    3000u     /* REG_64 threshold for 3.5mm both  */
#define CW_ARM_IDLE_10MS     20u       /* 200 ms continuous idle to arm    */

#define RF_R30_TX_PA_ON_NOMIC   0xC3FAu
#define RF_R30_TX_PA_OFF_NOMIC  0xC3F2u
#define RF_R30_TX_PA_ON_MIC     0xC3FEu
#define RF_R30_TX_PA_OFF_MIC    0xC3F6u

/* 16-step raised cosine (0..255) for click-free CW RF edges */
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

static uint16_t s_rssi_cal[7][4];
static uint32_t s_cyc_prev;
static uint32_t s_cyc_acc;
static bool     s_jack_armed;
static uint32_t s_jack_idle_tick;
static uint8_t  s_idle_cand;
static uint8_t  s_idle_hits;
static uint16_t s_last_reg64;
static bool     s_rx_speaker_on;
static uint8_t  s_rx_dac_gain = 15u;
static uint8_t  s_sq_open_thr = 95u;
static uint8_t  s_sq_close_thr = 89u;
static uint8_t  s_last_agc = 0xFFu;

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
    uint32_t t1, t2, sv;
    do {
        t1 = SCHEDULER_GetTick10ms();
        sv = SysTick->VAL;
        t2 = SCHEDULER_GetTick10ms();
    } while (t1 != t2);

    const uint32_t load = SysTick->LOAD + 1u;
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

static uint8_t sidetone_gain_from_vol(uint8_t vol)
{
    if (vol == 0u) return 0u;
    if (vol > 15u) vol = 15u;
    /* Smooth perceptual curve mapped to REG_70 Tone1 gain (10..96) */
    static const uint8_t kVolMap[16] = {
        0, 10, 14, 19, 24, 30, 36, 43, 50, 58, 66, 74, 82, 88, 92, 96
    };
    return kVolMap[vol];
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

/* ---- Click-free speaker amp helpers ------------------------------------- */
static void speaker_mute_off(void)
{
    AUDIO_AudioPathOff();
    gEnableSpeaker  = false;
    s_rx_speaker_on = false;
    const uint16_t r48 = BK4819_ReadRegister(BK4819_REG_48);
    BK4819_WriteRegister(BK4819_REG_48, r48 & 0xFFF0u);
}

static void speaker_fade_in(void)
{
    const uint16_t r48    = BK4819_ReadRegister(BK4819_REG_48);
    const uint16_t base   = r48 & 0xFFF0u;
    const uint8_t  target = s_rx_dac_gain ? s_rx_dac_gain : 15u;
    BK4819_WriteRegister(BK4819_REG_48, base);
    SYSTEM_DelayMs(20);
    AUDIO_AudioPathOn();
    gEnableSpeaker  = true;
    s_rx_speaker_on = true;
    SYSTEM_DelayMs(10);
    for (uint8_t g = 1u; g <= target; g++) {
        BK4819_WriteRegister(BK4819_REG_48, (uint16_t)(base | g));
        SYSTEM_DelayMs(1);
    }
}

static void setup_agc(uint8_t agc_mode)
{
    if (s_last_agc == agc_mode)
        return;
    s_last_agc = agc_mode;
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

/* ---- Pure CW RX Mode ---------------------------------------------------- */
void CW_RF_EnterRx(uint32_t freq_10hz, int16_t rit_10hz, uint16_t pitch_hz,
                   uint8_t squelch, uint8_t agc_mode, int16_t xtal_cal)
{
    speaker_mute_off();

    BK4819_ToggleGpioOut(BK4819_GPIO1_PIN29_PA_ENABLE, false);
    BK4819_ToggleGpioOut(BK4819_GPIO5_PIN1_RED, false);
    BK4819_ToggleGpioOut(BK4819_GPIO6_PIN2_GREEN, false);
    BK4819_WriteRegister(BK4819_REG_70, 0x0000u);
    BK4819_WriteRegister(BK4819_REG_71, 0x0000u);
    BK4819_ExitTxMute();
    BK4819_DisableVox();
    BK4819_DisableScramble();
    BK4819_SetCompander(0u);

    /* Zero-IF USB product detector: tune below carrier by pitch_hz so an
     * incoming carrier at freq_10hz beats cleanly at pitch_hz. */
    int32_t tune = (int32_t)freq_10hz + (int32_t)rit_10hz - (int32_t)(pitch_hz / 10u);
    if (tune < 1800000)   tune = 1800000;
    if (tune > 130000000) tune = 130000000;
    const uint32_t rx_freq = (uint32_t)tune;

    apply_xtal_cal(xtal_cal);
    BK4819_SetFrequency(rx_freq);

    /* Pure CW zero-IF baseband path (AF=5, narrowest 1.7 kHz IF filter) */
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
    BK4819_WriteRegister(BK4819_REG_48, (uint16_t)((r48 & 0xFFF0u) | s_rx_dac_gain));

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

    BK4819_PickRXFilterPathBasedOnFrequency(rx_freq);
    BK4819_ToggleGpioOut(BK4819_GPIO0_PIN28_RX_ENABLE, true);
    BK4819_RX_TurnOn();

    s_last_agc = 0xFFu;
    setup_agc(agc_mode);

    if (squelch == 0u) {
        speaker_fade_in();
        BK4819_ToggleGpioOut(BK4819_GPIO6_PIN2_GREEN, true);
    }
}

void CW_RF_SetRxSpeaker(bool on)
{
    if (on == s_rx_speaker_on)
        return;
    if (on)
        speaker_fade_in();
    else
        speaker_mute_off();
}

uint16_t CW_RF_ReadRssi(void)
{
    return BK4819_GetRSSI();
}

bool CW_RF_PollSquelch(uint8_t squelch, uint32_t freq_10hz)
{
    (void)freq_10hz;
    if (squelch == 0u || s_sq_open_thr == 0u)
        return true;
    const uint16_t rssi = BK4819_GetRSSI();
    return s_rx_speaker_on ? (rssi >= s_sq_close_thr) : (rssi >= s_sq_open_thr);
}

void CW_RF_SetGreenLed(bool on) { BK4819_ToggleGpioOut(BK4819_GPIO6_PIN2_GREEN, on); }
void CW_RF_SetRedLed(bool on)   { BK4819_ToggleGpioOut(BK4819_GPIO5_PIN1_RED, on);   }

/* ---- Pure A1A CW TX (APC setpoint raised-cosine keying) ----------------- */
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
    s->mic_for_squeeze = mic_for_squeeze;
    s->tone_word       = CW_RF_ScaleTone(pitch_hz);

    speaker_mute_off();
    BK4819_ToggleGpioOut(BK4819_GPIO6_PIN2_GREEN, false);
    s->xtal_orig  = BK4819_ReadRegister(BK4819_REG_3B);
    s->reg47_orig = BK4819_ReadRegister(BK4819_REG_47);
    s->reg48_orig = BK4819_ReadRegister(BK4819_REG_48);
    s->reg7d_orig = BK4819_ReadRegister(BK4819_REG_7D);

    const uint8_t tone_gain = sidetone_gain_from_vol(sidetone_vol);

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
        if (mic_for_squeeze)
            BK4819_WriteRegister(BK4819_REG_7D, (uint16_t)(0xE940u | 10u));
        BK4819_ToggleGpioOut(BK4819_GPIO5_PIN1_RED, true);
    } else {
        BK4819_ToggleGpioOut(BK4819_GPIO1_PIN29_PA_ENABLE, false);
        BK4819_ToggleGpioOut(BK4819_GPIO0_PIN28_RX_ENABLE, false);
        BK4819_WriteRegister(BK4819_REG_36, 0x0000u);
        BK4819_WriteRegister(BK4819_REG_50, 0xBB18u);
        if (mic_for_squeeze)
            BK4819_WriteRegister(BK4819_REG_7D, (uint16_t)(0xE940u | 10u));
    }

    /* Zero-pop sidetone bring-up (REG_70 stays muted until CW_RF_TxKeySet / LocalService ramps it) */
    s->st_gain_max = tone_gain;
    s->st_step     = 0u;
    BK4819_WriteRegister(BK4819_REG_30, 0x0000u);
    BK4819_WriteRegister(BK4819_REG_71, 0x0000u);
    BK4819_WriteRegister(BK4819_REG_70, 0x0000u);
    BK4819_SetRxAudioGain();
    const uint16_t r48_target = BK4819_ReadRegister(BK4819_REG_48);
    const uint16_t r48_base   = r48_target & 0xFFF0u;
    const uint8_t  r48_gain   = (uint8_t)(r48_target & 0x000Fu);
    BK4819_WriteRegister(BK4819_REG_48, r48_base);
    BK4819_SetAF(BK4819_AF_ALAM);

    if (rf_en) {
        BK4819_WriteRegister(BK4819_REG_30, s->r30_on);
        SYSTEM_DelayMs(2);
        BK4819_WriteRegister(BK4819_REG_30, s->r30_off);
        BK4819_WriteRegister(BK4819_REG_36, s->lut[0]);
        s->last_r36 = s->lut[0];
        BK4819_ToggleGpioOut(BK4819_GPIO1_PIN29_PA_ENABLE, true);
        SYSTEM_DelayMs(15);
    } else {
        BK4819_WriteRegister(BK4819_REG_30, mic_for_squeeze ? 0x0306u : 0x0302u);
        SYSTEM_DelayMs(15);
    }

    if (tone_gain > 0u) {
        AUDIO_AudioPathOn();
        gEnableSpeaker = true;
        SYSTEM_DelayMs(8);
        for (uint8_t g = 1u; g <= r48_gain; g++) {
            BK4819_WriteRegister(BK4819_REG_48, (uint16_t)(r48_base | g));
            SYSTEM_DelayMs(1);
        }
    }
    CW_RF_CycReset();
}

static void write_st_gain_u8(const cw_rf_sess_t *s, uint8_t env_u8)
{
    if (env_u8 == 0u || s->st_gain_max == 0u) {
        fast_write(BK4819_REG_70, 0x0000u);
        return;
    }
    uint8_t g = (uint8_t)(((uint16_t)s->st_gain_max * env_u8 + 127u) >> 8);
    if (g == 0u) g = 1u;
    fast_write(BK4819_REG_70, (uint16_t)(BK4819_REG_70_ENABLE_TONE1 |
               ((uint16_t)g << BK4819_REG_70_SHIFT_TONE1_TUNING_GAIN)));
}

void CW_RF_TxKeySet(cw_rf_sess_t *s, bool down, void (*poll_fn)(void *), void *poll_arg)
{
    if (s->key_down == down)
        return;
    s->key_down = down;

    if (down) {
        fast_write(BK4819_REG_71, s->tone_word);
        s->gate_pending = false;
    }

    const uint32_t start = CW_RF_CycNow();
    for (uint8_t i = 0u; i < 16u; i++) {
        while ((CW_RF_CycNow() - start) < (uint32_t)i * (CW_RAMP_US * CW_CYC_PER_US / 15u)) {
            if (poll_fn)
                poll_fn(poll_arg);
        }
        const uint8_t env_raw = kRaisedCos16[down ? i : (uint8_t)(15u - i)];
        if (s->st_gain_max > 0u)
            write_st_gain_u8(s, env_raw);
        if (s->rf_en) {
            uint8_t env = (env_raw < s->env_min) ? s->env_min : env_raw;
            env_apply(s, env);
        }
    }

    if (!down) {
        write_st_gain_u8(s, 0u);
        fast_write(BK4819_REG_71, 0u);
        if (s->rf_en) {
            const uint32_t gate_us = (s->freq_10hz >= 28000000u) ? CW_GATE_UHF_US : CW_GATE_VHF_US;
            s->gate_at_cyc  = CW_RF_CycNow() + gate_us * CW_CYC_PER_US;
            s->gate_pending = true;
        }
    }
}

void CW_RF_TxService(cw_rf_sess_t *s)
{
    if (s->rf_en && s->gate_pending && (int32_t)(CW_RF_CycNow() - s->gate_at_cyc) >= 0) {
        s->gate_pending = false;
        env_apply(s, 0u);
    }
}

void CW_RF_TxEnd(cw_rf_sess_t *s)
{
    CW_RF_TxKeySet(s, false, NULL, NULL);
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
    BK4819_WriteRegister(BK4819_REG_47, s->reg47_orig);
    BK4819_WriteRegister(BK4819_REG_48, s->reg48_orig);
    BK4819_WriteRegister(BK4819_REG_7D, s->reg7d_orig);
    BK4819_WriteRegister(BK4819_REG_3B, s->xtal_orig);
    BK4819_ExitTxMute();
}

/* ---- Hard Zero-RF Local Audio Session (Trainer / QSO Bot / Spot) -------- */
/* 8-step raised cosine (0..255) over ~2.45 ms (350 us/step) for click-free sidetone */
static const uint8_t kSidetoneEnv[8] = { 0, 14, 42, 86, 138, 190, 232, 255 };
#define CW_ST_STEP_US  350u

static void local_write_gain(const cw_rf_sess_t *s, uint8_t step)
{
    if (step == 0u || s->st_gain_max == 0u) {
        fast_write(BK4819_REG_70, 0x0000u);
        return;
    }
    uint8_t g = (uint8_t)(((uint16_t)s->st_gain_max * kSidetoneEnv[step] + 127u) >> 8);
    if (g == 0u) g = 1u;
    fast_write(BK4819_REG_70, (uint16_t)(BK4819_REG_70_ENABLE_TONE1 |
               ((uint16_t)g << BK4819_REG_70_SHIFT_TONE1_TUNING_GAIN)));
}

void CW_RF_LocalBegin(cw_rf_sess_t *s, uint8_t sidetone_vol, bool mic_for_squeeze)
{
    CW_RF_TxBegin(s, false, 14405000u, CW_PWR_LOW1, 700u, sidetone_vol, 0, mic_for_squeeze);
    s->tone_word    = 0u;
    s->st_want_word = 0u;
    s->st_step      = 0u;
    s->st_target_on = false;
    s->st_next_us   = CW_RF_NowUs();
}

void CW_RF_LocalToneSet(cw_rf_sess_t *s, uint16_t hz)
{
    const uint16_t w = CW_RF_ScaleTone(hz);
    const bool want  = (hz > 0u && s->st_gain_max > 0u);
    if (want) {
        s->st_want_word = w;
        if (w != s->tone_word) {
            s->tone_word = w;
            fast_write(BK4819_REG_71, w);
        }
        if (!s->st_target_on) {
            s->st_target_on = true;
            s->key_down     = true;
            s->st_next_us   = CW_RF_NowUs();
            CW_RF_LocalService(s);
        }
    } else if (s->st_target_on) {
        s->st_target_on = false;
        s->key_down     = false;
        s->st_next_us   = CW_RF_NowUs();
        CW_RF_LocalService(s);
    }
}

void CW_RF_LocalService(cw_rf_sess_t *s)
{
    const uint8_t tgt = s->st_target_on ? 7u : 0u;
    if (s->st_step == tgt)
        return;

    const uint32_t now = CW_RF_NowUs();
    if ((int32_t)(now - s->st_next_us) < 0)
        return;

    if (s->st_step < tgt) {
        s->st_step++;
        local_write_gain(s, s->st_step);
    } else {
        s->st_step--;
        local_write_gain(s, s->st_step);
        if (s->st_step == 0u) {
            s->tone_word = 0u;
            fast_write(BK4819_REG_71, 0x0000u);
        }
    }
    s->st_next_us = now + CW_ST_STEP_US;
}

void CW_RF_LocalSetVol(cw_rf_sess_t *s, uint8_t sidetone_vol)
{
    s->st_gain_max = sidetone_gain_from_vol(sidetone_vol);
    local_write_gain(s, s->st_step);
}

void CW_RF_LocalEnd(cw_rf_sess_t *s)
{
    s->st_target_on = false;
    if (s->st_step > 0u) {
        s->st_next_us = CW_RF_NowUs();
        while (s->st_step > 0u)
            CW_RF_LocalService(s);
    }
    s->key_down = false;
    fast_write(BK4819_REG_70, 0x0000u);
    fast_write(BK4819_REG_71, 0x0000u);
    CW_RF_TxEnd(s);
}

/* ---- Upper 3.5 mm TRS 4-state paddle + SIDE1/2 + PTT reader ------------- */
static uint8_t read_jack35_raw(bool in_session)
{
    const uint32_t shift  = 2u * 10u;
    const uint32_t mask2  = 3u << shift;
    const uint32_t pa_mod = GPIOA->MODER;
    const uint32_t pa_pup = GPIOA->PUPDR;
    const uint32_t pb_pup = GPIOB->PUPDR;

    /* Step 1: check physical side PTT (pulls PB10 LOW) */
    GPIOB->PUPDR = (pb_pup & ~mask2) | (1u << shift);
    GPIOA->MODER = (pa_mod & ~mask2);
    GPIOA->PUPDR = (pa_pup & ~mask2) | (1u << shift);
    CW_RF_DelayUs(8u);
    if (((GPIOB->IDR >> 10) & 1u) == 0u) {
        GPIOA->MODER = pa_mod;
        GPIOA->PUPDR = pa_pup;
        GPIOB->PUPDR = pb_pup;
        return CW_IN_PTT;
    }

    /* Step 2: 20 us active PA10 discharge + Tip (+3.3V) & squeeze impulse */
    GPIOA->BRR   = (1u << 10);
    GPIOA->MODER = (pa_mod & ~mask2) | (1u << shift);
    GPIOB->PUPDR = (pb_pup & ~mask2) | (2u << shift);
    CW_RF_DelayUs(20u);
    const uint32_t is_tip = (GPIOB->IDR >> 10) & 1u;

    if (is_tip != 0u) {
        GPIOA->MODER = pa_mod;
        GPIOA->PUPDR = pa_pup;
        GPIOB->PUPDR = pb_pup;
        uint8_t res = CW_IN_LEFT;
        if (in_session) {
            CW_RF_DelayUs(60u);
            const uint16_t amp = fast_read(BK4819_REG_64);
            s_last_reg64 = amp;
            if (amp >= CW_SQUEEZE_THRESH)
                res = (uint8_t)(CW_IN_LEFT | CW_IN_RIGHT);
        }
        return res;
    }

    /* Step 3: float PA10 with PB10 pull-down; Ring (MIC+) pulls HIGH in 150 us */
    GPIOA->MODER = (pa_mod & ~mask2);
    GPIOA->PUPDR = (pa_pup & ~mask2);
    CW_RF_DelayUs(150u);
    const uint32_t pb_pd150 = (GPIOB->IDR >> 10) & 1u;

    GPIOA->MODER = pa_mod;
    GPIOA->PUPDR = pa_pup;
    GPIOB->PUPDR = pb_pup;

    return (pb_pd150 != 0u) ? CW_IN_RIGHT : 0u;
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
    s_last_reg64 = 0u;
    const uint8_t jr = read_jack35_raw(in_session);
    out->jack_raw   = (uint8_t)(jr & (CW_IN_LEFT | CW_IN_RIGHT));
    out->ptt_raw    = ((jr & CW_IN_PTT) != 0u) || GPIO_IsPttPressed();
    out->side_raw   = read_side_raw();
    out->jack_armed = s_jack_armed;
    out->reg64_amp  = s_last_reg64;
}

void CW_RF_ResetJackArm(void)
{
    s_jack_armed     = false;
    s_jack_idle_tick = 0u;
    s_idle_cand      = 0u;
    s_idle_hits      = 0u;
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
