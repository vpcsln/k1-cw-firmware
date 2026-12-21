#ifndef UI_TRAINER_H
#define UI_TRAINER_H

#include <stdbool.h>
#include <stdint.h>
#include "cw/cw_rf.h"
#include "trainer/qso_bot.h"

/* Context action panel items inside trainer */
typedef enum {
    TACT_RESUME = 0,
    TACT_REPEAT,
    TACT_SKIP,
    TACT_SUBMIT,
    TACT_PROMPT_MODE,
    TACT_ADD_CHAR,
    TACT_SWAP_PADDLE,
    TACT_SUMMARY,
    TACT_END_SESSION,
    TACT_COUNT
} trainer_act_t;

typedef struct {
    bool         panel_open;
    uint8_t      panel_cursor;
    uint8_t      panel_items[TACT_COUNT];
    uint8_t      panel_count;

    bool         live_dit;
    bool         live_dah;
    bool         live_ptt;
    cw_hw_diag_t hw_diag;

    /* Previous word history for Generator */
    char         prev_word[16];

    /* QSO Bot instance & live pattern */
    qso_bot_t    qso;
    char         qso_pat[9];

    /* Progress & Stats Dashboard state */
    uint8_t      stats_page;      /* 0=Overview, 1=Per-Char Grid, 2=Speed-Test Chart */
    uint8_t      stats_cursor;
} trainer_ui_state_t;

extern trainer_ui_state_t gTrainerUi;

void UI_TrainerBuildPanel(void);
void UI_TrainerRender(void);
void UI_QsoBotRender(void);
void UI_StatsRender(void);

#endif
