#ifndef CW_RF_H
#define CW_RF_H

#include <stdbool.h>
#include <stdint.h>

/* Keyer hardware input bitmask */
#define CW_IN_LEFT   0x01u
#define CW_IN_RIGHT  0x02u
#define CW_IN_PTT    0x04u

/* Keyer hardware input routing */
typedef enum {
    CW_KEY_OFF    = 0,  /* PTT straight key only */
    CW_KEY_JACK35 = 1,  /* Upper 3.5 mm TRS paddle + PTT */
    CW_KEY_SIDE   = 2,  /* SIDE1 / SIDE2 paddles + PTT */
    CW_KEY_BOTH   = 3   /* 3.5 mm TRS + SIDE1 / SIDE2 + PTT */
} cw_key_input_t;

/* TX power levels (calibrated from sacred 0x010000 sector) */
typedef enum {
    CW_PWR_LOW1 = 0,
    CW_PWR_LOW2,
    CW_PWR_LOW3,
    CW_PWR_LOW4,
    CW_PWR_LOW5,
    CW_PWR_MID,
    CW_PWR_HIGH,
    CW_PWR_COUNT
} cw_pwr_t;

/* AGC modes */
typedef enum {
    CW_AGC_AUTO = 0,
    CW_AGC_FAST,
    CW_AGC_SLOW,
    CW_AGC_MAN,
    CW_AGC_COUNT
} cw_agc_t;

/* Active RF TX / Local sidetone session context */
typedef struct {
    bool     rf_en;
    bool     key_down;
    bool     pa_on;
    bool     gate_pending;
    bool     mic_for_squeeze;
    uint32_t freq_10hz;
    uint32_t gate_at_us;
    uint32_t pa_ready_us;
    uint16_t pitch_hz;
    uint16_t r30_on;
    uint16_t r30_off;
    uint16_t last_r36;
    uint16_t lut[32];
    uint8_t  pa_bias;
    uint8_t  pa_ctrl;
    uint8_t  env_min;
    uint16_t xtal_orig;
    uint16_t reg19_orig;
    uint16_t reg47_orig;
    uint16_t reg48_orig;
    uint16_t reg7d_orig;
    /* Non-blocking 16-step raised-cosine RF APC ramp */
    uint8_t  rf_ramp_step;
    uint8_t  rf_ramp_target;
    uint32_t rf_ramp_next_us;
} cw_rf_sess_t;

/* Diagnostic snapshot for Paddle Check screen */
typedef struct {
    uint8_t  jack_raw;
    uint8_t  side_raw;
    bool     ptt_raw;
    bool     jack_armed;
    uint16_t reg64_amp;
    uint16_t reg64_peak;
} cw_hw_diag_t;

/* Load read-only radio calibration from PY25Q16 0x010000. */
void     CW_RF_LoadCalibration(void);

/* 48 MHz cycle timer & microsecond delay. */
void     CW_RF_CycReset(void);
uint32_t CW_RF_CycNow(void);
uint32_t CW_RF_NowUs(void);
void     CW_RF_DelayUs(uint32_t us);

/* Frequency band helpers & TX band guard. */
uint8_t  CW_RF_GetBand(uint32_t freq_10hz);
bool     CW_RF_IsRxValid(uint32_t freq_10hz);
bool     CW_RF_IsTxAllowed(uint32_t freq_10hz, bool unlocked);
int16_t  CW_RF_RssiToDbm(uint16_t raw_rssi, uint32_t freq_10hz);

/* Pure CW RX setup, zero-mute smooth fast retune, & non-blocking speaker fade. */
void     CW_RF_EnterRx(uint32_t freq_10hz, int16_t rit_10hz, uint16_t pitch_hz,
                       uint8_t squelch, uint8_t agc_mode, int16_t xtal_cal);
bool     CW_RF_TuneRxFast(uint32_t freq_10hz, int16_t rit_10hz, uint16_t pitch_hz,
                          uint8_t squelch, uint8_t agc_mode, int16_t xtal_cal);
void     CW_RF_ServiceRxFade(void);
void     CW_RF_CancelRxFade(void);
void     CW_RF_MuteSpeaker(void);
void     CW_RF_SetRxSpeaker(bool on);
bool     CW_RF_PollSquelch(uint8_t squelch, uint32_t freq_10hz);
uint16_t CW_RF_ReadRssi(void);
void     CW_RF_SetGreenLed(bool on);
void     CW_RF_SetRedLed(bool on);

/* Fast CW sub-band RSSI sweep (fills out_rssi[0..count-1]). */
void     CW_RF_BandScan(uint32_t start_10hz, uint32_t step_10hz,
                        uint8_t count, uint16_t *out_rssi);

/* Pure A1A CW TX session (or zero-RF practice if rf_en == false). */
void     CW_RF_TxBegin(cw_rf_sess_t *s, bool rf_en, uint32_t freq_10hz,
                       uint8_t power, uint16_t pitch_hz, uint8_t sidetone_vol,
                       int16_t xtal_cal, bool mic_for_squeeze);
void     CW_RF_TxKeySet(cw_rf_sess_t *s, bool down);
void     CW_RF_TxService(cw_rf_sess_t *s);
bool     CW_RF_TxIsRampBusy(const cw_rf_sess_t *s);
void     CW_RF_TxEnd(cw_rf_sess_t *s);

/* Hard zero-RF local audio session for Morse Trainer, QSO Bot, Free Keyer & Spot. */
void     CW_RF_LocalBegin(cw_rf_sess_t *s, uint8_t sidetone_vol, bool mic_for_squeeze);
void     CW_RF_LocalToneSet(cw_rf_sess_t *s, uint16_t hz);
void     CW_RF_LocalService(cw_rf_sess_t *s);
void     CW_RF_LocalSetVol(cw_rf_sess_t *s, uint8_t sidetone_vol);
void     CW_RF_LocalSetMic(cw_rf_sess_t *s, bool on);
void     CW_RF_LocalEnd(cw_rf_sess_t *s);

/* 3.5 mm TRS 4-state paddle, SIDE1/2 squeeze, and PTT hardware readers. */
uint8_t  CW_RF_ReadInputsRaw(uint8_t key_cfg, bool in_session, bool jack_armed);
void     CW_RF_ReadDiag(bool in_session, cw_hw_diag_t *out);
void     CW_RF_ResetJackArm(void);
bool     CW_RF_IsJackArmed(void);
bool     CW_RF_IsMicActive(void);
bool     CW_RF_ServiceJackArm(uint8_t key_cfg, uint32_t tick_10ms, uint8_t *triggered_raw);

/* Utility: BK4829 tone register word for Hz. */
uint16_t CW_RF_ScaleTone(uint16_t hz);

#endif
