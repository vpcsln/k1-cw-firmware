#ifndef TRAINER_MORSE_TRAINER_H
#define TRAINER_MORSE_TRAINER_H

#include <stdbool.h>
#include <stdint.h>
#include "cw/cw_keyer.h"
#include "cw/cw_storage.h"
#include "cw/morse_tables.h"
#include "trainer/morse_player.h"

#define MT_PROMPT_MAX   12u
#define MT_ANSWER_MAX   16u
#define MT_FREE_MAX     48u

typedef enum {
    MT_MODE_GUIDED = 0,
    MT_MODE_KOCH_LEARN,
    MT_MODE_KOCH_PREVIEW,
    MT_MODE_KOCH_GEN,
    MT_MODE_KOCH_ECHO,
    MT_MODE_ECHO,
    MT_MODE_GEN,
    MT_MODE_FREE,
    MT_MODE_PADDLE,
    MT_MODE_TODAY,      /* ~8 min daily session (append only: stored in last_mode) */
    MT_MODE_COUNT
} mt_mode_t;

typedef enum {
    MT_ST_IDLE = 0,
    MT_ST_ARMED,        /* Generator/Echo waiting for paddle or MENU to start */
    MT_ST_PLAY,         /* Playing prompt audio */
    MT_ST_THINK,        /* Waiting for first keyed element (Echo/Learn) */
    MT_ST_ANSWER,       /* User actively keying reply */
    MT_ST_FEEDBACK,     /* Showing RIGHT / NOT QUITE / TIME UP + chime */
    MT_ST_REVEAL,       /* Generator Word-by-word or Listen reveal pause */
    MT_ST_AUTOSTOP,     /* Generator Auto-Stop: DIT=repeat, DAH=next */
    MT_ST_PAUSED,       /* Paused (timers frozen, e.g. Action panel or user pause) */
    MT_ST_STEP_DONE,    /* Brief celebration before advancing guided step / lesson */
    MT_ST_SUMMARY       /* Session complete (Max words / session timer reached) */
} mt_state_t;

typedef enum {
    MT_VERDICT_NONE = 0,
    MT_VERDICT_RIGHT,
    MT_VERDICT_WRONG,
    MT_VERDICT_TIMEOUT,
    MT_VERDICT_SKIPPED
} mt_verdict_t;

typedef enum {
    MT_PCHK_DIT = 0,
    MT_PCHK_SWAP_OFFER,
    MT_PCHK_DAH,
    MT_PCHK_SQUEEZE,
    MT_PCHK_RELEASE,
    MT_PCHK_OK
} mt_pchk_stage_t;

/* Blocks of a Today session, in order */
typedef enum {
    TB_REVIEW = 0,      /* characters that are due again */
    TB_MIX,             /* the pair the learner confuses most */
    TB_INTRO,           /* characters of this lesson never practised before */
    TB_LESSON,
    TB_WORDS,           /* words, abbreviations, QSO phrases */
    TB_TEST,            /* one-minute speed test */
    TB_DONE
} mt_today_t;

/* Smart Coach next-step recommendation (shown on Session Summary / Milestone) */
typedef enum {
    MT_REC_CONTINUE = 0,  /* continue current lesson / build 50-char window */
    MT_REC_UNLOCK_LEARN,  /* 90%+ hit -> unlock next Koch char & learn it */
    MT_REC_GUIDED_NEXT,   /* continue straight into next Guided Course step */
    MT_REC_DRILL_WEAK,    /* focus drill on weakest chars (<80%) */
    MT_REC_TRY_WORDS,     /* switch to real words/abbrevs for variety */
    MT_REC_PACE_UP,       /* bump Farnsworth pace +1 WPM */
    MT_REC_TRY_QSO,       /* full alphabet ready -> launch QSO Bot! */
    MT_REC_TODAY_DONE     /* Today session finished */
} mt_rec_kind_t;

typedef struct {
    mt_mode_t     mode;
    mt_state_t    state;
    mt_state_t    resume_state;
    bool          koch_active;
    bool          guided;
    bool          adaptive_draw;
    bool          sight_drill;    /* sight-reading TEXT drill: excluded from ear-mastery */
    bool          paused_by_ui;

    /* Active course state */
    uint8_t       course_syms[MORSE_SYMBOLS];
    uint8_t       course_len;
    uint8_t       lesson_min;
    uint8_t       lesson_max;
    uint64_t      stop_mask;
    uint8_t       lesson;         /* current lesson size (2..lesson_max) */
    uint8_t       newest_sym;     /* newest symbol of current lesson */
    uint8_t       preview_idx;    /* 0..course_len-1 for MT_MODE_KOCH_PREVIEW */

    /* Guided Course VM state */
    uint8_t       g_step;         /* 0..13 */
    uint8_t       g_intro_idx;    /* char index within current lesson's newly added chars */
    uint8_t       g_trial;        /* trial counter within guided step */
    uint8_t       g_explore_mask; /* bit0=DIT run, bit1=DAH run, bit2=MIX/squeeze */
    uint8_t       g_learn_streak; /* 0..3 consecutive right in Learn/Intro */

    /* Today session */
    mt_today_t    t_block;
    uint8_t       t_cnt;          /* prompts asked in this block */
    uint8_t       t_ok;           /* first tries right in the mix-up drill */
    uint8_t       t_mix[2];       /* pair being drilled */
    uint8_t       t_timeouts;     /* unanswered prompts in a row */
    bool          t_counted;      /* this session already moved the review clock */
    uint64_t      t_asked;        /* lesson positions already reviewed */
    uint32_t      t_block_ms;     /* block start, shifted by pauses */
    uint32_t      t_lesson_end_ms;
    uint32_t      pause_ms;       /* when the current pause began (0 = running) */
    uint16_t      t_test_all;     /* speed test: characters asked / right */
    uint16_t      t_test_ok;
    uint32_t      t_rt_sum;       /* speed test: recognition times */
    uint16_t      t_rt_n;
    cw_hist_t     t_result;

    /* Listening check: answer on keys 1-4 */
    bool          choice;
    uint8_t       ch_opt[4];

    /* Recognition time: end of sound -> first paddle touch */
    uint32_t      think_ms;
    uint16_t      rt_ms;          /* 0 = not measured */
    bool          rt_armed;
    bool          pace_dirty;     /* pace_wpm changed, save settings at the end */
    uint8_t       file_gen;

    /* Adaptive character weights (Morserino-32 / Alt2 model) */
    uint8_t       weight[MORSE_SYMBOLS];
    uint64_t      unseen_mask;

    /* Session speeds (session-local so adapt_speed doesn't corrupt saved prefs) */
    uint8_t       sess_listen_wpm;
    uint8_t       sess_pace_wpm;
    uint8_t       sess_key_wpm;
    uint8_t       saved_key_wpm;  /* for Echo Max Key WPM cap */
    bool          key_wpm_capped;

    /* Prompt & answer buffers */
    uint8_t       prompt[MT_PROMPT_MAX];
    uint8_t       prompt_len;
    uint8_t       prev_prompt[MT_PROMPT_MAX];
    uint8_t       prev_prompt_len;
    uint8_t       answer[MT_ANSWER_MAX];
    uint8_t       answer_len;
    uint16_t      gap8[MT_ANSWER_MAX]; /* inter-char gaps in 8ms units for split-letter join */
    uint8_t       cur_code;
    uint8_t       cur_depth;
    uint8_t       cur_dahs;       /* dah count in current symbol (0 + depth>=7 => <ERR>) */
    char          cur_pat[MORSE_ELEMENTS_MAX + 2u];
    uint32_t      last_elem_up_ms;
    uint32_t      last_elem_down_ms;
    uint32_t      sym_start_ms;
    uint32_t      erase_flash_until_ms;
    uint8_t       e_streak;
    uint8_t       auto_save_cnt;

    /* Session-adaptive learner spacing (in 1/16ths of a dit) */
    uint16_t      space16;        /* intra-letter element gap (init 16 = 1.0 dit) */
    uint16_t      char16;         /* inter-letter gap (init 48 = 3.0 dits) */

    /* Straight-key adaptive timing inside trainer */
    uint16_t      sk_dit_ms;
    uint16_t      sk_dah_ms;
    uint32_t      sk_down_ms;

    /* Grading & feedback */
    mt_verdict_t  verdict;
    uint16_t      wrong_mask;
    uint8_t       exp_sym;
    uint8_t       got_sym;
    bool          joined_hint;
    bool          reveal_prompt;
    uint8_t       attempt;        /* 0 = first try, >0 = retry */
    uint8_t       wdbl_pass;      /* 0 = 1st play, 1 = 2nd play (Word Doubler) */
    bool          recommend_next;

    /* Generator / Session counters */
    uint16_t      sess_done;
    uint16_t      sess_right;
    uint16_t      sess_errors;
    uint16_t      gen_words_sent;
    uint32_t      sess_start_ms;
    uint32_t      state_end_ms;
    uint32_t      rng;
    bool          need_preamble;  /* send VVV <KA> once on Gen/Echo start */

    /* Free keying scrolling line */
    char          free_buf[MT_FREE_MAX + 1u];
    uint8_t       free_len;

    /* Paddle Check state */
    mt_pchk_stage_t pchk_stage;
    uint32_t        pchk_release_ms;

    /* File player cache (loaded on demand when source == TSRC_FILE) */
    char          file_word[16];
    uint16_t      file_pos;
    uint16_t      file_len;

    /* Banner & hint text for UI */
    char          step_title[22];
    char          hint_line[26];
    bool          dirty;

    /* Smart Coach Summary Recommendation */
    mt_rec_kind_t rec_kind;
    char          rec_title[24];
    char          rec_reason[26];
    char          rec_btn[10];

    mplay_t       player;
    cwk_state_t   keyer;
} mtrain_t;

extern mtrain_t gTrainer;

/* Lifecycle */
void     MT_Start(mtrain_t *mt, mt_mode_t mode, uint32_t seed, uint32_t now_ms);
void     MT_Stop(mtrain_t *mt, uint32_t now_ms);

/* Step trainer with raw physical paddle/PTT inputs (ZERO RF!).
 * Returns desired local sidetone frequency in Hz (0 = silent). */
uint16_t MT_StepEx(mtrain_t *mt, bool left, bool right, bool ptt,
                   uint8_t closed_raw, uint32_t now_us, uint32_t now_ms);

static inline uint16_t MT_Step(mtrain_t *mt, bool left, bool right, bool ptt,
                               uint32_t now_us, uint32_t now_ms)
{
    return MT_StepEx(mt, left, right, ptt, 0u, now_us, now_ms);
}

/* Smart Coach summary recommender & executor (returns true if QSO Bot should launch) */
void     MT_ComputeRecommendation(mtrain_t *mt);
bool     MT_ActionApplyRec(mtrain_t *mt, uint32_t now_ms);
void     MT_ActionFinishSummary(mtrain_t *mt, uint32_t now_ms);

/* User actions (callable from keypad or in-session Action Panel) */
void     MT_ActionStartOrPause(mtrain_t *mt, uint32_t now_ms);
void     MT_ActionRepeat(mtrain_t *mt, uint32_t now_ms);
void     MT_ActionSkip(mtrain_t *mt, uint32_t now_ms);
void     MT_ActionSubmit(mtrain_t *mt, uint32_t now_ms);
void     MT_ActionSetUiHold(mtrain_t *mt, bool hold, uint32_t now_ms);
void     MT_ActionAdjustWpm(mtrain_t *mt, int8_t delta);
void     MT_ActionPreviewStep(mtrain_t *mt, int8_t delta, uint32_t now_ms);
void     MT_ActionCyclePromptMode(mtrain_t *mt);
void     MT_ActionSwapPaddles(mtrain_t *mt);
bool     MT_ActionAddNextChar(mtrain_t *mt, uint32_t now_ms);
void     MT_ActionChoose(mtrain_t *mt, uint8_t idx, uint32_t now_ms); /* listening check, idx 0..3 */
void     MT_ActionFreeClear(mtrain_t *mt);
void     MT_ActionFreePlayMem(mtrain_t *mt, uint8_t mem_idx, uint32_t now_ms);

/* Standalone progress & stats helpers (for Progress Dashboard & Koch Lesson Picker) */
uint8_t  MT_Popcount64(uint64_t x);
uint8_t  MT_GetWindowPct(void);
uint8_t  MT_GetNewestPct(void);
bool     MT_IsPassing(bool check_newest);
bool     MT_IsIntro(const mtrain_t *mt);
uint8_t  MT_GetBlockingSym(void);  /* character that keeps the lesson from passing, or 0 */
int8_t   MT_GetWeakestSymIdx(const uint8_t *course_syms, uint8_t lesson);
bool     MT_UnlockNextLesson(void);
void     MT_SetLesson(uint8_t new_lesson);
void     MT_TogglePracticeSym(uint8_t sym);
bool     MT_IsInPracticeSet(uint8_t sym);

#endif
