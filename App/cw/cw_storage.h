#ifndef CW_STORAGE_H
#define CW_STORAGE_H

#include <stdbool.h>
#include <stdint.h>
#include "cw/cw_keyer.h"
#include "cw/morse_tables.h"

#define CW_MEM_COUNT        8u
#define CW_MEM_MAX_LEN      48u
#define CW_SNAP_COUNT       4u
#define CW_CHAN_COUNT       32u
#define CW_PRACTICE_MAX     24u
#define CW_FILE_MAX_BYTES   3968u
#define CW_STEP_COUNT       10u

/* Training prompt sources (Morserino-32 complete set) */
typedef enum {
    TSRC_RANDOM = 0,
    TSRC_ABBREV,
    TSRC_WORDS,
    TSRC_CALLS,
    TSRC_PREFIXES,
    TSRC_MIXED,
    TSRC_FILE,
    TSRC_PRACTICE,
    TSRC_COUNT
} cw_train_src_t;

/* Echo prompt display modes */
typedef enum {
    EPROMPT_SOUND = 0,
    EPROMPT_TEXT,
    EPROMPT_BOTH,
    EPROMPT_COUNT
} cw_echo_prompt_t;

/* Generator display modes */
typedef enum {
    GDISP_OFF = 0,
    GDISP_CHAR,
    GDISP_WORD,
    GDISP_COUNT
} cw_gen_disp_t;

/* Word Doubler modes (Morserino-32 Each Word 2x) */
typedef enum {
    WDBL_OFF = 0,
    WDBL_SAME,
    WDBL_LESS_ICS,
    WDBL_TRUE_WPM,
    WDBL_COUNT
} cw_wdbl_t;

/* Morserino-32 Random Groups character subsets */
typedef enum {
    ROPT_ALL = 0,
    ROPT_ALPHA,
    ROPT_NUM,
    ROPT_PUNCT,
    ROPT_PROSIGN,
    ROPT_ALNUM,
    ROPT_NUMPUNCT,
    ROPT_PUNCTPRO,
    ROPT_ALNUMPUNCT,
    ROPT_NUMPUNCTPRO,
    ROPT_COUNT
} cw_rand_opt_t;

/* Trainer preferences (persisted in Settings & Snapshots) */
typedef struct {
    uint8_t course;          /* 0=M32, 1=LCWO, 2=CWA, 3=LICW, 4=Custom */
    uint8_t licw_carousel;   /* 0..13 */
    uint8_t source;          /* cw_train_src_t */
    uint8_t rand_subset;     /* cw_rand_opt_t (0..9) */
    uint8_t rand_len;        /* 1..6 fixed, 7..10 random 2..3/2..4/2..5/2..6 */
    uint8_t max_word_len;    /* 0=Unlim, 1..5=2..6, 6=4+ */
    uint8_t max_abbr_len;    /* 0=Unlim, 1..5=2..6 */
    uint8_t max_call_len;    /* 0=Unlim, 1..4=3..6 */
    uint8_t call_region;     /* 0=All, 1=EU, 2=NA, 3=SA, 4=AF, 5=AS, 6=OC, 7=VK/ZL */
    uint8_t listen_wpm;      /* 5..60 character speed */
    uint8_t pace_wpm;        /* 5..60 ARRL Farnsworth effective speed */
    uint8_t key_wpm;         /* 5..60 reply keyer speed */
    uint8_t manual_spacing;  /* 0=Farnsworth Eff WPM, 1=Manual ICS/IWS dits */
    uint8_t ics_dits;        /* 3..45 inter-char spacing dits */
    uint8_t iws_dits;        /* 6..105 inter-word spacing dits */
    uint8_t echo_prompt;     /* cw_echo_prompt_t */
    uint8_t echo_retries;    /* 0..6, 7=Until Right */
    uint8_t echo_think_s;    /* 2..30 s */
    uint8_t echo_wait_ds;    /* 10..100 (1.0..10.0 s) */
    uint8_t echo_max_wpm;    /* 0=No limit, 5..50 step 5 */
    uint8_t confirm_tone;    /* 0=Off, 1=On */
    uint8_t adapt_speed;     /* 0=Off, 1=On (+1/-1 WPM) */
    uint8_t weak_boost;      /* 0=Off, 1=Moderate (3x), 2=Strong (8x) */
    uint8_t gen_display;     /* cw_gen_disp_t */
    uint8_t word_doubler;    /* cw_wdbl_t */
    uint8_t auto_stop;       /* 0=Off, 1=On (Stop/Next/Rep) */
    uint8_t max_words;       /* 0=Unlim, 5..250 step 5 */
    uint8_t session_min;     /* 0=Unlim, 1..30 min */
    uint8_t randomize_file;  /* 0=Seq, 1=Random */
    uint8_t qso_style;       /* 0=Standard, 1=SOTA/POTA, 2=Contest */
    uint8_t qso_diff;        /* 0=Easy, 1=Normal, 2=Fast */
    uint8_t save_progress;   /* 1=Save, 0=Guest mode */
} mtrain_prefs_t;

/* Named training/keyer Snapshot (Morserino-32 Snapshot) */
typedef struct {
    uint8_t        valid;
    char           name[12];
    cwk_cfg_t      keyer;
    uint16_t       pitch_hz;
    uint8_t        tone_shift;
    mtrain_prefs_t train;
} cw_snapshot_t;

/* CW Memory Channel */
typedef struct {
    uint32_t freq_10hz;      /* 0 = empty slot */
    char     name[12];
    uint8_t  power;
    uint8_t  squelch;
} cw_channel_t;

/* Full CW Transceiver & Trainer Settings Blob (Sectors 0/1 A/B) */
typedef struct {
    /* Radio */
    uint32_t       freq_10hz;
    int16_t        rit_10hz;
    uint8_t        rit_en;
    uint8_t        step_idx;       /* 0..9: 10,20,50,100,250,500,1k,2.5k,5k,12.5k Hz */
    uint8_t        power;          /* cw_pwr_t (0..6) */
    uint8_t        squelch;        /* 0..9 */
    uint8_t        agc_mode;       /* cw_agc_t (0..3) */
    uint8_t        break_in_idx;   /* 0=PRAC, 1..8 = 200..2000 ms */
    uint8_t        tot_s;          /* 15..240 s */
    uint8_t        tx_unlock;      /* 0=Amateur bands, 1=All TX */
    int16_t        xtal_cal;       /* -100..+100 */
    uint8_t        active_chan;    /* 0xFF = VFO, 0..31 = channel */
    char           my_call[12];

    /* Keyer & Audio */
    cwk_cfg_t      keyer;
    uint8_t        key_input;      /* cw_key_input_t (0..3) */
    uint16_t       pitch_hz;       /* 350..1000 Hz */
    uint8_t        sidetone_vol;   /* 0..15 */
    uint8_t        tone_shift;     /* 0=Off, 1=+1/2, 2=-1/2 */
    uint8_t        serial_out;     /* 0=Off, 1=Keyer, 2=Dec, 3=All */
    uint8_t        mem_repeat_s;   /* 0=Off, 5..60 s */

    /* Display & System */
    uint8_t        backlight_time; /* 0=Off, 1..60 (*5s), 61=Always On */
    uint8_t        backlight_max;  /* 1..10 */
    uint8_t        backlight_min;  /* 0..10 */
    uint8_t        contrast;       /* 0..20 */
    uint8_t        invert;         /* 0/1 */
    uint8_t        battery_type;   /* 0..4 */

    /* Trainer settings */
    mtrain_prefs_t train;

    /* Programmable CW memories, Snapshots, CW Channels */
    char           memories[CW_MEM_COUNT][CW_MEM_MAX_LEN];
    cw_snapshot_t  snapshots[CW_SNAP_COUNT];
    cw_channel_t   channels[CW_CHAN_COUNT];
} cw_settings_t;

/* Persistent Trainer Progress & Statistics (Sectors 2/3 A/B) */
#define CW_ONCE_PADDLE   0x01u
#define CW_ONCE_EXPLORE  0x02u

typedef struct {
    uint8_t  once;                     /* CW_ONCE_* flags */
    uint8_t  lesson[5];                /* unlocked lesson per course (M32,LCWO,CWA,LICW,Custom) */
    uint8_t  stage[5];                 /* post-alphabet stage index per course */
    uint8_t  win_n;                    /* valid outcomes in win (0..50) */
    uint8_t  newest_n;                 /* valid outcomes in newest_win (0..20) */
    uint8_t  tries[MORSE_SYMBOLS];     /* per-symbol first attempts (halved at 255) */
    uint8_t  right[MORSE_SYMBOLS];     /* per-symbol first-try right */
    uint16_t heard[MORSE_SYMBOLS];     /* per-symbol exposure count (sat 65535) */
    uint32_t newest_win;               /* newest char's last <=20 first tries */
    uint64_t win;                      /* lesson's last <=50 first tries */

    uint32_t total_prompts;
    uint32_t total_right;
    uint16_t total_sessions;
    uint16_t total_minutes;
    uint16_t best_streak;
    uint16_t cur_streak;
    uint16_t qso_completed;
    uint16_t file_word_ptr;            /* File Player resume bookmark */

    uint8_t  practice_len;
    uint8_t  practice_set[CW_PRACTICE_MAX];
    uint8_t  custom_len;
    uint8_t  custom_course[MORSE_SYMBOLS];

    /* Persistent Guided Course resume point & adaptive symbol weights (v2) */
    uint8_t  guided_step[5];           /* saved GS_* step per course (0=start) */
    uint8_t  guided_trial[5];          /* saved sub-step trial index */
    uint8_t  guided_intro_idx[5];      /* saved char index inside multi-char intro */
    uint8_t  sym_weight[MORSE_SYMBOLS];/* persisted adaptive weakness weights (0=default) */
    uint8_t  last_mode;                /* last training mode run */
} cw_progress_t;

extern cw_settings_t gCwCfg;
extern cw_progress_t gCwProg;

/* ---- Learning record ------------------------------------------------------
 * Everything added after v1.0.0 lives in its OWN flash sectors. The settings and
 * progress records above must keep their exact v1 layout: v1.0.0 rejects a longer
 * record and would start again from lesson 2, so never append fields to them. */
#define CW_MIX_MAX    12u
#define CW_HIST_MAX   32u
#define CW_RT_UNIT_MS 20u

/* One course's mastery window while another course is active */
typedef struct {
    uint64_t win;
    uint32_t newest_win;
    uint8_t  win_n;
    uint8_t  newest_n;
    uint8_t  rsv[2];
} cw_window_t;

typedef struct {
    uint8_t exp;                       /* symbol that was sent (0 = free entry) */
    uint8_t got;                       /* symbol the learner answered */
    uint8_t cnt;
} cw_mixup_t;

/* Result of one speed test */
typedef struct {
    uint8_t acc_pct;
    uint8_t pace_wpm;
    uint8_t rt20;                      /* mean recognition time, 20 ms units */
    uint8_t cpm;                       /* characters copied right per minute */
} cw_hist_t;

typedef struct {
    cw_window_t park[5];               /* windows of the courses that are not active */
    uint32_t    prog_prompts;          /* gCwProg.total_prompts when this was saved */
    uint16_t    today_serial;          /* finished Today sessions (review clock) */
    uint16_t    hist_n;                /* speed tests ever taken */
    uint16_t    qso_asked;
    uint16_t    qso_right;
    uint16_t    pace_bits;             /* last multi-character answers, 1 = right */
    uint8_t     pace_n;
    uint8_t     win_course;            /* course that owns gCwProg.win */
    uint8_t     recent[MORSE_SYMBOLS]; /* last 8 first tries per symbol, 1 = right */
    uint8_t     recent_n[MORSE_SYMBOLS];
    uint8_t     rt20[MORSE_SYMBOLS];   /* mean recognition time (0 = not measured) */
    uint8_t     box[MORSE_SYMBOLS];    /* review box 0..5 */
    uint8_t     seen[MORSE_SYMBOLS];   /* review clock at last review (0 = never) */
    cw_mixup_t  mix[CW_MIX_MAX];
    cw_hist_t   hist[CW_HIST_MAX];     /* ring, newest at (hist_n - 1) % CW_HIST_MAX */
} cw_learn_t;

/* Preferences added after v1.0.0 (own sectors, saved even in Guest mode) */
typedef struct {
    uint8_t listen_check;              /* 1 = some prompts are answered on keys 1-4 */
    uint8_t auto_pace;                 /* 1 = pace follows your results */
    uint8_t qso_text;                  /* 1 = QSO Bot shows the other station's text */
    uint8_t rsv[5];
} cw_learn_cfg_t;

extern cw_learn_t     gCwLearn;
extern cw_learn_cfg_t gCwLearnCfg;

/* 1 KiB text buffer shared by the File Player and the USB text upload */
#define CW_FILE_BUF_SIZE 1024u
extern char    gCwFileBuf[CW_FILE_BUF_SIZE];
extern bool    gCwFileBusy;            /* upload running: File Player must not touch it */
extern uint8_t gCwFileGen;             /* changes whenever the buffer was overwritten */

/* Global helpers */
uint32_t CW_Crc32(const void *data, uint32_t len);
uint16_t CW_GetBreakInMs(uint8_t idx);
uint32_t CW_GetStep10Hz(uint8_t idx);

/* Lifecycle: load from PY25Q16 per-bank tail (or init defaults), save atomically A/B */
void CW_StoreDefaultSettings(cw_settings_t *cfg);
void CW_StoreDefaultProgress(cw_progress_t *prog);
void CW_StoreInit(void);
bool CW_StoreSaveSettings(void);
bool CW_StoreSaveProgress(void);
bool CW_StoreSaveLearn(void);
bool CW_StoreSaveLearnCfg(void);
void CW_StoreSelectCourse(uint8_t course); /* swap in that course's mastery window */
void CW_StoreResetProgress(void);
void CW_StoreFactoryReset(void);
void CW_StoreSyncDriverShim(void);

/* Snapshots */
bool CW_StoreSaveSnapshot(uint8_t slot, const char *name);
bool CW_StoreRecallSnapshot(uint8_t slot);
bool CW_StoreDeleteSnapshot(uint8_t slot);

/* Custom File Player text buffer (Sector 4: 0x00F000) */
uint16_t CW_StoreReadFileText(char *dst, uint16_t cap);
bool     CW_StoreWriteFileText(const char *src, uint16_t len);

#endif
