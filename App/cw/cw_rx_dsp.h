#ifndef CW_RX_DSP_H
#define CW_RX_DSP_H

#include <stdbool.h>
#include <stdint.h>

/* Live RX Audio Goertzel DSP on UV-K1 PA4 (ADC1_CH4 + TIM3 @ 8 kHz + DMA1_CH1).
 * Simultaneously samples battery (ADC1_CH8) in the 2-channel DMA scan so battery
 * monitoring never conflicts with continuous CW audio analysis. */

#define CW_DSP_RATE_HZ     8000u
#define CW_DSP_WIN_N       128u   /* 16.0 ms Hann window -> 62.5 Hz resolution */
#define CW_DSP_HOP_N       64u    /* 8.0 ms update cadence (50% overlap) */
#define CW_DSP_BINS        13u    /* pitch +/- 450 Hz in 75 Hz steps (bin 6 = pitch) */
#define CW_DSP_CENTER_BIN  6u
#define CW_DSP_BIN_STEP_HZ 75u

typedef struct {
    uint16_t pitch_hz;                  /* configured target CW pitch */
    int16_t  bin_coeff[CW_DSP_BINS];    /* Q14 Goertzel 2*cos(w) coefficients */
    uint16_t bin_hz[CW_DSP_BINS];       /* center frequency of each bin */
    uint32_t bin_pwr[CW_DSP_BINS];      /* instantaneous Goertzel power */
    uint32_t bin_smooth[CW_DSP_BINS];   /* smoothed power for UI CWT bars */
    uint8_t  bars[CW_DSP_BINS];         /* 0..15 normalized bar heights for LCD */
    uint8_t  peak_bars[CW_DSP_BINS];    /* 0..15 decaying peak-hold bars */
    uint8_t  peak_age[CW_DSP_BINS];

    uint32_t noise_bin_pwr;             /* trimmed out-of-band noise power */
    uint32_t center_pwr;                /* instantaneous power near pitch_hz */
    uint32_t peak_pwr;                  /* strongest bin power */
    uint8_t  peak_bin;                  /* 0..CW_DSP_BINS-1 */
    uint16_t peak_hz;                   /* parabolic-interpolated peak frequency */
    int16_t  offset_hz;                 /* peak_hz - pitch_hz (signed) */
    uint16_t tone_snr_hdb;              /* center-bin narrowband SNR in 0.5 dB units */
    uint16_t peak_snr_hdb;              /* strongest-bin narrowband SNR in 0.5 dB units */
    bool     tone_at_pitch;             /* pure narrowband tone present near pitch */
    bool     carrier_present;           /* strong narrowband CW carrier anywhere in passband */
    bool     zero_beat_lock;            /* carrier_present && |offset_hz| <= 35 Hz */
    uint16_t carrier_hold_ticks;        /* brief hold for visual offset readout between dits */
    int16_t  held_offset_hz;            /* last valid carrier offset (for Auto-Zero-Beat!) */
    uint16_t held_peak_hz;              /* last valid carrier frequency */
} cw_rx_dsp_t;

extern cw_rx_dsp_t gCwRxDsp;

/* Pure DSP core (directly unit-testable on host with synthetic audio!). */
void CW_RxDspInit(cw_rx_dsp_t *dsp, uint16_t pitch_hz);
void CW_RxDspSetPitch(cw_rx_dsp_t *dsp, uint16_t pitch_hz);
void CW_RxDspResetPeaks(cw_rx_dsp_t *dsp);
void CW_RxDspAnalyzeBlock(cw_rx_dsp_t *dsp, const uint16_t *samples_12b);

/* Hardware TIM3 + ADC1 + DMA1_CH1 continuous PA4/Battery capture control. */
void CW_RxDspStart(uint16_t pitch_hz);
void CW_RxDspStop(void);
bool CW_RxDspIsRunning(void);
bool CW_RxDspPoll(void);                /* returns true when a new 8 ms block was analyzed */
bool CW_RxDspGetBatteryRaw(uint16_t *out_adc12);

#endif
