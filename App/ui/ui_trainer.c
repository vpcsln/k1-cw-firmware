#include "ui/ui_trainer.h"
#include "ui/helper.h"

#include <string.h>

#include "cw/cw_storage.h"
#include "cw/morse_tables.h"
#include "driver/st7565.h"
#include "external/printf/printf.h"
#include "trainer/cw_corpora.h"
#include "trainer/morse_player.h"
#include "trainer/morse_trainer.h"

trainer_ui_state_t gTrainerUi;

static void format_syms(const uint8_t *syms, uint8_t len, char *dst, uint8_t cap)
{
    uint8_t o = 0u;
    for (uint8_t i = 0u; i < len && o + 1u < cap; i++) {
        char lbl[6];
        const uint8_t n = MORSE_Label(syms[i], lbl, sizeof(lbl));
        for (uint8_t k = 0u; k < n && o + 1u < cap; k++)
            dst[o++] = lbl[k];
    }
    dst[o] = '\0';
}

static void draw_status_banner(const char *text, bool solid_inv)
{
    const size_t len = text ? strlen(text) : 0u;
    const uint8_t tw = len ? (uint8_t)(len * 4u - 1u) : 0u;
    const uint8_t tx = (tw < 124u) ? (uint8_t)((128u - tw) / 2u) : 2u;

    if (solid_inv) {
        UI_FillRect(1u, 6u, 126u, 9u, true);
        GUI_DisplaySmallest(text, tx, 8u, false, false);
    } else {
        UI_FillRect(1u, 6u, 126u, 9u, false);
        UI_DrawBox(1u, 6u, 126u, 9u);
        GUI_DisplaySmallest(text, tx, 8u, false, true);
    }
}

void UI_TrainerBuildPanel(void)
{
    const mtrain_t *mt = &gTrainer;
    uint8_t n = 0u;
    gTrainerUi.panel_items[n++] = TACT_RESUME;

    if (mt->mode != MT_MODE_FREE && mt->mode != MT_MODE_PADDLE) {
        if (mt->prompt_len > 0u)
            gTrainerUi.panel_items[n++] = TACT_REPEAT;
        gTrainerUi.panel_items[n++] = TACT_SKIP;
    }
    if (mt->state == MT_ST_ANSWER || (mt->paused_by_ui && mt->resume_state == MT_ST_ANSWER))
        gTrainerUi.panel_items[n++] = TACT_SUBMIT;

    if (mt->mode == MT_MODE_ECHO || mt->mode == MT_MODE_KOCH_ECHO ||
        mt->mode == MT_MODE_GEN  || mt->mode == MT_MODE_KOCH_GEN)
        gTrainerUi.panel_items[n++] = TACT_PROMPT_MODE;

    if (mt->koch_active && !mt->guided && mt->lesson < mt->lesson_max)
        gTrainerUi.panel_items[n++] = TACT_ADD_CHAR;

    gTrainerUi.panel_items[n++] = TACT_SWAP_PADDLE;
    if (mt->mode != MT_MODE_FREE && mt->mode != MT_MODE_PADDLE &&
        !(mt->guided && mt->g_step <= 1u))
        gTrainerUi.panel_items[n++] = TACT_SUMMARY;
    gTrainerUi.panel_items[n++] = TACT_END_SESSION;

    gTrainerUi.panel_count = n;
    if (gTrainerUi.panel_cursor >= n)
        gTrainerUi.panel_cursor = 0u;
}

static void draw_action_panel(void)
{
    static const char *const kActLabels[TACT_COUNT] = {
        "Resume",
        "Repeat Prompt",
        "Skip / Next",
        "Submit Answer",
        "Prompt Display",
        "Add Next Char",
        "Swap Paddles",
        "Coach Summary",
        "End Session"
    };

    const uint8_t vis = 4u;
    const uint8_t cnt = gTrainerUi.panel_count;
    const uint8_t cur = (gTrainerUi.panel_cursor < cnt) ? gTrainerUi.panel_cursor : 0u;
    const uint8_t top = (cur >= vis) ? (uint8_t)(cur - vis + 1u) : 0u;

    UI_FillRect(12u, 4u, 104u, 46u, false);
    UI_DrawBox(12u, 4u, 104u, 46u);
    UI_FillRect(13u, 5u, 102u, 7u, true);
    GUI_DisplaySmallest("ACTIONS", 49u, 6u, false, false);

    for (uint8_t i = 0u; i < vis && (top + i) < cnt; i++) {
        const uint8_t idx = (uint8_t)(top + i);
        const uint8_t act = gTrainerUi.panel_items[idx];
        const uint8_t y   = (uint8_t)(14u + i * 8u);
        if (idx == cur) {
            UI_FillRect(15u, y, 98u, 7u, true);
            GUI_DisplaySmallest(kActLabels[act], 18u, (uint8_t)(y + 1u), false, false);
        } else {
            GUI_DisplaySmallest(kActLabels[act], 18u, (uint8_t)(y + 1u), false, true);
        }
    }
    UI_DrawFooter("U/D:SEL M:DO", "E:CLOSE");
}

static void render_paddle_check(const mtrain_t *mt)
{
    UI_DrawStatusBar("PADDLE", "NO RF", false);
    UI_DisplayClear();

    GUI_DisplaySmallest("HARDWARE INPUT TEST", 1u, 0u, false, true);
    GUI_DisplaySmallest(gCwCfg.keyer.swap ? "REV" : "NORM", 111u, 0u, false, true);

    draw_status_banner(mt->hint_line, mt->pchk_stage == MT_PCHK_OK);

    /* Three crisp hardware indicator boxes: DIT, DAH, PTT (pixel-centered!) */
    const bool dit = gTrainerUi.live_dit;
    const bool dah = gTrainerUi.live_dah;
    const bool ptt = gTrainerUi.live_ptt;

    /* DIT box */
    UI_FillRect(5u, 17u, 36u, 15u, dit);
    if (!dit) UI_DrawBox(5u, 17u, 36u, 15u);
    UI_PrintSmallAt("DIT", 13u, 21u, true, !dit);

    /* DAH box */
    UI_FillRect(46u, 17u, 36u, 15u, dah);
    if (!dah) UI_DrawBox(46u, 17u, 36u, 15u);
    UI_PrintSmallAt("DAH", 54u, 21u, true, !dah);

    /* PTT box */
    UI_FillRect(87u, 17u, 36u, 15u, ptt);
    if (!ptt) UI_DrawBox(87u, 17u, 36u, 15u);
    UI_PrintSmallAt("PTT", 95u, 21u, true, !ptt);

    char diag[32];
    const cw_hw_diag_t *d = &gTrainerUi.hw_diag;
    sprintf(diag, "3.5:%c%c SIDE:%c%c R64:%u",
            (d->jack_raw & CW_IN_LEFT)  ? 'L' : '-',
            (d->jack_raw & CW_IN_RIGHT) ? 'R' : '-',
            (d->side_raw & CW_IN_LEFT)  ? '1' : '-',
            (d->side_raw & CW_IN_RIGHT) ? '2' : '-',
            (unsigned)d->reg64_amp);
    GUI_DisplaySmallest(diag, 2u, 35u, false, true);

    sprintf(diag, "POLARITY:%s  KEY:%s",
            gCwCfg.keyer.swap ? "REV" : "NORM",
            (gCwCfg.key_input == 3u) ? "BTH" : (gCwCfg.key_input == 1u ? "3.5" : "SID"));
    GUI_DisplaySmallest(diag, 2u, 42u, false, true);

    UI_DrawFooter("M:SWAP  *:SKIP", "E:EXIT");
}

static void render_free_keyer(const mtrain_t *mt)
{
    static const char kMode[5][4] = { "STR", "IMA", "IMB", "ULT", "NSQ" };
    char hdr[32];

    UI_DrawStatusBar("KEYER", "NO RF", false);
    UI_DisplayClear();

    sprintf(hdr, "%2uW %s WT:%u ACS:%u",
            (unsigned)mt->sess_key_wpm,
            kMode[gCwCfg.keyer.mode % 5u],
            (unsigned)gCwCfg.keyer.weight_pct,
            (unsigned)gCwCfg.keyer.acs_dits);
    GUI_DisplaySmallest(hdr, 1u, 1u, false, true);
    UI_DrawHLine(0u, 7u, LCD_WIDTH, true);

    /* 3 scrolling lines x 16 chars = 48 chars */
    char row[18];
    for (uint8_t l = 0u; l < 3u; l++) {
        const uint8_t off = (uint8_t)(l * 16u);
        if (off < mt->free_len) {
            uint8_t n = (uint8_t)(mt->free_len - off);
            if (n > 16u) n = 16u;
            memcpy(row, mt->free_buf + off, n);
            row[n] = '\0';
            UI_PrintStringSmallNormal(row, 2u, 0u, (uint8_t)(1u + l));
        }
    }

    /* Live Morse element pattern & hardware pills */
    if (mt->cur_pat[0]) {
        sprintf(hdr, "KEY: %s", mt->cur_pat);
        GUI_DisplaySmallest(hdr, 2u, 32u, false, true);
    } else {
        GUI_DisplaySmallest("7D:DELW 10D:CLR 1-8:M", 2u, 32u, false, true);
    }

    UI_DrawPill("DIT", 2u,  38u, 19u, gTrainerUi.live_dit);
    UI_DrawPill("DAH", 24u, 38u, 19u, gTrainerUi.live_dah);
    UI_DrawPill("PTT", 46u, 38u, 19u, gTrainerUi.live_ptt);
    sprintf(hdr, "%uHZ", (unsigned)gCwCfg.pitch_hz);
    GUI_DisplaySmallest(hdr, 102u, 40u, false, true);

    UI_DrawFooter("U/D:WPM *:CLR M:ACT", "E:END");
}

static void render_generator(const mtrain_t *mt)
{
    static const char *const kSrcName[TSRC_COUNT] = {
        "RND", "ABBR", "WRD", "CALL", "PFX", "MIX", "FILE", "PRAC"
    };
    static const char *const kWdbl[WDBL_COUNT] = { "", "2x", "2xI", "2xT" };

    UI_DrawStatusBar(mt->koch_active ? "KOCH G" : "CW GEN", "NO RF", false);
    UI_DisplayClear();

    const uint8_t eff = MPLAY_CalcEffWpm(mt->sess_listen_wpm, mt->sess_pace_wpm,
                                         gCwCfg.train.manual_spacing != 0u,
                                         gCwCfg.train.ics_dits, gCwCfg.train.iws_dits);
    char buf[32];
    if (mt->koch_active)
        sprintf(buf, "KOCH L%02u %s", (unsigned)mt->lesson, kSrcName[gCwCfg.train.source % TSRC_COUNT]);
    else
        sprintf(buf, "GEN %s", kSrcName[gCwCfg.train.source % TSRC_COUNT]);
    GUI_DisplaySmallest(buf, 1u, 0u, false, true);

    sprintf(buf, "%u/%uW", (unsigned)mt->sess_listen_wpm, (unsigned)eff);
    const uint8_t sw = (uint8_t)(strlen(buf) * 4u);
    GUI_DisplaySmallest(buf, (uint8_t)(127u - sw), 0u, false, true);

    const char *st_str = "PLAYING";
    bool inv = false;
    if (mt->state == MT_ST_ARMED)         st_str = "TAP PADDLE / MENU";
    else if (mt->state == MT_ST_PAUSED)   st_str = "PAUSED";
    else if (mt->state == MT_ST_AUTOSTOP) { st_str = "DIT:REP  DAH:NEXT"; inv = true; }
    else if (mt->state == MT_ST_SUMMARY)  { st_str = "SEQUENCE DONE"; inv = true; }
    else if (mt->state == MT_ST_REVEAL)   st_str = "CHECK COPY";
    draw_status_banner(st_str, inv);

    /* Main generated text area (y=18..34) */
    char pstr[20] = "";
    if (mt->state == MT_ST_ARMED) {
        UI_PrintStringSmallBold("HEAD COPY READY", 0u, 128u, 3u);
    } else if (mt->reveal_prompt && mt->prompt_len > 0u) {
        uint8_t show_n = mt->prompt_len;
        if (mt->state == MT_ST_PLAY && gCwCfg.train.gen_display == GDISP_CHAR) {
            show_n = (mt->player.sym_idx < mt->prompt_len) ? (uint8_t)(mt->player.sym_idx + 1u) : mt->prompt_len;
        }
        format_syms(mt->prompt, show_n, pstr, sizeof(pstr));
        if (strlen(pstr) <= 8u) {
            const uint8_t px = (uint8_t)((128u - strlen(pstr) * 13u) / 2u);
            UI_PrintBig2x(pstr, px, 18u);
        } else {
            UI_PrintStringSmallBold(pstr, 0u, 128u, 3u);
        }
    } else if (mt->state == MT_ST_PLAY) {
        UI_PrintStringSmallNormal("[ LISTENING... ]", 0u, 128u, 3u);
    }

    /* Modifiers & word counter */
    sprintf(buf, "W:%u%s %s%s",
            (unsigned)mt->gen_words_sent,
            gCwCfg.train.max_words ? "/LIM" : "",
            kWdbl[gCwCfg.train.word_doubler % WDBL_COUNT],
            gCwCfg.train.auto_stop ? " AUTO" : "");
    GUI_DisplaySmallest(buf, 2u, 35u, false, true);

    if (gTrainerUi.prev_word[0]) {
        sprintf(buf, "PREV:%s", gTrainerUi.prev_word);
        GUI_DisplaySmallest(buf, 2u, 42u, false, true);
    } else {
        sprintf(buf, "DISP:%s  ICS:%u IWS:%u",
                (gCwCfg.train.gen_display == GDISP_OFF) ? "OFF"
                : (gCwCfg.train.gen_display == GDISP_CHAR ? "CHR" : "WRD"),
                (unsigned)gCwCfg.train.ics_dits, (unsigned)gCwCfg.train.iws_dits);
        GUI_DisplaySmallest(buf, 2u, 42u, false, true);
    }

    UI_DrawFooter("U/D:WPM *:PAUS M:ACT", "E:END");
}

/* Dedicated Zero-Collision Smart Coach Summary Screen */
static void render_session_summary(const mtrain_t *mt)
{
    static const char *const kCourseName[5] = { "M32", "LCWO", "CWA", "LICW", "CUST" };
    char buf[34];

    UI_DrawStatusBar("COACH", "NO RF", false);
    UI_DisplayClear();

    const uint8_t eff = MPLAY_CalcEffWpm(mt->sess_listen_wpm, mt->sess_pace_wpm,
                                         gCwCfg.train.manual_spacing != 0u,
                                         gCwCfg.train.ics_dits, gCwCfg.train.iws_dits);
    if (mt->koch_active)
        sprintf(buf, "%s L%02u/%u", kCourseName[gCwCfg.train.course % 5u],
                (unsigned)mt->lesson, (unsigned)mt->lesson_max);
    else
        strcpy(buf, "SESSION SUMMARY");
    GUI_DisplaySmallest(buf, 1u, 0u, false, true);

    sprintf(buf, "%u/%uW", (unsigned)mt->sess_listen_wpm, (unsigned)eff);
    const uint8_t sw = (uint8_t)(strlen(buf) * 4u);
    GUI_DisplaySmallest(buf, (uint8_t)(127u - sw), 0u, false, true);

    draw_status_banner(mt->step_title[0] ? mt->step_title : "SESSION COMPLETE", true);

    /* Row 1 (y=16..20): Session stats */
    if (mt->mode == MT_MODE_TODAY && mt->t_test_all > 0u) {
        sprintf(buf, "TEST:%u%% %uCPM", (unsigned)mt->t_result.acc_pct, (unsigned)mt->t_result.cpm);
        if (mt->t_result.rt20) {
            const uint16_t ms = (uint16_t)(mt->t_result.rt20 * CW_RT_UNIT_MS);
            sprintf(buf + strlen(buf), " RT:%u.%02uS", (unsigned)(ms / 1000u), (unsigned)((ms % 1000u) / 10u));
        }
    } else if (mt->sess_done > 0u) {
        const uint8_t acc = (uint8_t)((mt->sess_right * 100u) / mt->sess_done);
        sprintf(buf, "ACC:%u%% (%u/%u) STK:%u",
                (unsigned)acc, (unsigned)mt->sess_right, (unsigned)mt->sess_done,
                (unsigned)gCwProg.cur_streak);
    } else {
        sprintf(buf, "WORDS:%u  BEST STK:%u",
                (unsigned)mt->gen_words_sent, (unsigned)gCwProg.best_streak);
    }
    GUI_DisplaySmallest(buf, 2u, 16u, false, true);

    /* Row 2 (y=22..26): Rolling Koch window OR lifetime summary */
    if (mt->koch_active) {
        sprintf(buf, "WIN:%u%%(%u/50) NEW:%u%%",
                (unsigned)MT_GetWindowPct(), (unsigned)gCwProg.win_n,
                (unsigned)MT_GetNewestPct());
    } else {
        const uint8_t all_acc = gCwProg.total_prompts
                              ? (uint8_t)((gCwProg.total_right * 100u) / gCwProg.total_prompts) : 0u;
        sprintf(buf, "ALL:%u%% BEST:%u MIN:%u",
                (unsigned)all_acc, (unsigned)gCwProg.best_streak, (unsigned)gCwProg.total_minutes);
    }
    GUI_DisplaySmallest(buf, 2u, 22u, false, true);

    /* Smart Coach Recommendation Box (y=29..46, zero collision!) */
    UI_FillRect(1u, 29u, 126u, 18u, false);
    UI_DrawBox(1u, 29u, 126u, 18u);
    sprintf(buf, "NEXT:%s", mt->rec_title[0] ? mt->rec_title : "CONTINUE");
    GUI_DisplaySmallest(buf, 4u, 32u, false, true);
    if (mt->rec_reason[0])
        GUI_DisplaySmallest(mt->rec_reason, 4u, 39u, false, true);

    sprintf(buf, "M:%s *:AGAIN", mt->rec_btn[0] ? mt->rec_btn : "GO");
    UI_DrawFooter(buf, "E:EXIT");
}

static void render_echo_and_guided(const mtrain_t *mt)
{
    const char *tag = (mt->mode == MT_MODE_TODAY) ? "TODAY" : mt->guided ? "GUIDED"
                    : (mt->mode == MT_MODE_KOCH_LEARN   ? "LEARN"
                    : (mt->mode == MT_MODE_KOCH_PREVIEW ? "PREVW"
                    : (mt->koch_active                  ? "KOCH E" : "ECHO")));
    UI_DrawStatusBar(tag, "NO RF", false);
    UI_DisplayClear();

    const uint8_t eff = MPLAY_CalcEffWpm(mt->sess_listen_wpm, mt->sess_pace_wpm,
                                         gCwCfg.train.manual_spacing != 0u,
                                         gCwCfg.train.ics_dits, gCwCfg.train.iws_dits);
    char buf[34];

    /* Top line: step/lesson title + speed */
    if (mt->step_title[0]) {
        GUI_DisplaySmallest(mt->step_title, 1u, 0u, false, true);
    } else {
        sprintf(buf, "%s L%02u", mt->koch_active ? "KOCH" : "ECHO", (unsigned)mt->lesson);
        GUI_DisplaySmallest(buf, 1u, 0u, false, true);
    }
    sprintf(buf, "%u/%uW", (unsigned)mt->sess_listen_wpm, (unsigned)eff);
    const uint8_t sw = (uint8_t)(strlen(buf) * 4u);
    GUI_DisplaySmallest(buf, (uint8_t)(127u - sw), 0u, false, true);

    /* Status banner */
    const char *btxt = "LISTEN";
    bool binv = false;
    if (mt->erase_flash_until_ms != 0u)    { btxt = "ERASED! TRY AGAIN"; binv = true; }
    else if (mt->state == MT_ST_ARMED)     btxt = "TAP PADDLE / MENU";
    else if (mt->state == MT_ST_PAUSED)    btxt = (mt->guided || mt->mode == MT_MODE_TODAY)
                                                  ? "PAUSED - TAP PADDLE" : "PAUSED";
    else if (mt->state == MT_ST_THINK && mt->choice) btxt = "WHICH ONE? KEYS 1-4";
    else if (mt->state == MT_ST_PLAY)      btxt = mt->sight_drill ? "SEND WHAT YOU SEE" : "LISTEN...";
    else if (mt->state == MT_ST_THINK)     btxt = (mt->guided && mt->g_step == 1u)
                                                  ? (mt->hint_line[0] ? mt->hint_line : "HOLD DIT, DAH, BOTH")
                                                  : "YOUR TURN";
    else if (mt->state == MT_ST_ANSWER)    btxt = "KEYING...";
    else if (mt->state == MT_ST_REVEAL)    btxt = "THAT WAS:";
    else if (mt->state == MT_ST_STEP_DONE) { btxt = mt->step_title; binv = true; }
    else if (mt->state == MT_ST_FEEDBACK) {
        if (mt->verdict == MT_VERDICT_RIGHT)        { btxt = "RIGHT!"; binv = true; }
        else if (mt->verdict == MT_VERDICT_TIMEOUT) btxt = "TIME UP";
        else                                        btxt = "NOT QUITE";
    }
    draw_status_banner(btxt, binv);

    /* Main content area */
    if (mt->guided && mt->g_step == 1u && mt->state != MT_ST_STEP_DONE) {
        /* Crystal-clear Explore Keying: 3 progress checkboxes + smooth scrolling tail! */
        UI_DrawPill((mt->g_explore_mask & 1u) ? "DIT OK" : "DIT", 3u,  17u, 36u, (mt->g_explore_mask & 1u) != 0u);
        UI_DrawPill((mt->g_explore_mask & 2u) ? "DAH OK" : "DAH", 46u, 17u, 36u, (mt->g_explore_mask & 2u) != 0u);
        UI_DrawPill((mt->g_explore_mask & 4u) ? "MIX OK" : "MIX", 89u, 17u, 36u, (mt->g_explore_mask & 4u) != 0u);

        if (mt->free_len > 0u) {
            const uint8_t off = (mt->free_len > 17u) ? (uint8_t)(mt->free_len - 17u) : 0u;
            UI_PrintSmallAt(mt->free_buf + off, 3u, 29u, true, true);
        } else if (mt->cur_pat[0]) {
            UI_PrintSmallAt(mt->cur_pat, 3u, 29u, true, true);
        } else {
            GUI_DisplaySmallest("TRY BOTH LEVERS TO START", 16u, 30u, false, true);
        }

        UI_DrawPill("DIT", 2u,  38u, 19u, gTrainerUi.live_dit);
        UI_DrawPill("DAH", 24u, 38u, 19u, gTrainerUi.live_dah);
        if (mt->cur_pat[0])
            GUI_DisplaySmallest(mt->cur_pat, 46u, 40u, false, true);
        GUI_DisplaySmallest("*:SKIP TO L1", 72u, 40u, false, true);
        UI_DrawFooter("U/D:WPM *:SKIP M:ACT", "E:END");
        return;
    } else if (mt->prompt_len == 1u && mt->reveal_prompt) {
        /* Large single-character Learn / Preview / Revealed Echo showcase! */
        char lbl[6];
        MORSE_Label(mt->prompt[0], lbl, sizeof(lbl));
        if (strlen(lbl) == 1u)
            UI_PrintBig2x(lbl, 8u, 17u);
        else
            UI_PrintStringSmallBold(lbl, 2u, 0u, 2u);

        UI_DrawMorseBlocks(mt->prompt[0], 30u, 22u);

        /* Streak pips for Learn / Intro */
        if (MT_IsIntro(mt)) {
            for (uint8_t s = 0u; s < 3u; s++) {
                const uint8_t px = (uint8_t)(100u + s * 9u);
                UI_FillRect(px, 21u, 6u, 6u, s < mt->g_learn_streak);
                if (s >= mt->g_learn_streak) UI_DrawBox(px, 21u, 6u, 6u);
            }
        } else if (mt->cur_pat[0]) {
            UI_PrintStringSmallBold(mt->cur_pat, 86u, 0u, 2u);
        }
    } else if (mt->choice) {
        /* Listening check: four candidates, shown only once the sound has ended */
        for (uint8_t k = 0u; k < 4u; k++) {
            const uint8_t x = (uint8_t)(3u + k * 31u);
            char lbl[6];
            if (mt->state == MT_ST_THINK) MORSE_Label(mt->ch_opt[k], lbl, sizeof(lbl));
            else                          strcpy(lbl, "?");
            UI_DrawBox(x, 16u, 29u, 15u);
            sprintf(buf, "%u", (unsigned)(k + 1u));
            GUI_DisplaySmallest(buf, (uint8_t)(x + 3u), 21u, false, true);
            if (strlen(lbl) == 1u) UI_PrintSmallAt(lbl, (uint8_t)(x + 13u), 20u, true, true);
            else                   GUI_DisplaySmallest(lbl, (uint8_t)(x + 9u), 21u, false, true);
        }
    } else {
        /* Multi-character prompt + operator answer */
        char pstr[20] = "";
        char astr[22] = "";
        if (mt->reveal_prompt && mt->prompt_len > 0u)
            format_syms(mt->prompt, mt->prompt_len, pstr, sizeof(pstr));
        else if (mt->prompt_len > 0u) {
            uint8_t qn = (mt->prompt_len < 12u) ? mt->prompt_len : 12u;
            for (uint8_t i = 0u; i < qn; i++) pstr[i] = (mt->prompt[i] == ' ') ? ' ' : '?';
            pstr[qn] = '\0';
        }
        format_syms(mt->answer, mt->answer_len, astr, sizeof(astr));

        if (pstr[0]) {
            sprintf(buf, "Q:%s", pstr);
            UI_PrintStringSmallBold(buf, 2u, 0u, 2u);
        }
        sprintf(buf, "A:%s", astr);
        UI_PrintStringSmallNormal(buf, 2u, 0u, 3u);
        if (mt->cur_pat[0]) {
            UI_FillRect(85u, 24u, 43u, 8u, false);
            UI_PrintStringSmallBold(mt->cur_pat, 86u, 0u, 3u);
        }
    }

    /* Line 4 (y=32..37): Diff feedback OR mastery score */
    if (mt->state == MT_ST_FEEDBACK && mt->verdict == MT_VERDICT_WRONG && mt->exp_sym) {
        char elbl[6], epat[9], glbl[6], gpat[9];
        MORSE_Label(mt->exp_sym, elbl, sizeof(elbl));
        MORSE_Pattern(mt->exp_sym, epat, sizeof(epat));
        if (mt->got_sym) {
            MORSE_Label(mt->got_sym, glbl, sizeof(glbl));
            MORSE_Pattern(mt->got_sym, gpat, sizeof(gpat));
            sprintf(buf, "EXP:%s %s GOT:%s %s", elbl, epat, glbl, gpat);
        } else {
            sprintf(buf, "EXP:%s %s (MISSED)", elbl, epat);
        }
        GUI_DisplaySmallest(buf, 2u, 32u, false, true);
    } else if (mt->state == MT_ST_FEEDBACK && mt->joined_hint) {
        GUI_DisplaySmallest("JOINED: KEEP DOTS CLOSER", 2u, 32u, false, true);
    } else if (mt->state == MT_ST_FEEDBACK && mt->verdict == MT_VERDICT_RIGHT &&
               mt->prompt_len == 1u && mt->rt_ms > 0u && !mt->choice && !mt->sight_drill) {
        sprintf(buf, "RECOGNISED IN %u.%02uS", (unsigned)(mt->rt_ms / 1000u),
                (unsigned)((mt->rt_ms % 1000u) / 10u));
        GUI_DisplaySmallest(buf, 2u, 32u, false, true);
    } else if (mt->mode == MT_MODE_TODAY && mt->hint_line[0]) {
        GUI_DisplaySmallest(mt->hint_line, 2u, 32u, false, true);
    } else if (mt->koch_active) {
        sprintf(buf, "WIN:%u%%(%u/50) NEW:%u%%",
                (unsigned)MT_GetWindowPct(), (unsigned)gCwProg.win_n,
                (unsigned)MT_GetNewestPct());
        GUI_DisplaySmallest(buf, 2u, 32u, false, true);
    } else if (mt->sess_done > 0u) {
        const uint8_t acc = (uint8_t)((mt->sess_right * 100u) / mt->sess_done);
        sprintf(buf, "1ST:%u%% (%u/%u) STK:%u",
                (unsigned)acc, (unsigned)mt->sess_right, (unsigned)mt->sess_done,
                (unsigned)gCwProg.cur_streak);
        GUI_DisplaySmallest(buf, 2u, 32u, false, true);
    } else if (mt->hint_line[0]) {
        GUI_DisplaySmallest(mt->hint_line, 2u, 32u, false, true);
    }

    /* Line 5 (y=38..46): Live DIT / DAH pills + prompt mode + READY badge */
    UI_DrawPill("DIT", 2u,  38u, 19u, gTrainerUi.live_dit);
    UI_DrawPill("DAH", 24u, 38u, 19u, gTrainerUi.live_dah);

    if (mt->recommend_next) {
        UI_DrawPill("READY+1", 46u, 38u, 36u, true);
    } else {
        static const char *const kPMode[3] = { "SND", "TXT", "S+T" };
        const bool sound_only = mt->guided || mt->mode == MT_MODE_TODAY;
        GUI_DisplaySmallest(kPMode[sound_only ? 0u : gCwCfg.train.echo_prompt % 3u], 48u, 40u, false, true);
        if (gCwCfg.train.adapt_speed && !sound_only)
            GUI_DisplaySmallest("ADP", 66u, 40u, false, true);
        if (!gCwCfg.train.save_progress)
            GUI_DisplaySmallest("GST", 84u, 40u, false, true);
    }

    sprintf(buf, "K%2u", (unsigned)mt->sess_key_wpm);
    GUI_DisplaySmallest(buf, 114u, 40u, false, true);

    if (mt->mode == MT_MODE_KOCH_PREVIEW)
        UI_DrawFooter("U/D:CHR *:REP M:ACT", "E:END");
    else
        UI_DrawFooter("U/D:WPM *:REP M:ACT", "E:END");
}

void UI_TrainerRender(void)
{
    const mtrain_t *mt = &gTrainer;
    if (mt->state == MT_ST_SUMMARY)
        render_session_summary(mt);
    else if (mt->mode == MT_MODE_PADDLE || (mt->guided && mt->g_step == 0u && mt->state != MT_ST_STEP_DONE))
        render_paddle_check(mt);
    else if (mt->mode == MT_MODE_FREE)
        render_free_keyer(mt);
    else if (mt->mode == MT_MODE_GEN || mt->mode == MT_MODE_KOCH_GEN)
        render_generator(mt);
    else
        render_echo_and_guided(mt);

    if (gTrainerUi.panel_open)
        draw_action_panel();
}

/* ---- QSO Bot Screen ----------------------------------------------------- */
void UI_QsoBotRender(void)
{
    const qso_bot_t *q = &gTrainerUi.qso;
    static const char *const kStyle[3] = { "STD", "SOTA", "TEST" };
    char buf[34];

    UI_DrawStatusBar("QSOBOT", "NO RF", false);
    UI_DisplayClear();

    sprintf(buf, "DX:%s", (q->show_text || q->call_known) ? q->bot_call : "?");
    GUI_DisplaySmallest(buf, 1u, 0u, false, true);
    sprintf(buf, "%s %u/%uW", kStyle[q->style % 3u], (unsigned)q->bot_wpm, (unsigned)q->bot_pace);
    const uint8_t sw = (uint8_t)(strlen(buf) * 4u);
    GUI_DisplaySmallest(buf, (uint8_t)(127u - sw), 0u, false, true);

    draw_status_banner(q->status_msg, q->stage == QSO_ST_DONE);

    /* DX last transmission (2 lines x 16 chars) */
    GUI_DisplaySmallestInverse("DX", 2u, 2u, false, true, 10u);
    const uint8_t dlen = (uint8_t)strlen(q->last_bot_tx);
    if (!q->show_text) {
        if (q->stage == QSO_ST_DONE && q->style == QSO_STYLE_STANDARD) {
            sprintf(buf, "%s, %s", q->bot_name, q->bot_qth); /* what there was to copy */
            GUI_DisplaySmallest(buf, 14u, 18u, false, true);
            sprintf(buf, "UR %s  RIG %s", q->bot_rst, q->bot_rig);
            GUI_DisplaySmallest(buf, 14u, 25u, false, true);
        } else if (MPLAY_IsBusy(&q->player)) {
            UI_PrintStringSmallNormal("[ LISTEN... ]", 13u, 0u, 2u);
        } else if (dlen > 0u) {
            GUI_DisplaySmallest("TEXT HIDDEN, 0 SHOWS IT", 14u, 18u, false, true);
        }
    } else if (dlen > 0u) {
        const uint8_t start = (dlen > 32u) ? (uint8_t)(dlen - 32u) : 0u;
        char row[17];
        uint8_t n0 = (uint8_t)(dlen - start);
        if (n0 > 16u) n0 = 16u;
        memcpy(row, q->last_bot_tx + start, n0);
        row[n0] = '\0';
        UI_PrintStringSmallNormal(row, 13u, 0u, 2u);
        if ((uint8_t)(dlen - start) > 16u) {
            uint8_t n1 = (uint8_t)(dlen - start - 16u);
            if (n1 > 16u) n1 = 16u;
            memcpy(row, q->last_bot_tx + start + 16u, n1);
            row[n1] = '\0';
            UI_PrintStringSmallNormal(row, 13u, 0u, 3u);
        }
    }

    /* User reply line */
    GUI_DisplaySmallestInverse("ME", 2u, 4u, false, true, 10u);
    if (q->user_len > 0u) {
        const uint8_t off = (q->user_len > 15u) ? (uint8_t)(q->user_len - 15u) : 0u;
        UI_PrintStringSmallNormal(q->user_buf + off, 13u, 0u, 4u);
    } else if (gTrainerUi.qso_pat[0]) {
        UI_PrintStringSmallBold(gTrainerUi.qso_pat, 13u, 0u, 4u);
    }

    /* Hint & QSO count */
    sprintf(buf, "%s%.20s #%u", (q->stage == QSO_ST_ASK || q->stage == QSO_ST_DONE) ? "" : "TRY:",
            q->hint_msg, (unsigned)q->qsos_this_session);
    GUI_DisplaySmallest(buf, 1u, 41u, false, true);

    UI_DrawFooter("*:RPT F:NEXT 0:TXT", "E:END");
}

/* ---- Speed-Test Chart: accuracy, pace and recognition time per session --- */
static void draw_history_strip(uint8_t y, const char *name, uint8_t field, uint8_t lo, uint8_t hi)
{
    const uint8_t h = 11u, x0 = 22u;
    const uint8_t n = (gCwLearn.hist_n < CW_HIST_MAX) ? (uint8_t)gCwLearn.hist_n : CW_HIST_MAX;
    char buf[12];
    uint8_t last = 0u;

    GUI_DisplaySmallest(name, 2u, (uint8_t)(y + 3u), false, true);
    UI_DrawHLine(x0, (uint8_t)(y + h), CW_HIST_MAX * 2u + 1u, true);
    for (uint8_t i = 0u; i < n; i++) {
        const cw_hist_t *e = &gCwLearn.hist[(uint16_t)(gCwLearn.hist_n - n + i) % CW_HIST_MAX];
        uint8_t v = (field == 0u) ? e->acc_pct : (field == 1u) ? e->pace_wpm : e->rt20;
        if (v == 0u && field == 2u) continue; /* that test had no single characters */
        last = v;
        if (v < lo) v = lo;
        if (v > hi) v = hi;
        const uint8_t bar = (uint8_t)(1u + ((uint16_t)(v - lo) * (h - 1u)) / (uint8_t)(hi - lo));
        UI_DrawVLine((uint8_t)(x0 + 1u + i * 2u), (uint8_t)(y + h - bar), bar, true);
    }
    if (n == 0u || (last == 0u && field == 2u)) strcpy(buf, "-");
    else if (field == 0u) sprintf(buf, "%u%%", (unsigned)last);
    else if (field == 1u) sprintf(buf, "%u WPM", (unsigned)last);
    else sprintf(buf, "%u.%02uS", (unsigned)(last * CW_RT_UNIT_MS / 1000u),
                 (unsigned)((last * CW_RT_UNIT_MS % 1000u) / 10u));
    GUI_DisplaySmallest(buf, 92u, (uint8_t)(y + 3u), false, true);
}

static void render_stats_chart(void)
{
    char buf[34];
    UI_DrawStatusBar("CHART", "3/3", false);
    UI_DisplayClear();

    if (gCwLearn.hist_n == 0u) {
        UI_PrintStringSmallBold("NO TESTS YET", 0u, 128u, 1u);
        GUI_DisplaySmallest("EACH TODAY SESSION ENDS WITH", 8u, 20u, false, true);
        GUI_DisplaySmallest("A TEST THAT SHOWS UP HERE", 14u, 27u, false, true);
    } else {
        draw_history_strip(0u,  "ACC",  0u, 40u, 100u);
        draw_history_strip(13u, "PACE", 1u, 0u,  30u);
        draw_history_strip(26u, "TIME", 2u, 0u,  100u); /* up to 2.0 s, lower is better */
    }

    /* Most frequent mix-ups */
    uint8_t o = (uint8_t)sprintf(buf, "MIX-UPS:");
    uint8_t shown = 0u;
    uint16_t used = 0u;
    for (uint8_t k = 0u; k < 3u; k++) {
        uint8_t best = 0u, bi = 0u;
        for (uint8_t i = 0u; i < CW_MIX_MAX; i++) {
            if (!((used >> i) & 1u) && gCwLearn.mix[i].cnt > best) {
                best = gCwLearn.mix[i].cnt;
                bi   = i;
            }
        }
        if (best < 2u) break;
        used |= (uint16_t)(1u << bi);
        o = (uint8_t)(o + sprintf(buf + o, " %c/%c", MORSE_ShortChar(gCwLearn.mix[bi].exp),
                                  MORSE_ShortChar(gCwLearn.mix[bi].got)));
        shown++;
    }
    if (shown == 0u) strcpy(buf, "MIX-UPS: NONE YET");
    GUI_DisplaySmallest(buf, 2u, 41u, false, true);
    UI_DrawFooter("*:OVRVW", "E:BACK");
}

/* ---- Progress & Per-Character Mastery Dashboard ------------------------- */
void UI_StatsRender(void)
{
    static const char *const kCourseName[5] = { "M32", "LCWO", "CWA", "LICW", "CUST" };
    uint8_t syms[MORSE_SYMBOLS];
    uint8_t lmin = 2u, lmax = MORSE_SYMBOLS;
    uint64_t smask = 0ULL;
    const uint8_t c = (gCwCfg.train.course < CW_COURSE_COUNT) ? gCwCfg.train.course : 0u;
    const uint8_t clen = CW_CorporaLoadCourse(c, gCwCfg.train.licw_carousel,
                                              gCwProg.custom_course, gCwProg.custom_len,
                                              syms, &lmin, &lmax, &smask);
    uint8_t les = gCwProg.lesson[c];
    if (les < lmin) les = lmin;
    if (les > lmax) les = lmax;

    char buf[34];

    if (gTrainerUi.stats_page == 0u) {
        UI_DrawStatusBar("STATS", "1/3", false);
        UI_DisplayClear();

        sprintf(buf, "%s LESSON %u/%u", kCourseName[c], (unsigned)les, (unsigned)lmax);
        UI_PrintStringSmallBold(buf, 2u, 0u, 0u);

        const uint8_t wpct = MT_GetWindowPct();
        sprintf(buf, "WIN %2u/50", (unsigned)gCwProg.win_n);
        GUI_DisplaySmallest(buf, 2u, 10u, false, true);
        UI_DrawProgressBar(42u, 9u, 64u, 7u, wpct);
        sprintf(buf, "%3u%%", (unsigned)wpct);
        GUI_DisplaySmallest(buf, 109u, 10u, false, true);

        char nlbl[6];
        MORSE_Label(syms[les - 1u], nlbl, sizeof(nlbl));
        const bool ready = (les < lmax) && MT_IsPassing(true);
        sprintf(buf, "NEW:%s %u%% %s", nlbl, (unsigned)MT_GetNewestPct(),
                ready ? "[READY+1]" : "(>=90%)");
        GUI_DisplaySmallest(buf, 2u, 19u, false, true);

        const uint8_t acc = gCwProg.total_prompts
                          ? (uint8_t)((gCwProg.total_right * 100u) / gCwProg.total_prompts) : 0u;
        sprintf(buf, "TOT:%u ACC:%u%% STK:%u",
                (unsigned)gCwProg.total_prompts, (unsigned)acc,
                (unsigned)gCwProg.best_streak);
        GUI_DisplaySmallest(buf, 2u, 27u, false, true);

        sprintf(buf, "MIN:%u SES:%u QSO:%u",
                (unsigned)gCwProg.total_minutes, (unsigned)gCwProg.total_sessions,
                (unsigned)gCwProg.qso_completed);
        GUI_DisplaySmallest(buf, 2u, 34u, false, true);

        const int8_t wk = MT_GetWeakestSymIdx(syms, les);
        if (wk >= 0) {
            char wlbl[6], wpat[9];
            MORSE_Label(MORSE_SymAt((uint8_t)wk), wlbl, sizeof(wlbl));
            MORSE_Pattern(MORSE_SymAt((uint8_t)wk), wpat, sizeof(wpat));
            const uint8_t wp = (uint8_t)((gCwProg.right[wk] * 100u) / gCwProg.tries[wk]);
            sprintf(buf, "WEAK:%s %s (%u%%)", wlbl, wpat, (unsigned)wp);
        } else {
            strcpy(buf, "WEAK: (NEED >=5 TRIES)");
        }
        GUI_DisplaySmallest(buf, 2u, 41u, false, true);

        UI_DrawFooter("*:CHARS M:ADD CHR", "E:BACK");
        return;
    }

    if (gTrainerUi.stats_page == 2u) {
        render_stats_chart();
        return;
    }

    /* Page 1: Per-Character Mastery & Practice-Set Grid */
    UI_DrawStatusBar("CHARS", "2/3", false);
    UI_DisplayClear();

    const uint8_t vis = 5u;
    uint8_t cur = gTrainerUi.stats_cursor;
    if (cur >= clen) cur = 0u;
    const uint8_t top = (cur >= vis) ? (uint8_t)(cur - vis + 1u) : 0u;

    for (uint8_t i = 0u; i < vis && (top + i) < clen; i++) {
        const uint8_t idx = (uint8_t)(top + i);
        const uint8_t sym = syms[idx];
        const int8_t  si  = MORSE_Index(sym);
        char lbl[6], pat[9];
        MORSE_Label(sym, lbl, sizeof(lbl));
        MORSE_Pattern(sym, pat, sizeof(pat));

        const uint8_t tr  = (si >= 0) ? gCwProg.tries[si] : 0u;
        const uint8_t pct = (tr > 0u) ? (uint8_t)((gCwProg.right[si] * 100u) / tr) : 0u;
        const bool    in_p = MT_IsInPracticeSet(sym);
        const bool    lock = (idx >= les);

        const uint8_t y = (uint8_t)(i * 8u);
        sprintf(buf, "%02u %s", (unsigned)(idx + 1u), lbl);
        GUI_DisplaySmallest(buf, 2u, (uint8_t)(y + 1u), false, true);
        GUI_DisplaySmallest(pat, 30u, (uint8_t)(y + 1u), false, true);

        if (tr > 0u) {
            UI_DrawProgressBar(62u, (uint8_t)(y + 1u), 20u, 6u, pct);
            sprintf(buf, "%3u%%", (unsigned)pct);
            GUI_DisplaySmallest(buf, 84u, (uint8_t)(y + 1u), false, true);
            if (gCwLearn.rt20[si]) { /* recognition time, seconds */
                const uint16_t ds = (uint16_t)((gCwLearn.rt20[si] * CW_RT_UNIT_MS + 50u) / 100u);
                sprintf(buf, "%u.%u", (unsigned)(ds / 10u), (unsigned)(ds % 10u));
                GUI_DisplaySmallest(buf, 103u, (uint8_t)(y + 1u), false, true);
            }
        } else {
            GUI_DisplaySmallest(lock ? "LOCK" : " NEW", 76u, (uint8_t)(y + 1u), false, true);
        }
        if (in_p)
            GUI_DisplaySmallest("P", 118u, (uint8_t)(y + 1u), false, true);

        if (idx == cur)
            UI_InvertRect(1u, y, 123u, 8u);
    }

    UI_DrawScrollbar(1u, 39u, top, vis, clen);
    UI_DrawFooter("M:PRAC *:CHART", "E:BACK");
}
