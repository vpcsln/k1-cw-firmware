#ifndef TRAINER_QSO_BOT_H
#define TRAINER_QSO_BOT_H

#include <stdbool.h>
#include <stdint.h>
#include "trainer/morse_player.h"

#define QSO_STYLE_STANDARD  0u
#define QSO_STYLE_SOTAPOTA  1u
#define QSO_STYLE_CONTEST   2u

#define QSO_DIFF_EASY       0u
#define QSO_DIFF_NORMAL     1u
#define QSO_DIFF_FAST       2u

typedef enum {
    QSO_ST_IDLE = 0,
    QSO_ST_WAIT_INIT,   /* 4 s window: user can call CQ or wait for bot CQ */
    QSO_ST_BOT_CQ,      /* Bot calling CQ */
    QSO_ST_WAIT_CALL,   /* User answers bot CQ */
    QSO_ST_BOT_EXCH1,   /* Bot sends RST + Name/QTH (or Ref/Zone) */
    QSO_ST_ASK,         /* Copy check: user keys the name, QTH and report they heard */
    QSO_ST_WAIT_EXCH1,  /* User sends RST + Info */
    QSO_ST_BOT_EXCH2,   /* Bot sends Rig/Ant/WX (Standard) or TU 73 (SOTA/Contest) */
    QSO_ST_WAIT_EXCH2,  /* User sends Rig/73 */
    QSO_ST_BOT_73,      /* Bot sends 73 SK */
    QSO_ST_DONE         /* QSO complete! */
} qso_stage_t;

typedef struct {
    qso_stage_t stage;
    uint8_t     style;
    uint8_t     diff;
    uint8_t     bot_wpm;
    uint8_t     bot_pace;
    uint32_t    rng;
    uint32_t    timer_ms;

    /* Current virtual DX station */
    char        bot_call[12];
    uint8_t     bot_cont;
    uint8_t     bot_zone;
    char        bot_name[12];
    char        bot_qth[12];
    char        bot_rig[12];
    char        bot_ant[12];
    char        bot_wx[12];
    char        bot_ref[12];
    uint16_t    bot_serial;
    bool        is_sota;
    char        bot_rst[4];

    /* Copy check */
    uint8_t     ask_idx;        /* 0=name, 1=QTH, 2=report */
    uint8_t     ask_try;
    uint8_t     ask_cnt;
    uint8_t     ask_ok;         /* right at the first try */
    bool        call_known;     /* user has answered: the call may be shown */
    bool        show_text;

    /* Last bot transmission & user input accumulation */
    char        last_bot_tx[64];
    char        user_buf[48];
    uint8_t     user_len;
    uint32_t    user_last_ms;
    bool        user_keying;

    /* Status & UI lines */
    char        status_msg[24];
    char        hint_msg[24];
    uint16_t    qsos_this_session;
    bool        dirty;

    mplay_t     player;
} qso_bot_t;

void     QSO_Start(qso_bot_t *q, uint8_t style, uint8_t diff, uint32_t seed, uint32_t now_ms);
void     QSO_Stop(qso_bot_t *q);
void     QSO_OnUserSym(qso_bot_t *q, uint8_t sym, uint32_t now_ms);
void     QSO_OnUserWordGap(qso_bot_t *q, uint32_t now_ms);
void     QSO_RepeatLast(qso_bot_t *q, uint32_t now_ms);
void     QSO_NextStation(qso_bot_t *q, uint32_t now_ms);
void     QSO_ToggleText(qso_bot_t *q);

/* Step bot state machine & local audio player. Returns desired sidetone Hz (0 = silent). */
uint16_t QSO_Step(qso_bot_t *q, uint32_t now_ms, bool user_key_down);

#endif
