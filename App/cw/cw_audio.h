#ifndef CW_AUDIO_H
#define CW_AUDIO_H

#include <stdbool.h>
#include <stdint.h>

/* 24 kHz 12-bit hardware DAC1 (PA4) phase-continuous raised-cosine CW sidetone.
 * Driven via TIM6 + DMA1_CH3 circular double-buffering so audio never pops,
 * never clicks, and never stutters during LCD SPI blits or flash reads. */

#define CW_AUDIO_RATE_HZ     24000u
#define CW_AUDIO_ENV_SAMPLES 120u   /* 5.0 ms smooth raised-cosine attack/release */
#define CW_AUDIO_MID_DAC     2048u

/* Pure synthesis state (also directly unit-testable on host). */
typedef struct {
    uint32_t          phase;      /* 32-bit NCO phase accumulator */
    uint32_t          phase_inc;  /* 32-bit phase increment for active pitch */
    uint16_t          cur_hz;     /* active sounding frequency */
    volatile uint16_t target_hz;  /* requested frequency (0 = key-up) */
    volatile uint16_t amp;        /* peak 12-bit swing around 2048 (0..1600) */
    volatile uint16_t env_idx;    /* 0..CW_AUDIO_ENV_SAMPLES */
    volatile bool     target_on;
} cw_synth_t;

/* Pure DSP helpers (usable on both MCU and host unit tests). */
void     CW_AudioSynthInit(cw_synth_t *s, uint8_t vol);
void     CW_AudioSynthSetVol(cw_synth_t *s, uint8_t vol);
void     CW_AudioSynthSetTone(cw_synth_t *s, uint16_t hz);
void     CW_AudioSynthRender(cw_synth_t *s, uint16_t *dst, uint32_t count);
uint16_t CW_AudioVolToAmp(uint8_t vol);

/* Hardware DAC1 + TIM6 + DMA1_CH3 sidetone session API. */
void     CW_AudioStart(uint8_t vol, bool enable_speaker);
void     CW_AudioEnableSpeaker(bool on);
void     CW_AudioSetTone(uint16_t hz);
void     CW_AudioSetVol(uint8_t vol);
bool     CW_AudioIsActive(void);
bool     CW_AudioIsSounding(void);
void     CW_AudioWaitQuiet(uint32_t max_ms);
void     CW_AudioStop(void);

#endif
