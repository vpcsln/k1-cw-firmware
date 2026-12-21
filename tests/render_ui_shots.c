/* Renders all 14 K1-CW UI screens to 512x256 PPM images for visual inspection. */
#include <stdio.h>
#include <string.h>

#include "cw/cw_rx_dsp.h"
#include "cw/cw_storage.h"
#include "cw/morse_tables.h"
#include "driver/keyboard.h"
#include "trainer/cw_corpora.h"
#include "trainer/morse_trainer.h"
#include "trainer/qso_bot.h"
#include "ui/ui.h"
#include "ui/ui_menu.h"
#include "ui/ui_trainer.h"
#include "ui/ui_trx.h"

extern void SIM_FlashReset(void);
extern void SIM_SaveLcdPpm(const char *path);

static void snap(const char *name)
{
    char path[128];
    snprintf(path, sizeof(path), "screenshots/%s.ppm", name);
    UI_RenderActive();
    SIM_SaveLcdPpm(path);
    printf("Rendered %s\n", path);
}

int main(void)
{
    SIM_FlashReset();
    CW_StoreInit();
    strcpy(gCwCfg.my_call, "DL1CW");
    gCwCfg.freq_10hz = 14405000u;
    gCwCfg.keyer.wpm = 20u;

    /* Populate realistic progress stats */
    gCwProg.lesson[0]    = 14u;
    gCwProg.win_n        = 50u;
    gCwProg.win          = 0x0003FFFFFFFFFFEFull; /* 46/50 = 92% */
    gCwProg.newest_n     = 20u;
    gCwProg.newest_win   = 0x000FFFFDu; /* 19/20 = 95% */
    gCwProg.total_prompts = 1420u;
    gCwProg.total_right   = 1292u;
    gCwProg.total_sessions= 19u;
    gCwProg.total_minutes = 85u;
    gCwProg.best_streak   = 24u;
    gCwProg.cur_streak    = 12u;
    gCwProg.qso_completed = 6u;
    for (uint8_t i = 0u; i < 14u; i++) {
        const uint8_t sym = MORSE_SymAt(i);
        const int8_t  idx = MORSE_Index(sym);
        gCwProg.tries[idx] = 40u;
        gCwProg.right[idx] = (uint8_t)(32u + (i % 8u));
    }
    gCwProg.tries[MORSE_Index('X')] = 25u;
    gCwProg.right[MORSE_Index('X')] = 17u; /* 68% weakest */

    /* 1. Welcome Splash */
    UI_DisplayWelcome();
    SIM_SaveLcdPpm("screenshots/01_welcome.ppm");
    printf("Rendered screenshots/01_welcome.ppm\n");

    /* 2. CW Transceiver Home (active RX & TX decode + live 13-bin CWT spectrum) */
    memset(&gTrxState, 0, sizeof(gTrxState));
    CW_DecInit(&gTrxState.dec, 20u);
    CW_RxDspInit(&gCwRxDsp, gCwCfg.pitch_hz);
    static const uint8_t kCwtBars[CW_DSP_BINS] = { 1, 1, 2, 1, 3, 9, 15, 8, 2, 1, 2, 1, 1 };
    static const uint8_t kCwtPk[CW_DSP_BINS]   = { 1, 1, 2, 2, 5, 11, 15, 10, 3, 1, 2, 1, 1 };
    memcpy(gCwRxDsp.bars, kCwtBars, sizeof(kCwtBars));
    memcpy(gCwRxDsp.peak_bars, kCwtPk, sizeof(kCwtPk));
    gCwRxDsp.carrier_present    = true;
    gCwRxDsp.tone_at_pitch      = true;
    gCwRxDsp.zero_beat_lock     = true;
    gCwRxDsp.carrier_hold_ticks = 40u;
    gCwRxDsp.held_offset_hz     = -5;
    gCwRxDsp.peak_snr_hdb       = 36u;
    gTrxState.dec.rx_inited     = true;
    gTrxState.dec.rx_audio_mode = true;
    gTrxState.dec.rx_down       = true;
    gTrxState.dec.rx_rssi_hdb   = 162u;
    gTrxState.dec.rx_noise_q8   = 110 << 8;
    gTrxState.dec.rx_thr_hdb    = 126u;
    gTrxState.dec.rx_dit_ms     = 55u;
    strcpy(gTrxState.dec.rx_pat, "-.-.");
    strcpy(gTrxState.dec.rx_text, "CQ CQ DE OE1WKL OE1WKL PSE K");
    gTrxState.dec.rx_len = (uint8_t)strlen(gTrxState.dec.rx_text);
    strcpy(gTrxState.dec.tx_text, "OE1WKL DE DL1CW KN");
    gTrxState.dec.tx_len = (uint8_t)strlen(gTrxState.dec.tx_text);
    gScreenToDisplay = DISPLAY_MAIN;
    snap("02_cw_trx_home");

    /* 3. Quick Mode Hub (F+1) */
    gTrxState.hub_cursor = 0u;
    gScreenToDisplay = DISPLAY_HUB;
    snap("03_mode_hub");

    /* 4. CW Memories Popup (F+2) */
    gTrxState.mem_cursor = 0u;
    gScreenToDisplay = DISPLAY_MEMORIES;
    snap("04_cw_memories");

    /* 5. CW Band/Channel Picker (F+3) */
    gTrxState.chan_cursor = 3u;
    gScreenToDisplay = DISPLAY_CHANNELS;
    snap("05_cw_channels");

    /* 6. Hierarchical Main Menu (Level 0 Categories) */
    UI_MenuOpen();
    gMenuState.cursor = 2u;
    gScreenToDisplay = DISPLAY_MENU;
    snap("06_menu_categories");

    /* 7. Keyer & Audio Menu with Inline Slider Edit */
    UI_MenuOpenView(MVIEW_KEYER_AUDIO);
    gMenuState.cursor = 1u; /* Keyer WPM */
    uint8_t arg = 0u;
    UI_MenuHandleKey(KEY_MENU, false, &arg); /* enter inline edit */
    snap("07_menu_inline_edit");

    /* 8. Snapshots Manager */
    UI_MenuOpenView(MVIEW_SNAPSHOTS);
    gMenuState.cursor = 1u;
    snap("08_menu_snapshots");

    /* 9. Koch Learn New Character (Big 2x Char + Graphical Dot/Dash Blocks + Streak Pips) */
    MT_Start(&gTrainer, MT_MODE_KOCH_LEARN, 1u, 1000u);
    gTrainer.prompt[0]      = 'K';
    gTrainer.prompt_len     = 1u;
    gTrainer.reveal_prompt  = true;
    gTrainer.g_learn_streak = 2u;
    gTrainer.state          = MT_ST_THINK;
    gTrainerUi.live_dit     = true;
    gTrainerUi.live_dah     = false;
    gTrainerUi.panel_open   = false;
    gScreenToDisplay = DISPLAY_TRAINER;
    snap("09_koch_learn");

    /* 10. Echo Trainer Wrong Feedback with Exact Diff (EXP vs GOT) */
    MT_Start(&gTrainer, MT_MODE_ECHO, 2u, 2000u);
    gTrainer.prompt[0] = 'P'; gTrainer.prompt[1] = 'A'; gTrainer.prompt[2] = 'R';
    gTrainer.prompt[3] = 'I'; gTrainer.prompt[4] = 'S'; gTrainer.prompt_len = 5u;
    gTrainer.answer[0] = 'P'; gTrainer.answer[1] = 'A'; gTrainer.answer[2] = 'K';
    gTrainer.answer[3] = 'I'; gTrainer.answer[4] = 'S'; gTrainer.answer_len = 5u;
    gTrainer.reveal_prompt = true;
    gTrainer.state         = MT_ST_FEEDBACK;
    gTrainer.verdict       = MT_VERDICT_WRONG;
    gTrainer.exp_sym       = 'R';
    gTrainer.got_sym       = 'K';
    gTrainer.sess_done     = 18u;
    gTrainer.sess_right    = 16u;
    gTrainerUi.live_dit    = false;
    snap("10_echo_wrong_diff");

    /* 11. CW Generator (Big 2x Word Reveal + Modifiers) */
    gCwCfg.train.source       = TSRC_WORDS;
    gCwCfg.train.word_doubler = WDBL_LESS_ICS;
    MT_Start(&gTrainer, MT_MODE_GEN, 3u, 3000u);
    gTrainer.prompt[0] = 'R'; gTrainer.prompt[1] = 'A'; gTrainer.prompt[2] = 'D';
    gTrainer.prompt[3] = 'I'; gTrainer.prompt[4] = 'O'; gTrainer.prompt_len = 5u;
    gTrainer.reveal_prompt  = true;
    gTrainer.state          = MT_ST_REVEAL;
    gTrainer.gen_words_sent = 14u;
    strcpy(gTrainerUi.prev_word, "SIGNAL");
    snap("11_cw_generator");

    /* 12. In-Session Context Action Panel */
    UI_TrainerBuildPanel();
    gTrainerUi.panel_open   = true;
    gTrainerUi.panel_cursor = 1u;
    snap("12_trainer_action_panel");
    gTrainerUi.panel_open = false;

    /* 13. Paddle Check Hardware Diagnostic Screen */
    MT_Start(&gTrainer, MT_MODE_PADDLE, 4u, 4000u);
    gTrainer.pchk_stage       = MT_PCHK_SQUEEZE;
    strcpy(gTrainer.hint_line, "SQUEEZE BOTH LEVERS");
    gTrainerUi.live_dit       = true;
    gTrainerUi.live_dah       = true;
    gTrainerUi.live_ptt       = false;
    gTrainerUi.hw_diag.jack_raw  = CW_IN_LEFT | CW_IN_RIGHT;
    gTrainerUi.hw_diag.side_raw  = 0u;
    gTrainerUi.hw_diag.reg64_amp = 32140u;
    snap("13_paddle_check");

    /* 14. QSO Bot Live Simulated QSO */
    QSO_Start(&gTrainerUi.qso, QSO_STYLE_STANDARD, QSO_DIFF_NORMAL, 5u, 5000u);
    strcpy(gTrainerUi.qso.bot_call, "OE1WKL");
    strcpy(gTrainerUi.qso.status_msg, "SEND RST + INFO");
    strcpy(gTrainerUi.qso.last_bot_tx, "DL1CW DE OE1WKL R GM UR 599 NAME WILLI QTH VIENNA");
    strcpy(gTrainerUi.qso.user_buf, "R UR 599 ");
    gTrainerUi.qso.user_len = 9u;
    strcpy(gTrainerUi.qso.hint_msg, "R UR 599 TU");
    gTrainerUi.qso.qsos_this_session = 2u;
    gScreenToDisplay = DISPLAY_QSOBOT;
    snap("14_qso_bot");

    /* 15. Progress Dashboard Page 1 (Overview) */
    gTrainerUi.stats_page = 0u;
    gScreenToDisplay = DISPLAY_STATS;
    snap("15_stats_overview");

    /* 16. Progress Dashboard Page 2 (Per-Character Mastery Grid) */
    gTrainerUi.stats_page   = 1u;
    gTrainerUi.stats_cursor = 2u;
    snap("16_stats_char_grid");

    /* 17. Free Keying Practice */
    MT_Start(&gTrainer, MT_MODE_FREE, 6u, 6000u);
    strcpy(gTrainer.free_buf, "CQ CQ DE DL1CW DL1CW PSE K ");
    gTrainer.free_len = (uint8_t)strlen(gTrainer.free_buf);
    strcpy(gTrainer.cur_pat, "-.-");
    gTrainer.cur_depth = 3u;
    gTrainerUi.live_dit = false;
    gTrainerUi.live_dah = true;
    gScreenToDisplay = DISPLAY_TRAINER;
    snap("17_free_keying");

    /* 18. On-Radio Text Editor (Callsign / Memory) */
    UI_MenuOpenView(MVIEW_RADIO_SYS);
    gMenuState.cursor = 10u; /* My Call */
    UI_MenuHandleKey(KEY_MENU, false, &arg);
    gMenuState.text_pos = 2u;
    gScreenToDisplay = DISPLAY_MENU;
    snap("18_menu_text_editor");

    /* 19. About Screen */
    UI_MenuOpenView(MVIEW_ABOUT);
    gScreenToDisplay = DISPLAY_MENU;
    snap("19_menu_about");

    /* 20. Guided Course Active (Master Char with Progress Bar) */
    gCwProg.lesson[0] = 6u;
    gCwProg.once      = CW_ONCE_PADDLE | CW_ONCE_EXPLORE;
    MT_Start(&gTrainer, MT_MODE_GUIDED, 7u, 7000u);
    gTrainer.g_step = 7u; /* GS_MASTER_CHAR */
    strcpy(gTrainer.step_title, "MASTER L6 92%");
    gTrainer.prompt[0] = 'S'; gTrainer.prompt[1] = 'K'; gTrainer.prompt[2] = 'M';
    gTrainer.prompt_len = 3u;
    gTrainer.answer[0] = 'S'; gTrainer.answer[1] = 'K'; gTrainer.answer_len = 2u;
    strcpy(gTrainer.cur_pat, "--");
    gTrainer.cur_depth = 2u;
    gTrainer.state = MT_ST_ANSWER;
    gTrainer.reveal_prompt = false;
    gTrainerUi.live_dit = false;
    gTrainerUi.live_dah = true;
    gScreenToDisplay = DISPLAY_TRAINER;
    snap("20_guided_course");

    /* 21. Guided Explore Keying (3 Progress Pills + Scrolling Tail + Live Pattern) */
    gCwProg.once = CW_ONCE_PADDLE;
    MT_Start(&gTrainer, MT_MODE_GUIDED, 8u, 8000u);
    gTrainer.g_step         = 1u; /* GS_EXPLORE */
    gTrainer.g_explore_mask = 1u; /* DIT OK */
    strcpy(gTrainer.step_title, "EXPLORE KEYING");
    strcpy(gTrainer.hint_line,  "HOLD DAH (RIGHT)...");
    strcpy(gTrainer.free_buf, "EEE S H I E S T M O K R S ");
    gTrainer.free_len   = (uint8_t)strlen(gTrainer.free_buf);
    strcpy(gTrainer.cur_pat, "--");
    gTrainer.cur_depth  = 2u;
    gTrainer.state      = MT_ST_THINK;
    gTrainerUi.live_dit = false;
    gTrainerUi.live_dah = true;
    snap("21_explore_keying");

    /* 22. Smart Coach Summary (Unlock Next Char Recommendation - Zero Collision!) */
    gCwProg.lesson[0]  = 14u;
    gCwProg.win_n      = 50u;
    gCwProg.win        = 0x0003FFFFFFFFFFEFull; /* 46/50 = 92% */
    gCwProg.newest_n   = 20u;
    gCwProg.newest_win = 0x000FFFFDu;           /* 19/20 = 95% */
    MT_Start(&gTrainer, MT_MODE_KOCH_ECHO, 9u, 9000u);
    gTrainer.sess_done  = 20u;
    gTrainer.sess_right = 19u;
    MT_ActionFinishSummary(&gTrainer, 9500u);
    strcpy(gTrainer.step_title, "SESSION COMPLETE");
    snap("22_coach_summary_unlock");

    /* 23. Smart Coach Summary (Weak Character Drill Recommendation) */
    gCwProg.win_n = 28u;
    gCwProg.tries[MORSE_Index('K')] = 20u;
    gCwProg.right[MORSE_Index('K')] = 13u; /* 65% */
    gCwProg.tries[MORSE_Index('R')] = 20u;
    gCwProg.right[MORSE_Index('R')] = 14u; /* 70% */
    MT_Start(&gTrainer, MT_MODE_KOCH_ECHO, 10u, 10000u);
    gTrainer.sess_done  = 16u;
    gTrainer.sess_right = 12u;
    MT_ActionFinishSummary(&gTrainer, 10500u);
    snap("23_coach_summary_weak");

    /* 24. Echo Trainer <ERR> 7-Dit Delete-All Feedback Banner */
    gCwCfg.train.source = TSRC_RANDOM;
    MT_Start(&gTrainer, MT_MODE_KOCH_ECHO, 11u, 11000u);
    MT_ActionStartOrPause(&gTrainer, 11000u);
    gTrainer.prompt[0] = 'K'; gTrainer.prompt[1] = 'M'; gTrainer.prompt[2] = 'R';
    gTrainer.prompt_len = 3u;
    gTrainer.answer_len = 0u;
    gTrainer.state      = MT_ST_THINK;
    gTrainer.reveal_prompt = false;
    gTrainer.erase_flash_until_ms = 12000u;
    gTrainerUi.live_dit = false;
    gTrainerUi.live_dah = false;
    snap("24_echo_erased");

    /* 25. Dedicated CW Audio Pan-Tuner (Off-Center Carrier + Zero-Beat Guide) */
    gCwCfg.freq_10hz = 14405000u;
    gCwCfg.step_idx  = 2u; /* 50 Hz */
    gTrxState.scan_active = false;
    gTrxState.dec.rx_inited   = true;
    gTrxState.dec.rx_rssi_hdb = 158u;
    static const uint8_t kTunBars[CW_DSP_BINS] = { 1, 1, 1, 2, 1, 2, 3, 8, 15, 9, 2, 1, 1 };
    static const uint8_t kTunPk[CW_DSP_BINS]   = { 1, 1, 2, 2, 2, 3, 4, 11, 15, 11, 4, 1, 1 };
    memcpy(gCwRxDsp.bars, kTunBars, sizeof(kTunBars));
    memcpy(gCwRxDsp.peak_bars, kTunPk, sizeof(kTunPk));
    gCwRxDsp.carrier_present    = true;
    gCwRxDsp.zero_beat_lock     = false;
    gCwRxDsp.carrier_hold_ticks = 60u;
    gCwRxDsp.held_offset_hz     = 145;
    gCwRxDsp.peak_snr_hdb       = 32u;
    gScreenToDisplay = DISPLAY_TUNER;
    snap("25_cw_tuner_live");

    /* 26. +/-16 kHz RF Band-Scan Panadapter Snapshot */
    gTrxState.scan_active     = true;
    gTrxState.scan_start_10hz = 14403400u;
    for (uint8_t i = 0u; i < 64u; i++)
        gTrxState.scan_rssi[i] = (uint16_t)(98u + (i & 3u));
    gTrxState.scan_rssi[14] = 136u; gTrxState.scan_rssi[15] = 154u; gTrxState.scan_rssi[16] = 134u;
    gTrxState.scan_rssi[32] = 128u; gTrxState.scan_rssi[33] = 172u; gTrxState.scan_rssi[34] = 148u;
    gTrxState.scan_rssi[49] = 122u; gTrxState.scan_rssi[50] = 142u; gTrxState.scan_rssi[51] = 120u;
    gTrxState.scan_cursor = 33u;
    gScreenToDisplay = DISPLAY_TUNER;
    snap("26_cw_tuner_bandscan");

    /* 27-34. Today session, listening check, chart, QSO copy check */
    CW_StoreInit();
    gCwCfg.train.course = CW_COURSE_M32;
    gCwProg.lesson[0]   = 5u;
    gCwProg.win_n = 50u; gCwProg.win = 0x3CFFFFFF0FFull;
    gCwLearn.recent_n[MORSE_Index('U')] = 6u;
    gCwLearn.recent[MORSE_Index('U')]   = 0x25u;
    gCwLearn.rt20[MORSE_Index('M')] = 27u; gCwLearn.rt20[MORSE_Index('K')] = 41u;
    gCwLearn.rt20[MORSE_Index('R')] = 55u; gCwLearn.rt20[MORSE_Index('S')] = 38u;
    gCwLearn.rt20[MORSE_Index('U')] = 88u;
    static const uint8_t kKnown[5] = { 'M', 'K', 'R', 'S', 'U' };
    for (uint8_t i = 0u; i < 5u; i++) {
        gCwProg.tries[MORSE_Index(kKnown[i])] = 100u;
        gCwProg.right[MORSE_Index(kKnown[i])] = (uint8_t)(85u - 5u * i);
    }
    MT_Start(&gTrainer, MT_MODE_TODAY, 5u, 20000u);
    gTrainer.t_block = TB_LESSON; gTrainer.t_cnt = 5u;
    strcpy(gTrainer.step_title, "LESSON 5 74%");
    strcpy(gTrainer.hint_line, "WORK ON U TO PASS");
    gTrainer.prompt[0] = 'S'; gTrainer.prompt[1] = 'U'; gTrainer.prompt_len = 2u;
    gTrainer.state = MT_ST_THINK;
    gTrainerUi.live_dit = gTrainerUi.live_dah = false;
    gScreenToDisplay = DISPLAY_TRAINER;
    snap("27_today_lesson");

    gTrainer.prompt[0] = 'S'; gTrainer.prompt_len = 1u;
    gTrainer.choice = true;
    gTrainer.ch_opt[0] = 'U'; gTrainer.ch_opt[1] = 'S'; gTrainer.ch_opt[2] = 'R'; gTrainer.ch_opt[3] = MORSE_SK;
    snap("28_today_listening_check");
    gTrainer.choice = false;

    gTrainer.state = MT_ST_FEEDBACK; gTrainer.verdict = MT_VERDICT_RIGHT; gTrainer.rt_ms = 540u;
    gTrainer.reveal_prompt = true;
    snap("29_today_recognition_time");

    gTrainer.state = MT_ST_PAUSED; gTrainer.reveal_prompt = false;
    snap("30_today_paused");

    gTrainer.sess_done = 82u; gTrainer.sess_right = 70u;
    gTrainer.t_test_all = 14u; gTrainer.t_test_ok = 12u; gTrainer.t_block = TB_DONE;
    gTrainer.t_result = (cw_hist_t){ .acc_pct = 85u, .pace_wpm = 11u, .rt20 = 39u, .cpm = 12u };
    strcpy(gTrainer.step_title, "TODAY DONE!");
    MT_ComputeRecommendation(&gTrainer);
    gTrainer.state = MT_ST_SUMMARY;
    snap("31_today_summary");

    gScreenToDisplay = DISPLAY_STATS;
    gTrainerUi.stats_page = 2u;
    gCwLearn.hist_n = 0u;
    snap("32_stats_chart_empty");
    for (uint8_t i = 0u; i < 26u; i++)
        gCwLearn.hist[gCwLearn.hist_n++ % CW_HIST_MAX] = (cw_hist_t){
            .acc_pct = (uint8_t)(62u + i + (i * 7u) % 11u), .pace_wpm = (uint8_t)(10u + i / 4u),
            .rt20 = (uint8_t)(92u - 2u * i - (i * 5u) % 9u), .cpm = 12u };
    gCwLearn.mix[0] = (cw_mixup_t){ 'S', 'U', 7u };
    gCwLearn.mix[1] = (cw_mixup_t){ 'K', 'R', 4u };
    snap("33_stats_chart");
    gTrainerUi.stats_page = 1u; gTrainerUi.stats_cursor = 0u;
    snap("34_stats_chars_time");

    gScreenToDisplay = DISPLAY_QSOBOT;
    QSO_Start(&gTrainerUi.qso, QSO_STYLE_STANDARD, QSO_DIFF_EASY, 3u, 30000u);
    strcpy(gTrainerUi.qso.last_bot_tx, "N0CALL DE DL1ABC R GM UR 579");
    strcpy(gTrainerUi.qso.bot_call, "DL1ABC");
    strcpy(gTrainerUi.qso.bot_name, "HANS"); strcpy(gTrainerUi.qso.bot_qth, "ZURICH");
    strcpy(gTrainerUi.qso.bot_rst, "579"); strcpy(gTrainerUi.qso.bot_rig, "KX3");
    gTrainerUi.qso.call_known = true;
    gTrainerUi.qso.stage = QSO_ST_ASK;
    strcpy(gTrainerUi.qso.status_msg, "KEY THE PLACE");
    strcpy(gTrainerUi.qso.hint_msg, "RIGHT: HANS");
    strcpy(gTrainerUi.qso.user_buf, "ZUR"); gTrainerUi.qso.user_len = 3u;
    snap("35_qso_copy_check");
    gTrainerUi.qso.stage = QSO_ST_DONE; gTrainerUi.qso.user_len = 0u;
    gTrainerUi.qso.ask_cnt = 3u; gTrainerUi.qso.ask_ok = 2u; gTrainerUi.qso.qsos_this_session = 1u;
    strcpy(gTrainerUi.qso.status_msg, "QSO COMPLETE! 73");
    strcpy(gTrainerUi.qso.hint_msg, "COPIED 2 OF 3");
    snap("36_qso_done");

    UI_MenuOpenView(MVIEW_TRAINER_OPTS);
    gMenuState.cursor = 34u;
    gScreenToDisplay = DISPLAY_MENU;
    snap("37_new_options");

    return 0;
}
