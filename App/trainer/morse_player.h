#ifndef TRAINER_MORSE_PLAYER_H
#define TRAINER_MORSE_PLAYER_H

#include <stdbool.h>
#include <stdint.h>

#define MPLAY_MAX_SYMS 64u

typedef enum {
    MPLAY_IDLE = 0,
    MPLAY_MARK,
    MPLAY_ELEM_GAP,
    MPLAY_CHAR_GAP,
    MPLAY_WORD_GAP,
    MPLAY_CHIME
} mplay_state_t;

typedef struct {
    mplay_state_t state;
    uint8_t       syms[MPLAY_MAX_SYMS];
    uint8_t       len;
    uint8_t       sym_idx;
    uint8_t       cur_code;
    uint8_t       cur_elem_len;
    uint8_t       elem_idx;
    uint16_t      base_pitch_hz;
    uint8_t       tone_shift;       /* 0=Off, 1=+1/2, 2=-1/2 */
    bool          alt_pitch;        /* toggled by <T> marker */
    bool          silent;           /* TEXT-only silent timing mode */
    uint32_t      dit_ms;
    uint32_t      dah_ms;
    uint32_t      elem_gap_ms;
    uint32_t      char_gap_ms;
    uint32_t      word_gap_ms;
    uint32_t      state_end_ms;
    uint32_t      started_ms;
    uint32_t      played_ms;
    uint16_t      out_tone_hz;
    bool          sym_just_started; /* pulsed true when sym_idx advances */
    bool          finished_flag;    /* pulsed true when sequence ends */

    /* Multi-step confirmation chime */
    uint16_t      chime_hz[3];
    uint16_t      chime_ms[3];
    uint8_t       chime_count;
    uint8_t       chime_idx;
} mplay_t;

void     MPLAY_Init(mplay_t *p);
void     MPLAY_Stop(mplay_t *p);

/* Configure player speed & Farnsworth/manual spacing.
 * If manual_spacing == false and pace_wpm < listen_wpm, computes exact ARRL Farnsworth.
 * override_ics_mode: 0=normal, 1=half-ICS (Word Doubler less-ICS), 2=true-WPM (3 dits). */
void     MPLAY_SetTiming(mplay_t *p, uint8_t listen_wpm, uint8_t pace_wpm,
                         bool manual_spacing, uint8_t ics_dits, uint8_t iws_dits,
                         uint8_t override_ics_mode, uint16_t pitch_hz, uint8_t tone_shift);

uint8_t  MPLAY_CalcEffWpm(uint8_t listen_wpm, uint8_t pace_wpm,
                          bool manual_spacing, uint8_t ics_dits, uint8_t iws_dits);
uint16_t MPLAY_ApplyToneShift(uint16_t pitch_hz, uint8_t tone_shift);

/* Start playing symbol array (or text parsed with MORSE_ParseText). */
void     MPLAY_StartSyms(mplay_t *p, const uint8_t *syms, uint8_t len,
                         bool silent, uint32_t now_ms);
void     MPLAY_StartText(mplay_t *p, const char *text, const char *my_call,
                         bool silent, uint32_t now_ms);

/* Confirmation chimes (zero RF). */
void     MPLAY_ChimeOk(mplay_t *p, uint32_t now_ms);
void     MPLAY_ChimeErr(mplay_t *p, uint32_t now_ms);
void     MPLAY_ChimeLevelUp(mplay_t *p, uint32_t now_ms);

/* Step player at current time. Returns desired tone frequency in Hz (0 = silent). */
uint16_t MPLAY_Step(mplay_t *p, uint32_t now_ms);

static inline bool MPLAY_IsBusy(const mplay_t *p)
{
    return p->state != MPLAY_IDLE;
}

#endif
