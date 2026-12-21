#include "trainer/qso_bot.h"
#include "trainer/cw_corpora.h"
#include "cw/cw_storage.h"
#include "cw/morse_tables.h"
#include "external/printf/printf.h"

#include <string.h>

static bool contains_token(const char *hay, const char *tok)
{
    const uint8_t tlen = (uint8_t)strlen(tok);
    if (tlen == 0u) return false;
    const char *p = hay;
    while (*p) {
        while (*p == ' ') p++;
        const char *s = p;
        while (*p && *p != ' ') p++;
        const uint8_t wlen = (uint8_t)(p - s);
        if (wlen == tlen && memcmp(s, tok, tlen) == 0)
            return true;
    }
    return false;
}

static bool has_rst_token(const char *s)
{
    /* Accept 599, 5NN, 579, 589, 559, 59N, etc. */
    const char *p = s;
    while (*p) {
        if (p[0] == '5' &&
            ((p[1] >= '1' && p[1] <= '9') || p[1] == 'N' || p[1] == 'A' || p[1] == 'T') &&
            ((p[2] >= '1' && p[2] <= '9') || p[2] == 'N' || p[2] == 'T'))
            return true;
        p++;
    }
    return false;
}

static void generate_station(qso_bot_t *q)
{
    CW_CorporaGenCall(gCwCfg.train.call_region, 0u, false, &q->rng,
                      q->bot_call, sizeof(q->bot_call), &q->bot_cont, &q->bot_zone);
    CW_CorporaPickName(q->bot_cont, &q->rng, q->bot_name, sizeof(q->bot_name));
    CW_CorporaPickQth(q->bot_cont,  &q->rng, q->bot_qth,  sizeof(q->bot_qth));
    CW_CorporaPickRig(&q->rng,  q->bot_rig, sizeof(q->bot_rig));
    CW_CorporaPickAnt(&q->rng,  q->bot_ant, sizeof(q->bot_ant));
    CW_CorporaPickWx(&q->rng,   q->bot_wx,  sizeof(q->bot_wx));
    q->is_sota = (CW_RngNext(&q->rng) & 1u) != 0u;
    if (q->is_sota)
        CW_CorporaPickSota(q->bot_cont, &q->rng, q->bot_ref, sizeof(q->bot_ref));
    else
        CW_CorporaPickPota(q->bot_cont, &q->rng, q->bot_ref, sizeof(q->bot_ref));
    q->bot_serial = (uint16_t)(1u + (CW_RngNext(&q->rng) % 250u));
}

static void bot_say(qso_bot_t *q, const char *msg, uint32_t now_ms)
{
    if (q->last_bot_tx != msg) {
        strncpy(q->last_bot_tx, msg, sizeof(q->last_bot_tx) - 1u);
        q->last_bot_tx[sizeof(q->last_bot_tx) - 1u] = '\0';
    }
    MPLAY_SetTiming(&q->player, q->bot_wpm, q->bot_pace, false, 3u, 7u, 0u,
                    gCwCfg.pitch_hz, gCwCfg.tone_shift);
    MPLAY_StartText(&q->player, q->last_bot_tx, gCwCfg.my_call, false, now_ms);
    q->dirty = true;
}

static void start_new_qso(qso_bot_t *q, uint32_t now_ms)
{
    generate_station(q);
    q->user_len    = 0u;
    q->user_buf[0] = '\0';
    q->user_keying = false;
    q->stage       = QSO_ST_WAIT_INIT;
    q->timer_ms    = now_ms + 3500u;
    strcpy(q->status_msg, "CALL CQ OR WAIT");
    strcpy(q->hint_msg,   "CQ DE {CALL} K");
    q->dirty = true;
}

void QSO_Start(qso_bot_t *q, uint8_t style, uint8_t diff, uint32_t seed, uint32_t now_ms)
{
    memset(q, 0, sizeof(*q));
    MPLAY_Init(&q->player);
    q->style = (style <= QSO_STYLE_CONTEST) ? style : QSO_STYLE_STANDARD;
    q->diff  = (diff  <= QSO_DIFF_FAST)     ? diff  : QSO_DIFF_NORMAL;
    q->rng   = seed ? seed : 0x5150B071u;

    if (q->diff == QSO_DIFF_EASY) {
        q->bot_wpm  = 15u;
        q->bot_pace = 10u;
    } else if (q->diff == QSO_DIFF_NORMAL) {
        q->bot_wpm  = 20u;
        q->bot_pace = 15u;
    } else {
        q->bot_wpm  = 25u;
        q->bot_pace = 25u;
    }
    start_new_qso(q, now_ms);
}

void QSO_Stop(qso_bot_t *q)
{
    MPLAY_Stop(&q->player);
    q->stage = QSO_ST_IDLE;
}

void QSO_RepeatLast(qso_bot_t *q, uint32_t now_ms)
{
    if (q->last_bot_tx[0])
        bot_say(q, q->last_bot_tx, now_ms);
}

void QSO_NextStation(qso_bot_t *q, uint32_t now_ms)
{
    MPLAY_Stop(&q->player);
    start_new_qso(q, now_ms);
}

void QSO_OnUserSym(qso_bot_t *q, uint8_t sym, uint32_t now_ms)
{
    if (MPLAY_IsBusy(&q->player))
        return;

    if (sym == MORSE_ERASE) {
        /* Erase last word on <ERR> */
        while (q->user_len > 0u && q->user_buf[q->user_len - 1u] == ' ')
            q->user_len--;
        while (q->user_len > 0u && q->user_buf[q->user_len - 1u] != ' ')
            q->user_len--;
        q->user_buf[q->user_len] = '\0';
        q->dirty = true;
        return;
    }

    char lbl[6];
    const uint8_t n = MORSE_Label(sym, lbl, sizeof(lbl));
    for (uint8_t i = 0u; i < n && q->user_len + 1u < sizeof(q->user_buf); i++)
        q->user_buf[q->user_len++] = lbl[i];
    q->user_buf[q->user_len] = '\0';
    q->user_last_ms = now_ms;
    q->user_keying  = true;
    q->dirty        = true;
}

void QSO_OnUserWordGap(qso_bot_t *q, uint32_t now_ms)
{
    if (q->user_len > 0u && q->user_buf[q->user_len - 1u] != ' ' &&
        q->user_len + 1u < sizeof(q->user_buf))
    {
        q->user_buf[q->user_len++] = ' ';
        q->user_buf[q->user_len]   = '\0';
        q->dirty = true;
    }
    q->user_last_ms = now_ms;
}

static void process_user_over(qso_bot_t *q, uint32_t now_ms)
{
    const char *u = q->user_buf;
    const char *rst = (q->diff == QSO_DIFF_FAST) ? "5NN" : "599";
    char msg[64];

    /* Handle universal CW control commands first */
    if (contains_token(u, "QRS")) {
        if (q->bot_wpm > 10u) q->bot_wpm -= 3u;
        if (q->bot_pace > q->bot_wpm) q->bot_pace = q->bot_wpm;
        strcpy(q->status_msg, "QRS SLOWING DOWN");
        bot_say(q, q->last_bot_tx[0] ? q->last_bot_tx : "R QRS", now_ms);
        goto clear_user;
    }
    if (contains_token(u, "QRQ")) {
        if (q->bot_wpm < 36u) q->bot_wpm += 3u;
        strcpy(q->status_msg, "QRQ SPEEDING UP");
        bot_say(q, q->last_bot_tx[0] ? q->last_bot_tx : "R QRQ", now_ms);
        goto clear_user;
    }
    if (contains_token(u, "AGN") || contains_token(u, "RPT") || contains_token(u, "?")) {
        strcpy(q->status_msg, "REPEATING...");
        if (q->last_bot_tx[0])
            bot_say(q, q->last_bot_tx, now_ms);
        goto clear_user;
    }

    if (q->stage == QSO_ST_WAIT_INIT) {
        /* User called CQ! Bot replies directly. */
        if (contains_token(u, "CQ") || q->user_len >= 3u) {
            sprintf(msg, "%s DE %s %s <KN>", gCwCfg.my_call, q->bot_call, q->bot_call);
            q->stage = QSO_ST_BOT_EXCH1;
            strcpy(q->status_msg, "DX ANSWERING!");
            bot_say(q, msg, now_ms);
        }
        goto clear_user;
    }

    if (q->stage == QSO_ST_WAIT_CALL) {
        if (q->style == QSO_STYLE_CONTEST) {
            sprintf(msg, "%s %s %03u", gCwCfg.my_call, rst, (unsigned)q->bot_serial);
            q->stage = QSO_ST_BOT_EXCH1;
            strcpy(q->status_msg, "DX EXCH");
            bot_say(q, msg, now_ms);
        } else if (q->style == QSO_STYLE_SOTAPOTA) {
            sprintf(msg, "%s GM UR %s %s <BK>", gCwCfg.my_call, rst, q->bot_ref);
            q->stage = QSO_ST_BOT_EXCH1;
            strcpy(q->status_msg, "DX RST+REF");
            bot_say(q, msg, now_ms);
        } else {
            sprintf(msg, "%s DE %s R GM UR %s NAME %s QTH %s <KN>",
                    gCwCfg.my_call, q->bot_call, rst, q->bot_name, q->bot_qth);
            q->stage = QSO_ST_BOT_EXCH1;
            strcpy(q->status_msg, "DX RST/NAME/QTH");
            bot_say(q, msg, now_ms);
        }
        goto clear_user;
    }

    if (q->stage == QSO_ST_WAIT_EXCH1) {
        if (!has_rst_token(u) && !contains_token(u, "TU") && !contains_token(u, "R") && q->user_len < 3u) {
            strcpy(q->status_msg, "NEED RST (599)");
            bot_say(q, "RST? <KN>", now_ms);
            goto clear_user;
        }
        if (q->style == QSO_STYLE_CONTEST) {
            sprintf(msg, "TU %s TEST", q->bot_call);
            q->stage = QSO_ST_BOT_73;
            strcpy(q->status_msg, "QSO LOGGED!");
            bot_say(q, msg, now_ms);
        } else if (q->style == QSO_STYLE_SOTAPOTA) {
            sprintf(msg, "R TU 73 DE %s <SK>", q->bot_call);
            q->stage = QSO_ST_BOT_73;
            strcpy(q->status_msg, "SOTA/POTA LOGGED");
            bot_say(q, msg, now_ms);
        } else {
            sprintf(msg, "FB RIG %s ANT %s WX %s HW? <KN>", q->bot_rig, q->bot_ant, q->bot_wx);
            q->stage = QSO_ST_BOT_EXCH2;
            strcpy(q->status_msg, "DX RIG/ANT/WX");
            bot_say(q, msg, now_ms);
        }
        goto clear_user;
    }

    if (q->stage == QSO_ST_WAIT_EXCH2) {
        sprintf(msg, "R TU FER QSO 73 DE %s <SK> E E", q->bot_call);
        q->stage = QSO_ST_BOT_73;
        strcpy(q->status_msg, "DX SIGNING 73");
        bot_say(q, msg, now_ms);
        goto clear_user;
    }

clear_user:
    q->user_len    = 0u;
    q->user_buf[0] = '\0';
    q->user_keying = false;
    q->dirty       = true;
}

uint16_t QSO_Step(qso_bot_t *q, uint32_t now_ms, bool user_key_down)
{
    if (q->stage == QSO_ST_IDLE)
        return 0u;

    const uint16_t hz = MPLAY_Step(&q->player, now_ms);

    if (q->player.finished_flag) {
        switch (q->stage) {
            case QSO_ST_BOT_CQ:
                q->stage = QSO_ST_WAIT_CALL;
                strcpy(q->status_msg, "ANSWER DX CALL");
                sprintf(q->hint_msg, "%s DE %s", q->bot_call, gCwCfg.my_call);
                q->dirty = true;
                break;
            case QSO_ST_BOT_EXCH1:
                q->stage = QSO_ST_WAIT_EXCH1;
                strcpy(q->status_msg, "SEND RST + INFO");
                strcpy(q->hint_msg, q->style == QSO_STYLE_CONTEST ? "5NN 001" : "R UR 599 TU");
                q->dirty = true;
                break;
            case QSO_ST_BOT_EXCH2:
                q->stage = QSO_ST_WAIT_EXCH2;
                strcpy(q->status_msg, "SEND RIG / 73");
                strcpy(q->hint_msg, "FB RIG K1 73 SK");
                q->dirty = true;
                break;
            case QSO_ST_BOT_73:
                q->stage = QSO_ST_DONE;
                q->qsos_this_session++;
                gCwProg.qso_completed++;
                (void)CW_StoreSaveProgress();
                strcpy(q->status_msg, "QSO COMPLETE! 73");
                strcpy(q->hint_msg, "MENU: NEXT DX");
                q->timer_ms = now_ms + 3000u;
                q->dirty = true;
                break;
            default:
                break;
        }
    }

    if (MPLAY_IsBusy(&q->player))
        return hz;

    if (q->stage == QSO_ST_WAIT_INIT && !q->user_keying &&
        (int32_t)(now_ms - q->timer_ms) >= 0)
    {
        char msg[64];
        if (q->style == QSO_STYLE_CONTEST) {
            sprintf(msg, "CQ TEST %s %s TEST", q->bot_call, q->bot_call);
        } else if (q->style == QSO_STYLE_SOTAPOTA) {
            sprintf(msg, "CQ %s DE %s %s K", q->is_sota ? "SOTA" : "POTA",
                    q->bot_call, q->bot_call);
        } else {
            sprintf(msg, "CQ CQ DE %s %s K", q->bot_call, q->bot_call);
        }
        q->stage = QSO_ST_BOT_CQ;
        strcpy(q->status_msg, "DX CALLING CQ");
        bot_say(q, msg, now_ms);
        return MPLAY_Step(&q->player, now_ms);
    }

    /* Detect end of user over (~2.6 s silence after user keys at least 1 char) */
    if (q->user_keying && !user_key_down && (now_ms - q->user_last_ms) >= 2600u) {
        process_user_over(q, now_ms);
        return MPLAY_Step(&q->player, now_ms);
    }

    /* In Contest mode, auto-start next CQ after 3 s */
    if (q->stage == QSO_ST_DONE && q->style == QSO_STYLE_CONTEST &&
        (int32_t)(now_ms - q->timer_ms) >= 0)
    {
        start_new_qso(q, now_ms);
    }

    return hz;
}
